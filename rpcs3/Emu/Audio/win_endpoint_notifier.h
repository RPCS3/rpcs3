#pragma once

#ifndef _WIN32
#error "Windows endpoint utilities can only be built on Windows."
#endif

#include "Emu/Audio/AudioBackend.h"

#include <MMDeviceAPI.h>

#include <functional>
#include <string>

// Returns the utf8 id of the default render endpoint, empty on failure
std::string get_default_render_device_id(IMMDeviceEnumerator& enumerator, logs::channel& log);

// Tracks default device changes on behalf of a Windows audio backend.
// The backend's state callback mutex guards its fields, so locking discipline matches direct usage.
class win_endpoint_notifier : public IMMNotificationClient
{
public:
	win_endpoint_notifier(shared_mutex& state_cb_mutex, atomic_t<bool>& reset_req, std::function<void(AudioStateEvent)>& state_callback, logs::channel& log);

	win_endpoint_notifier(const win_endpoint_notifier&) = delete;
	win_endpoint_notifier& operator=(const win_endpoint_notifier&) = delete;

	// Remember the id of the actively used default device (empty id means a non default device is used)
	void set_current_device(std::string_view device_id);

	// Forget the tracked device and pending change (on backend close)
	void clear_state();

	// True if a relevant default device change was observed since the last clear_state()
	bool default_device_changed();

	HRESULT register_with(IMMDeviceEnumerator& enumerator);
	void unregister_with(IMMDeviceEnumerator& enumerator);

private:
	shared_mutex& m_state_cb_mutex;
	atomic_t<bool>& m_reset_req;
	std::function<void(AudioStateEvent)>& m_state_callback;
	logs::channel& m_log;

	// Protected by m_state_cb_mutex
	std::string m_current_device{};
	bool m_default_dev_changed = false;

	bool m_registered = false;

	IFACEMETHODIMP_(ULONG) AddRef() override { return 1; };
	IFACEMETHODIMP_(ULONG) Release() override { return 1; };
	IFACEMETHODIMP QueryInterface(REFIID /*iid*/, void** /*object*/) override { return E_NOINTERFACE; };
	IFACEMETHODIMP OnPropertyValueChanged(LPCWSTR /*device_id*/, const PROPERTYKEY /*key*/) override { return S_OK; };
	IFACEMETHODIMP OnDeviceAdded(LPCWSTR /*device_id*/) override { return S_OK; };
	IFACEMETHODIMP OnDeviceRemoved(LPCWSTR /*device_id*/) override { return S_OK; };
	IFACEMETHODIMP OnDeviceStateChanged(LPCWSTR /*device_id*/, DWORD /*new_state*/) override { return S_OK; };
	IFACEMETHODIMP OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR new_default_device_id) override;
};
