#ifndef _WIN32
#error "XAudio2 can only be built on Windows."
#endif

#include "Emu/Audio/XAudio2/xaudio2_enumerator.h"
#include "util/logs.hpp"

LOG_CHANNEL(xaudio_dev_enum);

xaudio2_enumerator::xaudio2_enumerator() : win_audio_enumerator(xaudio_dev_enum)
{
}
