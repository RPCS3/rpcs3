#pragma once

#include <string_view>

namespace bluetooth
{
	// Returns true if Bluetooth devices can be disconnected on this platform
	bool is_disconnect_supported();

	// Remember a controller, so that it can be disconnected later.
	// The serial of Bluetooth controllers is usually their MAC address (with or without separators).
	// On Windows, the address is looked up with the HID device path if the serial is something else.
	void register_controller(std::string_view serial, std::string_view path = {});

	// Disconnect all registered controllers. Most controllers turn off if the host closes the connection.
	void disconnect_controllers();
}
