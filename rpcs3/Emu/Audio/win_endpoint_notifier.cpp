#ifndef _WIN32
#error "Windows endpoint utilities can only be built on Windows."
#endif

#include "stdafx.h"
#include "win_endpoint_notifier.h"

#include "Utilities/StrUtil.h"

#include <Windows.h>
#include <wrl/client.h>
#include <system_error>

template <>
void fmt_class_string<ERole>::format(std::string& out, u64 arg)
{
	format_enum(out, arg, [](auto value)
	{
		switch (value)
		{
		case eConsole: return "eConsole";
		case eMultimedia: return "eMultimedia";
		case eCommunications: return "eCommunications";
		case ERole_enum_count: return unknown;
		}

		return unknown;
	});
}

template <>
void fmt_class_string<EDataFlow>::format(std::string& out, u64 arg)
{
	format_enum(out, arg, [](auto value)
	{
		switch (value)
		{
		case eRender: return "eRender";
		case eCapture: return "eCapture";
		case eAll: return "eAll";
		case EDataFlow_enum_count: return unknown;
		}

		return unknown;
	});
}

std::string get_default_render_device_id(IMMDeviceEnumerator& enumerator, logs::channel& log)
{
	Microsoft::WRL::ComPtr<IMMDevice> default_dev{};
	if (HRESULT hr = enumerator.GetDefaultAudioEndpoint(eRender, eConsole, &default_dev); FAILED(hr))
	{
		log.error("GetDefaultAudioEndpoint() failed: %s (0x%08x)", std::system_category().message(hr), static_cast<u32>(hr));
		return {};
	}

	LPWSTR default_id{};
	if (HRESULT hr = default_dev->GetId(&default_id); FAILED(hr))
	{
		log.error("GetId() failed: %s (0x%08x)", std::system_category().message(hr), static_cast<u32>(hr));
		return {};
	}

	std::string selected_dev_id = wchar_to_utf8(std::wstring_view{default_id});
	CoTaskMemFree(default_id);
	if (selected_dev_id.empty())
	{
		log.error("Default device id is empty");
		return {};
	}

	return selected_dev_id;
}

win_endpoint_notifier::win_endpoint_notifier(
	shared_mutex& state_cb_mutex,
	atomic_t<bool>& reset_req,
	std::function<void(AudioStateEvent)>& state_callback,
	logs::channel& log)
	: m_state_cb_mutex(state_cb_mutex)
	, m_reset_req(reset_req)
	, m_state_callback(state_callback)
	, m_log(log)
{
}

void win_endpoint_notifier::set_current_device(std::string_view device_id)
{
	std::lock_guard lock(m_state_cb_mutex);
	m_current_device = device_id;
}

void win_endpoint_notifier::clear_state()
{
	std::lock_guard lock(m_state_cb_mutex);
	m_default_dev_changed = false;
	m_current_device.clear();
}

bool win_endpoint_notifier::default_device_changed()
{
	std::lock_guard lock(m_state_cb_mutex);
	return !m_reset_req.observe() && m_default_dev_changed;
}

HRESULT win_endpoint_notifier::register_with(IMMDeviceEnumerator& enumerator)
{
	const HRESULT hr = enumerator.RegisterEndpointNotificationCallback(this);

	if (SUCCEEDED(hr))
	{
		m_registered = true;
	}
	else
	{
		m_log.error("RegisterEndpointNotificationCallback() failed: %s (0x%08x)", std::system_category().message(hr), static_cast<u32>(hr));
	}

	return hr;
}

void win_endpoint_notifier::unregister_with(IMMDeviceEnumerator& enumerator)
{
	if (!m_registered)
	{
		return;
	}

	m_registered = false;

	if (const HRESULT hr = enumerator.UnregisterEndpointNotificationCallback(this); FAILED(hr))
	{
		m_log.error("UnregisterEndpointNotificationCallback() failed: %s (0x%08x)", std::system_category().message(hr), static_cast<u32>(hr));
	}
}

HRESULT win_endpoint_notifier::OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR new_default_device_id)
{
	m_log.notice("OnDefaultDeviceChanged(flow=%s, role=%s, new_default_device_id=%s)", flow, role, new_default_device_id);

	if (!new_default_device_id)
	{
		m_log.notice("OnDefaultDeviceChanged(): new_default_device_id empty");
		return S_OK;
	}

	// Listen only for one device role, otherwise we're going to receive more than one notification for flow type
	if (role != eConsole)
	{
		m_log.notice("OnDefaultDeviceChanged(): we don't care about this device");
		return S_OK;
	}

	std::lock_guard lock(m_state_cb_mutex);

	// Non default device is used
	if (m_current_device.empty())
	{
		return S_OK;
	}

	const std::string new_device_id = wchar_to_utf8(std::wstring_view{new_default_device_id});

	if (flow == eRender || flow == eAll)
	{
		if (!m_reset_req.observe() && new_device_id != m_current_device)
		{
			m_default_dev_changed = true;

			if (m_state_callback)
			{
				m_state_callback(AudioStateEvent::DEFAULT_DEVICE_MAYBE_CHANGED);
			}
		}
	}

	return S_OK;
}
