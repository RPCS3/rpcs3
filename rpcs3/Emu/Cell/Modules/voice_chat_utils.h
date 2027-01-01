#pragma once

#include "Emu/system_config.h"
#include "Emu/Audio/audio_utils.h"
#include "Emu/Audio/microphone_device.h"

#include <array>
#include <cmath>
#include <span>
#include <vector>

namespace voice_chat
{
	inline constexpr std::array<s16, 89> ima_step_table = {
		7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
		34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
		157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
		724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
		3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
		15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
	};

	inline constexpr std::array<s8, 16> ima_index_table = {
		-1, -1, -1, -1, 2, 4, 6, 8,
		-1, -1, -1, -1, 2, 4, 6, 8
	};

	inline u8 ima_encode_sample(s16 sample, s32& predictor, s32& index)
	{
		const s32 step = ima_step_table[index];
		s32 difference = static_cast<s32>(sample) - predictor;
		u8 nibble = 0;

		if (difference < 0)
		{
			nibble = 8;
			difference = -difference;
		}

		s32 delta = step >> 3;
		if (difference >= step)
		{
			nibble |= 4;
			difference -= step;
			delta += step;
		}
		if (difference >= (step >> 1))
		{
			nibble |= 2;
			difference -= step >> 1;
			delta += step >> 1;
		}
		if (difference >= (step >> 2))
		{
			nibble |= 1;
			delta += step >> 2;
		}

		predictor += (nibble & 8) ? -delta : delta;
		predictor = std::clamp(predictor, -32768, 32767);
		index = std::clamp(index + ima_index_table[nibble], 0, 88);
		return nibble;
	}

	inline s16 ima_decode_sample(u8 nibble, s32& predictor, s32& index)
	{
		const s32 step = ima_step_table[index];
		s32 delta = step >> 3;
		if (nibble & 4) delta += step;
		if (nibble & 2) delta += step >> 1;
		if (nibble & 1) delta += step >> 2;

		predictor += (nibble & 8) ? -delta : delta;
		predictor = std::clamp(predictor, -32768, 32767);
		index = std::clamp(index + ima_index_table[nibble & 0xf], 0, 88);
		return static_cast<s16>(predictor);
	}

	// Packs two 4-bit samples per byte, low nibble first
	inline void ima_encode(std::span<const s16> pcm, u8* out, s32& predictor, s32& index)
	{
		for (usz i = 0; i < pcm.size(); i++)
		{
			const u8 nibble = ima_encode_sample(pcm[i], predictor, index);
			if (i & 1)
				out[i / 2] |= nibble << 4;
			else
				out[i / 2] = nibble;
		}
	}

	inline void ima_decode(const u8* data, std::span<s16> pcm, s16 predictor_value, u8 step_index)
	{
		s32 predictor = predictor_value;
		s32 index = std::min<s32>(step_index, 88);

		for (usz i = 0; i < pcm.size(); i++)
		{
			const u8 byte = data[i / 2];
			const u8 nibble = (i & 1) ? byte >> 4 : byte & 0xf;
			pcm[i] = ima_decode_sample(nibble, predictor, index);
		}
	}

	inline f64 rms(std::span<const s16> pcm)
	{
		if (pcm.empty())
		{
			return 0.0;
		}

		f64 sum = 0.0;
		for (const s16 sample : pcm)
		{
			const f64 normalized = static_cast<f64>(sample) / 32768.0;
			sum += normalized * normalized;
		}

		return std::sqrt(sum / pcm.size());
	}

	// Signal level in the 0 to 10 range (4 dB steps above -60 dBFS)
	inline u32 signal_level(std::span<const s16> pcm)
	{
		const f64 db = 20.0 * std::log10(std::max(rms(pcm), 0.00001));
		return static_cast<u32>(std::clamp(std::lround((db + 60.0) / 4.0), 0l, 10l));
	}

	class microphone
	{
	public:
		microphone() = default;
		microphone(const microphone&) = delete;
		microphone& operator=(const microphone&) = delete;

		~microphone()
		{
			close();
		}

		static bool is_configured()
		{
			if (g_cfg.audio.microphone_type == microphone_handler::null)
			{
				return false;
			}

			const std::vector<std::string> devices = fmt::split(g_cfg.audio.microphone_devices.to_string(), {"@@@"});
			return !devices.empty() && !devices[0].empty();
		}

		bool open(u32 sample_rate)
		{
			close();

			if (!is_configured())
			{
				return false;
			}

			const std::vector<std::string> devices = fmt::split(g_cfg.audio.microphone_devices.to_string(), {"@@@"});
			const microphone_handler type = g_cfg.audio.microphone_type.get();
			device = microphone_device(type);
			device.set_registered(true);
			device.add_device(devices[0]);
			if (type == microphone_handler::singstar && devices.size() > 1 && !devices[1].empty())
			{
				device.add_device(devices[1]);
			}

			const u8 channels = (type == microphone_handler::singstar || type == microphone_handler::real_singstar) ? 2 : 1;
			if (device.open_microphone(CELLMIC_SIGTYPE_RAW, sample_rate, sample_rate, channels) != CELL_OK ||
				device.start_microphone() != CELL_OK)
			{
				device.close_microphone();
				return false;
			}

			opened = true;
			return true;
		}

		void close()
		{
			if (opened)
			{
				device.close_microphone();
				opened = false;
			}
		}

		bool is_open() const
		{
			return opened;
		}

		const microphone_device& get_device() const
		{
			return device;
		}

		// Appends the captured audio downmixed to mono with the voice chat microphone volume applied
		usz read(std::vector<s16>& out)
		{
			if (!opened)
			{
				return 0;
			}

			device.update_audio();
			std::array<u8, 8192> raw{};
			const u32 bytes = device.read_raw(raw.data(), raw.size());
			const u32 channels = device.get_num_channels();
			const u32 frame_bytes = channels * sizeof(s16);
			if (!bytes || !frame_bytes)
			{
				return 0;
			}

			const bool little_endian = device.get_datatype() == 0;
			const f32 mic_gain = audio::get_voice_chat_mic_volume();
			const usz old_size = out.size();
			out.reserve(old_size + bytes / frame_bytes);

			for (u32 offset = 0; offset + frame_bytes <= bytes; offset += frame_bytes)
			{
				s32 mixed = 0;
				for (u32 channel = 0; channel < channels; channel++)
				{
					const u8* src = raw.data() + offset + channel * sizeof(s16);
					if (little_endian)
					{
						le_t<s16> value{};
						std::memcpy(&value, src, sizeof(value));
						mixed += value;
					}
					else
					{
						be_t<s16> value{};
						std::memcpy(&value, src, sizeof(value));
						mixed += value;
					}
				}

				const f32 scaled = static_cast<f32>(mixed / static_cast<s32>(channels)) * mic_gain;
				out.push_back(static_cast<s16>(std::clamp(scaled, -32768.0f, 32767.0f)));
			}

			return out.size() - old_size;
		}

	private:
		microphone_device device{};
		bool opened = false;
	};
}
