#pragma once

#ifndef _WIN32
#error "XAudio2 can only be built on Windows."
#endif

#include "Emu/Audio/win_audio_enumerator.h"

class xaudio2_enumerator final : public win_audio_enumerator
{
public:

	xaudio2_enumerator();
};
