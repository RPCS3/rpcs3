#include "stdafx.h"
#include "bluetooth_disconnect.h"

#include <mutex>
#include <set>

#ifdef _WIN32
#include "util/dyn_lib.hpp"
#include <Windows.h>
#include <bluetoothapis.h>
#include <cfgmgr32.h>
#elif defined(__linux__) && defined(HAVE_QTDBUS)
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#endif

LOG_CHANNEL(input_log, "Input");

namespace bluetooth
{
	static std::mutex s_mutex;
	static std::set<u64> s_addresses;

	// Returns 0 if the string is not a MAC address
	static u64 parse_address(std::string_view str)
	{
		u64 address = 0;
		u32 digits = 0;

		for (const char c : str)
		{
			u64 value = 0;

			if (c >= '0' && c <= '9')
				value = c - '0';
			else if (c >= 'a' && c <= 'f')
				value = c - 'a' + 10;
			else if (c >= 'A' && c <= 'F')
				value = c - 'A' + 10;
			else if (c == ':' || c == '-')
				continue;
			else
				return 0;

			if (++digits > 12)
				return 0;

			address = (address << 4) | value;
		}

		return digits == 12 ? address : 0;
	}

#ifdef _WIN32
	// Some drivers don't use the MAC address as serial, but they still provide it as a property of the parent device.
	// Returns 0 if there is no address or if it is a USB device.
	static u64 find_address(std::string_view path)
	{
		utils::dynamic_library library;
		if (path.empty() || !library.load(std::string("cfgmgr32.dll")))
			return 0;

		const auto get_interface_property = library.get<decltype(&CM_Get_Device_Interface_PropertyW)>("CM_Get_Device_Interface_PropertyW");
		const auto locate_devnode = library.get<decltype(&CM_Locate_DevNodeW)>("CM_Locate_DevNodeW");
		const auto get_parent = library.get<decltype(&CM_Get_Parent)>("CM_Get_Parent");
		const auto get_device_id = library.get<decltype(&CM_Get_Device_IDW)>("CM_Get_Device_IDW");
		const auto get_devnode_property = library.get<decltype(&CM_Get_DevNode_PropertyW)>("CM_Get_DevNode_PropertyW");

		if (!get_interface_property || !locate_devnode || !get_parent || !get_device_id || !get_devnode_property)
			return 0;

		// DEVPKEY_Device_InstanceId (devpkey.h) and DEVPKEY_Bluetooth_DeviceAddress (bthdef.h)
		constexpr DEVPROPKEY key_instance_id { { 0x78c34fc8, 0x104a, 0x4aca, { 0x9e, 0xa4, 0x52, 0x4d, 0x52, 0x99, 0x6e, 0x57 } }, 256 };
		constexpr DEVPROPKEY key_bt_address { { 0x2bd67d8b, 0x8beb, 0x48d5, { 0x87, 0xe0, 0x6c, 0xda, 0x34, 0x28, 0x04, 0x0a } }, 1 };

		const std::wstring wide_path(path.begin(), path.end());
		std::array<wchar_t, MAX_DEVICE_ID_LEN + 1> buf{};
		DEVPROPTYPE type = 0;
		ULONG size = sizeof(wchar_t) * MAX_DEVICE_ID_LEN;
		DEVINST device = 0;

		if (get_interface_property(wide_path.c_str(), &key_instance_id, &type, reinterpret_cast<PBYTE>(buf.data()), &size, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING)
			return 0;

		if (locate_devnode(&device, buf.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS || get_parent(&device, device, 0) != CR_SUCCESS)
			return 0;

		buf = {};
		if (get_device_id(device, buf.data(), MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS || std::wstring_view(buf.data()).starts_with(L"USB\\"))
			return 0;

		buf = {};
		size = sizeof(wchar_t) * MAX_DEVICE_ID_LEN;
		if (get_devnode_property(device, &key_bt_address, &type, reinterpret_cast<PBYTE>(buf.data()), &size, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING)
			return 0;

		std::string address;
		for (const wchar_t ch : std::wstring_view(buf.data()))
			address += static_cast<char>(ch);

		return parse_address(address);
	}

	static void disconnect(const std::set<u64>& addresses)
	{
		// The library may be missing if the OS has no Bluetooth support
		utils::dynamic_library library;
		if (!library.load(std::string("BluetoothApis.dll")))
		{
			input_log.error("Failed to disconnect Bluetooth controllers: BluetoothApis.dll not found");
			return;
		}

		const auto find_first_radio = library.get<decltype(&BluetoothFindFirstRadio)>("BluetoothFindFirstRadio");
		const auto find_next_radio = library.get<decltype(&BluetoothFindNextRadio)>("BluetoothFindNextRadio");
		const auto find_radio_close = library.get<decltype(&BluetoothFindRadioClose)>("BluetoothFindRadioClose");

		if (!find_first_radio || !find_next_radio || !find_radio_close)
		{
			input_log.error("Failed to disconnect Bluetooth controllers: BluetoothApis.dll functions not found");
			return;
		}

		// IOCTL_BTH_DISCONNECT_DEVICE (bthioctl.h)
		constexpr DWORD ioctl_bth_disconnect_device = 0x41000C;

		BLUETOOTH_FIND_RADIO_PARAMS params{};
		params.dwSize = sizeof(params);

		HANDLE radio = nullptr;
		const HBLUETOOTH_RADIO_FIND find = find_first_radio(&params, &radio);
		if (!find)
		{
			input_log.notice("No Bluetooth radio found (error=0x%x)", GetLastError());
			return;
		}

		do
		{
			for (u64 address : addresses)
			{
				DWORD bytes_returned = 0;

				// Fails if the controller is not connected to this radio
				if (DeviceIoControl(radio, ioctl_bth_disconnect_device, &address, sizeof(address), nullptr, 0, &bytes_returned, nullptr))
				{
					input_log.success("Disconnected Bluetooth controller %012x", address);
				}
				else
				{
					input_log.notice("Could not disconnect Bluetooth controller %012x (error=0x%x)", address, GetLastError());
				}
			}

			CloseHandle(radio);
			radio = nullptr;
		}
		while (find_next_radio(find, &radio));

		find_radio_close(find);
	}
#elif defined(__linux__) && defined(HAVE_QTDBUS)
	static void disconnect(const std::set<u64>& addresses)
	{
		const QDBusConnection bus = QDBusConnection::systemBus();
		if (!bus.isConnected())
		{
			input_log.error("Failed to disconnect Bluetooth controllers: D-Bus system bus not available");
			return;
		}

		for (const fs::dir_entry& entry : fs::dir("/sys/class/bluetooth"))
		{
			// Adapters are called hciX. Their connections are called hciX:Y.
			if (!entry.name.starts_with("hci") || entry.name.find(':') != umax)
				continue;

			for (const u64 address : addresses)
			{
				const std::string path = fmt::format("/org/bluez/%s/dev_%02X_%02X_%02X_%02X_%02X_%02X", entry.name,
					(address >> 40) & 0xff, (address >> 32) & 0xff, (address >> 24) & 0xff, (address >> 16) & 0xff, (address >> 8) & 0xff, address & 0xff);

				// Fails if the controller is not known to this adapter
				const QDBusMessage message = QDBusMessage::createMethodCall("org.bluez", QString::fromStdString(path), "org.bluez.Device1", "Disconnect");
				const QDBusMessage reply = bus.call(message, QDBus::Block, 5000);

				if (reply.type() == QDBusMessage::ReplyMessage)
				{
					input_log.success("Disconnected Bluetooth controller %s", path);
				}
				else
				{
					input_log.notice("Could not disconnect Bluetooth controller %s (error='%s')", path, reply.errorMessage().toStdString());
				}
			}
		}
	}
#else
	static void disconnect(const std::set<u64>& /*addresses*/)
	{
	}
#endif

	bool is_disconnect_supported()
	{
#if defined(_WIN32) || (defined(__linux__) && defined(HAVE_QTDBUS))
		return true;
#else
		return false;
#endif
	}

	void register_controller(std::string_view serial, [[maybe_unused]] std::string_view path)
	{
		if (!is_disconnect_supported())
			return;

		u64 address = parse_address(serial);

#ifdef _WIN32
		if (!address)
		{
			address = find_address(path);
		}
#endif

		if (!address)
		{
			input_log.notice("No Bluetooth address found for controller (serial='%s', path='%s')", serial, path);
			return;
		}

		std::lock_guard lock(s_mutex);

		if (s_addresses.insert(address).second)
		{
			input_log.notice("Found Bluetooth controller %012x", address);
		}
	}

	void disconnect_controllers()
	{
		std::set<u64> addresses;
		{
			std::lock_guard lock(s_mutex);
			addresses.swap(s_addresses);
		}

		if (!addresses.empty())
		{
			disconnect(addresses);
		}
	}
}
