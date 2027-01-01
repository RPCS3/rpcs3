#pragma once

#ifndef _WIN32
#error "Windows Spatial Audio can only be built on Windows."
#endif

#include "Emu/Audio/win_audio_enumerator.h"

class spatial_enumerator final : public win_audio_enumerator
{
public:

	spatial_enumerator();

protected:

	void inspect_endpoint(IMMDevice& endpoint, audio_device& dev) override;
};
