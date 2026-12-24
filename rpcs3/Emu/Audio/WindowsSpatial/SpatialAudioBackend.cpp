#ifndef _WIN32
#error "Windows Spatial Audio can only be built on Windows."
#endif

#include "stdafx.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>

#include "util/logs.hpp"
#include "util/sysinfo.hpp"
#include "Emu/Audio/audio_device_enumerator.h"
#include "Utilities/StrUtil.h"

#include "SpatialAudioBackend.h"
#include "spatial_util.h"
#include <Windows.h>
#include <propsys.h>

// The spatial audio IIDs are defined in uuid.lib
#ifdef _MSC_VER
#pragma comment(lib, "uuid.lib")
#endif

LOG_CHANNEL(SpatialAudio);

namespace
{
	struct object_bed_entry
	{
		AudioObjectType type;
		const char* name;
	};

	// Channel order must match cellAudio's (L, R, C, LFE, BL, BR, SL, SR)
	std::vector<object_bed_entry> get_channel_bed(audio_channel_layout layout)
	{
		switch (layout)
		{
		case audio_channel_layout::mono:
			return {{AudioObjectType_FrontCenter, "FC"}};
		case audio_channel_layout::stereo:
			return {{AudioObjectType_FrontLeft, "FL"}, {AudioObjectType_FrontRight, "FR"}};
		case audio_channel_layout::stereo_lfe:
			return {{AudioObjectType_FrontLeft, "FL"}, {AudioObjectType_FrontRight, "FR"}, {AudioObjectType_LowFrequency, "LFE"}};
		case audio_channel_layout::quadraphonic:
			return {{AudioObjectType_FrontLeft, "FL"}, {AudioObjectType_FrontRight, "FR"}, {AudioObjectType_BackLeft, "BL"}, {AudioObjectType_BackRight, "BR"}};
		case audio_channel_layout::quadraphonic_lfe:
			return {{AudioObjectType_FrontLeft, "FL"}, {AudioObjectType_FrontRight, "FR"}, {AudioObjectType_BackLeft, "BL"}, {AudioObjectType_BackRight, "BR"}, {AudioObjectType_LowFrequency, "LFE"}};
		case audio_channel_layout::surround_5_1:
			return {{AudioObjectType_FrontLeft, "FL"}, {AudioObjectType_FrontRight, "FR"}, {AudioObjectType_FrontCenter, "FC"}, {AudioObjectType_LowFrequency, "LFE"}, {AudioObjectType_SideLeft, "SL"}, {AudioObjectType_SideRight, "SR"}};
		case audio_channel_layout::surround_7_1:
			return {{AudioObjectType_FrontLeft, "FL"}, {AudioObjectType_FrontRight, "FR"}, {AudioObjectType_FrontCenter, "FC"}, {AudioObjectType_LowFrequency, "LFE"}, {AudioObjectType_BackLeft, "BL"}, {AudioObjectType_BackRight, "BR"}, {AudioObjectType_SideLeft, "SL"}, {AudioObjectType_SideRight, "SR"}};
		default:
			return {};
		}
	}

	constexpr AudioObjectType all_static_objects[] =
	{
		AudioObjectType_FrontLeft,
		AudioObjectType_FrontRight,
		AudioObjectType_FrontCenter,
		AudioObjectType_LowFrequency,
		AudioObjectType_SideLeft,
		AudioObjectType_SideRight,
		AudioObjectType_BackLeft,
		AudioObjectType_BackRight,
		AudioObjectType_TopFrontLeft,
		AudioObjectType_TopFrontRight,
		AudioObjectType_TopBackLeft,
		AudioObjectType_TopBackRight,
		AudioObjectType_BottomFrontLeft,
		AudioObjectType_BottomFrontRight,
		AudioObjectType_BottomBackLeft,
		AudioObjectType_BottomBackRight,
		AudioObjectType_BackCenter,
	};

	bool mask_has(AudioObjectType mask, AudioObjectType type)
	{
		return type != AudioObjectType_None &&
			(static_cast<UINT32>(mask) & static_cast<UINT32>(type)) == static_cast<UINT32>(type);
	}

	u32 count_native_static_objects(AudioObjectType mask)
	{
		u32 count = 0;
		for (const AudioObjectType type : all_static_objects)
		{
			if (mask_has(mask, type))
				count++;
		}
		return count;
	}

	// Formats the static bed mask in standard AVR notation (e.g. 5.1, 7.1.4, 8.1.4.4)
	std::string bed_mask_to_string(AudioObjectType mask)
	{
		static constexpr AudioObjectType ear_objects[] =
		{
			AudioObjectType_FrontLeft,
			AudioObjectType_FrontRight,
			AudioObjectType_FrontCenter,
			AudioObjectType_SideLeft,
			AudioObjectType_SideRight,
			AudioObjectType_BackLeft,
			AudioObjectType_BackRight,
			AudioObjectType_BackCenter,
		};

		static constexpr AudioObjectType top_objects[] =
		{
			AudioObjectType_TopFrontLeft,
			AudioObjectType_TopFrontRight,
			AudioObjectType_TopBackLeft,
			AudioObjectType_TopBackRight,
		};

		static constexpr AudioObjectType bottom_objects[] =
		{
			AudioObjectType_BottomFrontLeft,
			AudioObjectType_BottomFrontRight,
			AudioObjectType_BottomBackLeft,
			AudioObjectType_BottomBackRight,
		};

		u32 ear = 0, top = 0, bottom = 0;
		for (const AudioObjectType type : ear_objects)
		{
			if (mask_has(mask, type))
				ear++;
		}
		for (const AudioObjectType type : top_objects)
		{
			if (mask_has(mask, type))
				top++;
		}
		for (const AudioObjectType type : bottom_objects)
		{
			if (mask_has(mask, type))
				bottom++;
		}

		std::string out = std::to_string(ear);
		if (mask_has(mask, AudioObjectType_LowFrequency))
			out += ".1";
		if (top)
			out += "." + std::to_string(top);
		if (bottom)
			out += "." + std::to_string(bottom);
		return out;
	}

	bool is_float32_format(const WAVEFORMATEX* format)
	{
		if (!format || format->nChannels != 1 || format->wBitsPerSample != 32)
		{
			return false;
		}

		if (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
		{
			return true;
		}

		if (format->wFormatTag != WAVE_FORMAT_EXTENSIBLE ||
			format->cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
		{
			return false;
		}

		static constexpr GUID subtype_ieee_float =
		{
			0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 }
		};

		const WAVEFORMATEXTENSIBLE* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format);
		return std::memcmp(&ext->SubFormat, &subtype_ieee_float, sizeof(subtype_ieee_float)) == 0;
	}
}

bool SpatialAudioBackend::OsSupported()
{
	const utils::OS_version os = utils::get_OS_version();
	return os.type == "windows" && (os.version_major > 10 || (os.version_major == 10 && os.version_patch >= MIN_OS_BUILD));
}

SpatialAudioBackend::SpatialAudioBackend()
	: AudioBackend()
	, m_notifier(m_state_cb_mutex, m_reset_req, m_state_callback, SpatialAudio)
{
	Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator{};

	if (!OsSupported())
	{
		SpatialAudio.error("Windows Spatial Audio requires Windows 10 version 1703 or newer");
		return;
	}

	// Device enumerator initialization follows XAudio2Backend
	if (HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED); SUCCEEDED(hr))
	{
		m_com_init_success = true;
	}

	if (HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&enumerator)); FAILED(hr))
	{
		SpatialAudio.error("CoCreateInstance() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
		return;
	}

	m_device_enumerator = std::move(enumerator);
}

SpatialAudioBackend::~SpatialAudioBackend()
{
	Close();

	if (m_com_init_success)
	{
		CoUninitialize();
	}
}

bool SpatialAudioBackend::Initialized()
{
	return m_device_enumerator != nullptr;
}

bool SpatialAudioBackend::Operational()
{
	return m_stream != nullptr && !m_reset_req.observe();
}

bool SpatialAudioBackend::DefaultDeviceChanged()
{
	return m_notifier.default_device_changed();
}

bool SpatialAudioBackend::Open(std::string_view dev_id, AudioFreq freq, AudioSampleSize /* sample_size */, AudioChannelCnt ch_cnt, audio_channel_layout layout)
{
	if (!Initialized())
	{
		SpatialAudio.error("Open() called uninitialized");
		return false;
	}

	std::lock_guard lock(m_cb_mutex);
	CloseUnlocked();

	const bool use_default_device = dev_id.empty() || dev_id == audio_device_enumerator::DEFAULT_DEV_ID;
	const std::string selected_dev_id = use_default_device ? get_default_render_device_id(*m_device_enumerator.Get(), SpatialAudio) : std::string{};

	if (use_default_device && selected_dev_id.empty())
	{
		return false;
	}

	Microsoft::WRL::ComPtr<IMMDevice> device{};
	if (HRESULT hr = m_device_enumerator->GetDevice(utf8_to_wchar(use_default_device ? selected_dev_id : std::string(dev_id)).c_str(), &device); FAILED(hr))
	{
		SpatialAudio.error("GetDevice() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
		return false;
	}

	if (HRESULT hr = device->Activate(__uuidof(ISpatialAudioClient), CLSCTX_INPROC_SERVER, nullptr, reinterpret_cast<void**>(m_spatial_client.GetAddressOf())); FAILED(hr))
	{
		SpatialAudio.error("Activate(ISpatialAudioClient) failed: %s (0x%08x). The device may not support Windows Spatial Audio.", hresult_to_name(hr), static_cast<u32>(hr));
		m_spatial_client = nullptr;
		return false;
	}

	// Object format is always mono float32, pick one matching the requested sampling rate
	WAVEFORMATEX object_format{};
	bool have_format = false;
	bool exact_rate = false;

	{
		Microsoft::WRL::ComPtr<IAudioFormatEnumerator> format_enum{};
		if (HRESULT hr = m_spatial_client->GetSupportedAudioObjectFormatEnumerator(&format_enum); FAILED(hr))
		{
			SpatialAudio.error("GetSupportedAudioObjectFormatEnumerator() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
			m_spatial_client = nullptr;
			return false;
		}

		UINT count = 0;
		if (HRESULT hr = format_enum->GetCount(&count); FAILED(hr))
		{
			SpatialAudio.error("IAudioFormatEnumerator::GetCount() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
			m_spatial_client = nullptr;
			return false;
		}

		for (UINT i = 0; i < count && !exact_rate; i++)
		{
			WAVEFORMATEX* format{};
			if (HRESULT hr = format_enum->GetFormat(i, &format); FAILED(hr))
			{
				break;
			}

			if (is_float32_format(format))
			{
				if (!have_format)
				{
					object_format = *format;
					have_format = true;
				}

				if (format->nSamplesPerSec == static_cast<DWORD>(freq))
				{
					object_format = *format;
					have_format = true;
					exact_rate = true;
				}
			}

			CoTaskMemFree(format);
		}
	}

	if (!have_format)
	{
		SpatialAudio.error("The spatial audio renderer provides no mono 32-bit float object format");
		m_spatial_client = nullptr;
		return false;
	}

	// This check is mostly for rsxaudio
	if (!exact_rate)
	{
		SpatialAudio.error("The spatial audio renderer of this device does not support the requested %u Hz rate (the most preferred endpoint format is %u Hz).", static_cast<u32>(freq), object_format.nSamplesPerSec);
		m_spatial_client = nullptr;
		return false;
	}

	if (HRESULT hr = m_spatial_client->GetNativeStaticObjectTypeMask(&m_native_mask); FAILED(hr))
	{
		SpatialAudio.error("GetNativeStaticObjectTypeMask() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
		m_spatial_client = nullptr;
		return false;
	}

	if (m_native_mask == AudioObjectType_None)
	{
		SpatialAudio.error("Windows Spatial Audio is not enabled for this device. Select a spatial sound format (e.g. 'Windows Sonic for Headphones') in the Windows sound settings of the device.");
		m_spatial_client = nullptr;
		return false;
	}

	m_sampling_rate = freq;
	// Spatial audio object format is 32-bit float only, so the 'Convert to 16-bit integer' is ignored
	m_sample_size = AudioSampleSize::FLOAT;

	setup_channel_layout(static_cast<u32>(ch_cnt), std::min<u32>(count_native_static_objects(m_native_mask), static_cast<u32>(ch_cnt)), layout, SpatialAudio);

	AudioObjectType static_mask = AudioObjectType_None;
	for (const object_bed_entry& entry : get_channel_bed(m_layout))
	{
		if (!mask_has(m_native_mask, entry.type))
		{
			SpatialAudio.error("The spatial renderer of this device does not expose the '%s' object required for layout %s", entry.name, m_layout);
			m_object_types.clear();
			m_spatial_client = nullptr;
			return false;
		}

		m_object_types.push_back(entry.type);
		static_mask = static_cast<AudioObjectType>(static_cast<UINT32>(static_mask) | static_cast<UINT32>(entry.type));
	}

	if (m_object_types.empty())
	{
		SpatialAudio.error("Unsupported channel layout %s", m_layout);
		m_spatial_client = nullptr;
		return false;
	}

	if (HRESULT hr = m_spatial_client->GetMaxFrameCount(&object_format, &m_max_frames); FAILED(hr) || m_max_frames == 0)
	{
		SpatialAudio.error("GetMaxFrameCount() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
		m_object_types.clear();
		m_spatial_client = nullptr;
		return false;
	}

	m_object_format = object_format;

	m_render_event = CreateEventEx(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
	if (!m_render_event)
	{
		SpatialAudio.error("CreateEventEx() failed (0x%08x)", static_cast<u32>(GetLastError()));
		m_object_types.clear();
		m_spatial_client = nullptr;
		return false;
	}

	SpatialAudioObjectRenderStreamActivationParams params{};
	params.ObjectFormat = &m_object_format;
	params.StaticObjectTypeMask = static_mask;
	params.MinDynamicObjectCount = 0;
	params.MaxDynamicObjectCount = 0;
	params.Category = AudioCategory_GameEffects;
	params.EventHandle = m_render_event;
	params.NotifyObject = nullptr;

	PROPVARIANT activation_params{};
	PropVariantInit(&activation_params);
	activation_params.vt = VT_BLOB;
	activation_params.blob.cbSize = sizeof(params);
	activation_params.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

	if (HRESULT hr = m_spatial_client->ActivateSpatialAudioStream(&activation_params, __uuidof(ISpatialAudioObjectRenderStream), reinterpret_cast<void**>(m_stream.GetAddressOf())); FAILED(hr) || !m_stream)
	{
		SpatialAudio.error("ActivateSpatialAudioStream() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
		CloseHandle(m_render_event);
		m_render_event = nullptr;
		m_object_types.clear();
		m_spatial_client = nullptr;
		return false;
	}

	if (FAILED(m_notifier.register_with(*m_device_enumerator.Get())))
	{
		CloseUnlocked();
		return false;
	}

	m_objects.assign(m_object_types.size(), nullptr);
	m_data_buf.resize(static_cast<usz>(m_max_frames) * get_channels() * sizeof(float));
	m_reset_req = false;

	if (use_default_device)
	{
		m_notifier.set_current_device(selected_dev_id);
	}

	// Once per layout configuration change
	if (std::string desc = fmt::format("%s, supported layout limits: %s, device: %s"
		, m_layout, bed_mask_to_string(m_native_mask)
		, use_default_device ? selected_dev_id : std::string(dev_id));
		desc != m_last_logged_layout)
	{
		SpatialAudio.notice("Selected channel layout: %s", desc);
		m_last_logged_layout = std::move(desc);
	}

	m_stop_req = false;
	m_render_thread = std::thread(&SpatialAudioBackend::RenderLoop, this);
	return true;
}

void SpatialAudioBackend::CloseUnlocked()
{
	m_stop_req = true;

	if (m_render_thread.joinable())
	{
		m_render_thread.join();
	}

	m_notifier.unregister_with(*m_device_enumerator.Get());

	if (m_stream)
	{
		// The stream is already dead after ReportError()
		if (!m_reset_req.observe())
		{
			if (HRESULT hr = m_stream->Stop(); FAILED(hr))
			{
				SpatialAudio.error("Stop() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
			}

			if (HRESULT hr = m_stream->Reset(); FAILED(hr))
			{
				SpatialAudio.error("Reset() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
			}
		}
	}

	m_objects.clear();
	m_object_types.clear();
	m_stream = nullptr;
	m_spatial_client = nullptr;
	m_native_mask = AudioObjectType_None;
	m_max_frames = 0;

	if (m_render_event)
	{
		CloseHandle(m_render_event);
		m_render_event = nullptr;
	}

	m_playing = false;
	m_last_sample.fill(0);
	m_reset_req = false;

	m_notifier.clear_state();
}

void SpatialAudioBackend::Close()
{
	std::lock_guard lock(m_cb_mutex);
	CloseUnlocked();
}

void SpatialAudioBackend::Play()
{
	if (m_stream == nullptr)
	{
		SpatialAudio.error("Play() called uninitialized");
		return;
	}

	if (m_playing) return;

	{
		std::lock_guard lock(m_cb_mutex);
		m_playing = true;
	}

	if (HRESULT hr = m_stream->Start(); FAILED(hr))
	{
		SpatialAudio.error("Start() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
	}
}

void SpatialAudioBackend::Pause()
{
	if (m_stream == nullptr)
	{
		SpatialAudio.error("Pause() called uninitialized");
		return;
	}

	if (!m_playing) return;

	{
		std::lock_guard lock(m_cb_mutex);
		m_playing = false;
	}

	if (HRESULT hr = m_stream->Stop(); FAILED(hr))
	{
		SpatialAudio.error("Stop() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
	}
}

f64 SpatialAudioBackend::GetCallbackFrameLen()
{
	if (m_stream == nullptr)
	{
		SpatialAudio.error("GetCallbackFrameLen() called uninitialized");
		return 0.01;
	}

	// m_max_frames is the upper bound of the pass size
	return std::max<f64>(static_cast<f64>(m_max_frames) / get_sampling_rate(), 0.01);
}

void SpatialAudioBackend::RenderLoop()
{
	if (HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED); FAILED(hr))
	{
		SpatialAudio.error("CoInitializeEx() failed on the render thread: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
		ReportError(hr);
		return;
	}

	u32 error_count = 0;

	while (!m_stop_req.observe())
	{
		// "any change to the render type or endpoint will cause that event to never be signaled"
		// https://learn.microsoft.com/en-us/windows/win32/coreaudio/render-spatial-sound-using-spatial-audio-objects
		if (WaitForSingleObject(m_render_event, 100) != WAIT_OBJECT_0)
		{
			if (m_stop_req.observe())
			{
				break;
			}

			if (m_playing && !m_reset_req.observe())
			{
				SpatialAudio.warning("Timed out waiting for the spatial audio render event, attempting Reset()");

				if (HRESULT hr = m_stream->Reset(); FAILED(hr))
				{
					SpatialAudio.error("Reset() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
					ReportError(hr);
				}
				else
				{
					m_objects.clear();
				}
			}

			continue;
		}

		if (!m_playing || m_reset_req.observe() || !m_stream)
		{
			continue;
		}

		UINT32 available_dynamic = 0;
		UINT32 frames = 0;

		if (HRESULT hr = m_stream->BeginUpdatingAudioObjects(&available_dynamic, &frames); FAILED(hr))
		{
			if (error_count++ < 5)
			{
				SpatialAudio.error("BeginUpdatingAudioObjects() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
			}

			if (error_count >= 5)
			{
				ReportError(hr);
			}

			continue;
		}

		error_count = 0;

		if (frames > m_max_frames)
		{
			SpatialAudio.error("Unexpected processing pass size of %u frames (maximum is %u)", frames, m_max_frames);
		}
		else if (frames > 0)
		{
			FillAudioObjects(frames);
		}

		if (HRESULT hr = m_stream->EndUpdatingAudioObjects(); FAILED(hr))
		{
			SpatialAudio.error("EndUpdatingAudioObjects() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
			ReportError(hr);
		}
	}

	CoUninitialize();
}

void SpatialAudioBackend::FillAudioObjects(UINT32 frames)
{
	const u32 ch_cnt = get_channels();
	const u32 frame_size = static_cast<u32>(sizeof(float)) * ch_cnt;
	const u32 bytes = frames * frame_size;

	ensure(bytes <= m_data_buf.size(), "Internal buffer is too small. Report to developers!");

	std::unique_lock lock(m_cb_mutex, std::defer_lock);
	if (lock.try_lock_for(std::chrono::microseconds{50}) && m_write_callback)
	{
		u32 written = std::min(m_write_callback(bytes, m_data_buf.data()), bytes);
		written -= written % frame_size;

		if (written >= frame_size)
		{
			memcpy(m_last_sample.data(), m_data_buf.data() + written - frame_size, frame_size);
		}

		for (u32 i = written; i < bytes; i += frame_size)
		{
			memcpy(m_data_buf.data() + i, m_last_sample.data(), frame_size);
		}
	}
	else
	{
		// Keep the stream fed while the callback is busy
		for (u32 i = 0; i < bytes; i += frame_size)
		{
			memcpy(m_data_buf.data() + i, m_last_sample.data(), frame_size);
		}
	}

	const f32* interleaved = reinterpret_cast<const f32*>(m_data_buf.data());

	for (u32 n = 0; n < static_cast<u32>(m_object_types.size()) && n < ch_cnt; n++)
	{
		if (!m_objects[n])
		{
			if (HRESULT hr = m_stream->ActivateSpatialAudioObject(m_object_types[n], &m_objects[n]); FAILED(hr))
			{
				SpatialAudio.error("ActivateSpatialAudioObject() failed: %s (0x%08x)", hresult_to_name(hr), static_cast<u32>(hr));
				continue;
			}
		}

		BYTE* buffer = nullptr;
		UINT32 buffer_bytes = 0;

		if (HRESULT hr = m_objects[n]->GetBuffer(&buffer, &buffer_bytes); FAILED(hr) || !buffer)
		{
			SpatialAudio.error("GetBuffer() failed for object %u: %s (0x%08x)", n, hresult_to_name(hr), static_cast<u32>(hr));
			continue;
		}

		const u32 dst_frames = buffer_bytes / static_cast<u32>(sizeof(float));
		const u32 copy_frames = std::min(frames, dst_frames);

		f32* dst = reinterpret_cast<f32*>(buffer);
		for (u32 f = 0; f < copy_frames; f++)
		{
			dst[f] = interleaved[f * ch_cnt + n];
		}

		for (u32 f = copy_frames; f < dst_frames; f++)
		{
			dst[f] = 0.f;
		}
	}
}

void SpatialAudioBackend::ReportError(HRESULT error) noexcept
{
	SpatialAudio.error("Windows Spatial Audio stream is not operational: %s (0x%08x)", hresult_to_name(error), static_cast<u32>(error));

	std::lock_guard lock(m_state_cb_mutex);

	if (!m_reset_req.test_and_set() && m_state_callback)
	{
		m_state_callback(AudioStateEvent::UNSPECIFIED_ERROR);
	}
}
