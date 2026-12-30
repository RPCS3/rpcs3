#pragma once

#ifndef _WIN32
#error "Windows audio enumeration can only be built on Windows."
#endif

#include "Emu/Audio/audio_device_enumerator.h"
#include "util/logs.hpp"

#include <MMDeviceAPI.h>

// Shared IMMDevice-based output device enumeration for Windows audio backends
class win_audio_enumerator : public audio_device_enumerator
{
public:
	win_audio_enumerator(logs::channel& log);

	std::vector<audio_device> get_output_devices() override;

protected:
	// Optional per-endpoint inspection hook, called before a device is added to the result list
	virtual void inspect_endpoint(IMMDevice& /*endpoint*/, audio_device& /*dev*/) {}

private:
	logs::channel& m_log;
};
