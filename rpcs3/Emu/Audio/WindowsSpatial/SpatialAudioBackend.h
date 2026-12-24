#pragma once

#ifndef _WIN32
#error "Windows Spatial Audio can only be built on Windows."
#endif

#include "Emu/Audio/AudioBackend.h"
#include "Emu/Audio/win_endpoint_notifier.h"
#include "util/atomic.hpp"

#include <spatialaudioclient.h>
#include <wrl/client.h>
#include <MMDeviceAPI.h>

#include <array>
#include <thread>
#include <vector>

class SpatialAudioBackend final : public AudioBackend
{
public:
	SpatialAudioBackend();
	~SpatialAudioBackend() override;

	SpatialAudioBackend(const SpatialAudioBackend&) = delete;
	SpatialAudioBackend& operator=(const SpatialAudioBackend&) = delete;

	std::string_view GetName() const override { return "Windows Spatial Audio"sv; }

	// The API requires Windows 10 1703+, but the SDK declares it unconditionally, so this is a runtime check
	static bool OsSupported();

	bool Initialized() override;
	bool Operational() override;
	bool DefaultDeviceChanged() override;

	bool Open(std::string_view dev_id, AudioFreq freq, AudioSampleSize sample_size, AudioChannelCnt ch_cnt, audio_channel_layout layout) override;
	void Close() override;

	f64 GetCallbackFrameLen() override;

	void Play() override;
	void Pause() override;

private:
	// Windows 10 1703
	static constexpr int MIN_OS_BUILD = 15063;

	Microsoft::WRL::ComPtr<IMMDeviceEnumerator> m_device_enumerator{};
	Microsoft::WRL::ComPtr<ISpatialAudioClient> m_spatial_client{};
	Microsoft::WRL::ComPtr<ISpatialAudioObjectRenderStream> m_stream{};

	// Index-aligned with m_object_types
	std::vector<Microsoft::WRL::ComPtr<ISpatialAudioObject>> m_objects{};
	std::vector<AudioObjectType> m_object_types{};

	AudioObjectType m_native_mask = AudioObjectType_None;
	WAVEFORMATEX m_object_format{};
	UINT32 m_max_frames = 0;

	HANDLE m_render_event = nullptr;
	std::thread m_render_thread{};

	bool m_com_init_success = false;

	std::vector<u8> m_data_buf{};
	std::array<u8, sizeof(float) * static_cast<u32>(AudioChannelCnt::SURROUND_7_1)> m_last_sample{};

	atomic_t<bool> m_reset_req = false;
	atomic_t<bool> m_stop_req = false;

	win_endpoint_notifier m_notifier;

	std::string m_last_logged_layout{};

	void CloseUnlocked();
	void RenderLoop();
	void FillAudioObjects(UINT32 frames);
	void ReportError(HRESULT error) noexcept;
};
