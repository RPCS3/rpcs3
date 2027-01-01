#include "stdafx.h"
#include "buzzer_player.h"
#include "Emu/Audio/AudioBackend.h"
#include "Emu/emu_callbacks.h"
#include "Emu/system_config.h"
#include "Emu/IdManager.h"

#include "Utilities/bit_set.h"
#include "Utilities/mutex.h"

#include <bit>
#include <cmath>
#include <mutex>
#include <numbers>
#include <span>

namespace
{
	constexpr u32 BUZZER_SAMPLE_RATE = 48000;
	constexpr f32 BUZZER_VOLUME = 0.5f;
	constexpr u32 CHANNELS = 2;
	constexpr u32 BEEP_FREQ_HZ = 4186;  // NOTE_C8 (~4.2 kHz buzzer resonance peak)
	constexpr u32 COUNT_FREQ_HZ = 1175; // NOTE_D6

	constexpr usz ms_to_frames(u32 ms)
	{
		return static_cast<usz>(BUZZER_SAMPLE_RATE) * ms / 1000;
	}

	// Fade envelope durations (cover enough zero-crossings at 523–4186 Hz)
	constexpr usz FADE_IN_FRAMES  = ms_to_frames(1); // 1.0 ms = 48 frames
	constexpr usz FADE_OUT_FRAMES = ms_to_frames(4); // 4.0 ms = 192 frames

	constexpr f64 TWO_PI = std::numbers::pi_v<f64> * 2;
	constexpr std::array<u32, 5> HARMONICS = {1u, 3u, 5u, 7u, 9u};

	// Normalize peak to BUZZER_VOLUME and apply fade-in/fade-out envelope to a mono buffer
	void finalize_waveform(std::vector<f32>& wave)
	{
		const usz total_frames = wave.size();

		f32 peak = 1e-9f;
		for (const f32 s : wave)
		{
			peak = std::max(peak, std::abs(s));
		}

		const f32 norm = BUZZER_VOLUME / peak;
		for (f32& s : wave)
		{
			s *= norm;
		}

		const usz fade_in = std::min(FADE_IN_FRAMES, total_frames / 2);
		const usz fade_out = std::min(FADE_OUT_FRAMES, total_frames / 2);

		// Linear fade-in (preserves percussive onset)
		for (usz i = 0; i < fade_in; ++i)
		{
			wave[i] *= static_cast<f32>(i) / static_cast<f32>(fade_in);
		}

		// Raised-cosine fade-out (zero-derivative endpoints avoid clicks)
		for (usz i = 0; i < fade_out; ++i)
		{
			const f32 factor = 0.5f * (1.0f - std::cos(std::numbers::pi_v<f32> * static_cast<f32>(i) / static_cast<f32>(fade_out)));
			wave[total_frames - 1 - i] *= factor;
		}
	}

	void synthesize_tone_into(std::vector<f32>& wave, usz& idx, f64& phase, u32 freq, u32 duration_ms)
	{
		std::array<f64, HARMONICS.size()> coeff{};
		u32 harmonic_count = 0;
		for (u32 i = 0; i < ::size32(HARMONICS); ++i)
		{
			const f64 h_freq = static_cast<f64>(freq) * HARMONICS[i];
			if (h_freq >= 0.45 * BUZZER_SAMPLE_RATE)
			{
				break;
			}
			const f64 diff = (h_freq - 4500.0) / 1400.0;
			coeff[i] = (1.0 + 2.2 * std::exp(-(diff * diff))) / HARMONICS[i];
			harmonic_count = i + 1;
		}

		const usz frames = ms_to_frames(duration_ms);
		const f64 step = TWO_PI * freq / BUZZER_SAMPLE_RATE;
		for (usz i = 0; i < frames; ++i)
		{
			f64 sample = 0.0;
			for (u32 h = 0; h < harmonic_count; ++h)
			{
				sample += coeff[h] * std::sin(HARMONICS[h] * phase);
			}
			wave[idx++] = static_cast<f32>(sample);
			phase += step;
			if (phase >= TWO_PI)
			{
				phase -= TWO_PI;
			}
		}
	}

	std::vector<f32> generate_scale_wave(std::span<const u32> freqs, u32 note_ms, u32 repeat = 1, u32 final_note_ms = 0)
	{
		const u32 tail_ms = final_note_ms ? final_note_ms : note_ms;
		const usz total_notes = freqs.size() * repeat;
		const usz total_frames = (total_notes - 1) * ms_to_frames(note_ms) + ms_to_frames(tail_ms);

		std::vector<f32> wave(total_frames);
		f64 phase = 0.0;
		usz idx = 0;

		for (u32 r = 0; r < repeat; ++r)
		{
			for (usz i = 0; i < freqs.size(); ++i)
			{
				const bool is_last = (r + 1 == repeat && i + 1 == freqs.size());
				synthesize_tone_into(wave, idx, phase, freqs[i], is_last ? tail_ms : note_ms);
			}
		}

		finalize_waveform(wave);
		return wave;
	}

	std::vector<f32> generate_tone_wave(u32 freq, u32 duration_ms)
	{
		return generate_scale_wave({&freq, 1}, duration_ms);
	}

	void append_tone_with_gap(std::vector<f32>& wave, std::span<const f32> tone, usz gap_frames)
	{
		wave.insert(wave.end(), tone.begin(), tone.end());
		wave.insert(wave.end(), gap_frames, 0.0f);
	}

	constexpr std::array<u32, 2> DESCENDING_ALERT_FREQS = {6272, 5274};
	constexpr std::array<u32, 13> SIREN_FREQS = {3520, 3729, 3951, 4186, 4435, 4699, 4978, 5274, 5588, 5920, 6272, 6645, 7040};
	constexpr std::array<u32, 8> ARPEGGIO_FREQS = {587, 659, 698, 784, 880, 988, 1047, 1109};
	constexpr std::array<u32, 8> SCALE_C5_C6_FREQS = {523, 587, 659, 698, 784, 880, 988, 1047};
	constexpr std::array<u32, 8> SCALE_C6_C7_FREQS = {1047, 1175, 1319, 1397, 1568, 1760, 1976, 2093};

	enum class wave_cache_slot : u32
	{
		beep_3 = 0, // Shared across 0x01 (first 90 ms), 0x02, and 0x03
		short_long_alert,
		descending_alert,
		chromatic_siren,
		arpeggio,
		scale,
		click,
		count_4,    // Shared suffix across 0x0B..0x0F and 0x1F
		high_scale,
		slot_count
	};

	std::vector<f32> build_cached_waveform(wave_cache_slot slot)
	{
		switch (slot)
		{
		case wave_cache_slot::beep_3:
		{
			// 3 x [60 ms 4186 Hz tone, 30 ms silence]
			constexpr u32 count = 3;
			constexpr usz interval_frames = ms_to_frames(30);
			const std::vector<f32> tone = generate_tone_wave(BEEP_FREQ_HZ, 60);

			std::vector<f32> wave;
			wave.reserve(count * (tone.size() + interval_frames));
			for (u32 i = 0; i < count; ++i)
			{
				append_tone_with_gap(wave, tone, interval_frames);
			}
			return wave;
		}
		case wave_cache_slot::short_long_alert:
		{
			// 4 groups of [60 ms ON, 60 ms OFF, 480 ms ON, 60 ms OFF]
			constexpr u32 groups = 4;
			constexpr usz interval_frames = ms_to_frames(60);
			const std::vector<f32> short_tone = generate_tone_wave(BEEP_FREQ_HZ, 60);
			const std::vector<f32> long_tone = generate_tone_wave(BEEP_FREQ_HZ, 480);

			std::vector<f32> wave;
			wave.reserve(groups * (short_tone.size() + long_tone.size() + 2 * interval_frames));
			for (u32 i = 0; i < groups; ++i)
			{
				append_tone_with_gap(wave, short_tone, interval_frames);
				append_tone_with_gap(wave, long_tone, interval_frames);
			}
			return wave;
		}
		case wave_cache_slot::descending_alert: return generate_scale_wave(DESCENDING_ALERT_FREQS, 480, 1, 600);
		case wave_cache_slot::chromatic_siren:  return generate_scale_wave(SIREN_FREQS, 30);
		case wave_cache_slot::arpeggio:         return generate_scale_wave(ARPEGGIO_FREQS, 20, 3, 40);
		case wave_cache_slot::scale:            return generate_scale_wave(SCALE_C5_C6_FREQS, 250);
		case wave_cache_slot::click:            return generate_tone_wave(5000, 10);
		case wave_cache_slot::count_4:
		{
			// 4 x [40 ms 1175 Hz tone, 40 ms silence] + 120 ms tone
			constexpr u32 short_count = 4;
			constexpr usz interval_frames = ms_to_frames(40);
			const std::vector<f32> short_tone = generate_tone_wave(COUNT_FREQ_HZ, 40);
			const std::vector<f32> long_tone = generate_tone_wave(COUNT_FREQ_HZ, 120);

			std::vector<f32> wave;
			wave.reserve(short_count * (short_tone.size() + interval_frames) + long_tone.size());
			for (u32 i = 0; i < short_count; ++i)
			{
				append_tone_with_gap(wave, short_tone, interval_frames);
			}
			wave.insert(wave.end(), long_tone.begin(), long_tone.end());
			return wave;
		}
		case wave_cache_slot::high_scale:       return generate_scale_wave(SCALE_C6_C7_FREQS, 250);
		case wave_cache_slot::slot_count:       break;
		}
		return {};
	}
} // anonymous namespace

struct buzzer_voice_slot
{
	bool loop = false;
	u32 wave_pos = 0;             // Position in mono frames
	u32 loop_silence_frames = 0;  // Trailing silence frames for looped waveforms
	const f32* wave_data = nullptr;
	u32 wave_size = 0;            // Length in mono frames
	u64 owner_id = 0;
};

// Shared audio engine for all buzzer_player instances (g_fxo managed).
// Owns both lazily synthesized mono waveforms and backend lifecycle so backend teardown
// always completes before any waveform buffer is destroyed.
class buzzer_audio_manager
{
public:
	buzzer_audio_manager() = default;
	~buzzer_audio_manager()
	{
		std::lock_guard lock(m_init_mutex);
		close_backend_locked();
	}

	buzzer_audio_manager(const buzzer_audio_manager&) = delete;
	buzzer_audio_manager& operator=(const buzzer_audio_manager&) = delete;

	u64 register_instance()
	{
		std::lock_guard lock(m_init_mutex);
		const u64 id = m_next_owner_id++;
		if (m_registered_instance_count++ == 0)
		{
			ensure_backend_locked();
		}
		return id;
	}

	void unregister_instance(u64 owner_id)
	{
		stop(owner_id);

		std::lock_guard lock(m_init_mutex);
		if (m_registered_instance_count > 0 && --m_registered_instance_count == 0)
		{
			close_backend_locked();
		}
	}

	std::span<const f32> get_waveform(wave_cache_slot slot)
	{
		const u32 idx = std::to_underlying(slot);
		std::call_once(::at32(m_wave_flags, idx), [this, slot, idx]()
		{
			::at32(m_wave_cache, idx) = build_cached_waveform(slot);
		});
		return ::at32(m_wave_cache, idx);
	}

	void play(u64 owner_id, std::span<const f32> wave, bool loop = false, u32 loop_interval_ms = 0)
	{
		if (wave.empty() || !ensure_backend())
		{
			return;
		}

		std::lock_guard lock(m_slots_mutex);

		u32 target_idx = MAX_VOICE_SLOTS;
		u16 mask = m_active_mask;
		while (mask)
		{
			const u32 i = static_cast<u32>(std::countr_zero(mask));
			mask &= static_cast<u16>(mask - 1);

			if (m_voice_slots[i].owner_id == owner_id)
			{
				target_idx = i;
				break;
			}
		}

		if (target_idx == MAX_VOICE_SLOTS)
		{
			const u32 free_idx = static_cast<u32>(std::countr_one(m_active_mask));
			target_idx = (free_idx < MAX_VOICE_SLOTS) ? free_idx : 0;
		}

		auto& target_slot = m_voice_slots[target_idx];
		target_slot.owner_id = owner_id;
		target_slot.wave_data = wave.data();
		target_slot.wave_size = ::size32(wave);
		target_slot.wave_pos = 0;
		target_slot.loop = loop;
		target_slot.loop_silence_frames = loop ? ::narrow<u32>(ms_to_frames(loop_interval_ms)) : 0;

		m_active_mask |= static_cast<u16>(1u << target_idx);
	}

	void stop(u64 owner_id)
	{
		std::lock_guard lock(m_slots_mutex);

		u16 mask = m_active_mask;
		while (mask)
		{
			const u32 i = static_cast<u32>(std::countr_zero(mask));
			mask &= static_cast<u16>(mask - 1);

			if (m_voice_slots[i].owner_id == owner_id)
			{
				release_slot(i);
				break;
			}
		}
	}

	void check_device()
	{
		ensure_backend();
	}

	void notify_settings_changed()
	{
		m_state_flags += state_flag::config_dirty;
	}

private:
	enum class state_flag : u32
	{
		ready,
		config_dirty,
		device_maybe_changed,
		backend_error,

		__bitset_enum_max
	};

	static constexpr bs_t<state_flag> flags_need_reinit =
		state_flag::config_dirty + state_flag::device_maybe_changed + state_flag::backend_error;

	void release_slot(u32 slot_idx)
	{
		m_voice_slots[slot_idx] = {};
		m_active_mask &= static_cast<u16>(~(1u << slot_idx));
	}

	void close_backend_locked()
	{
		m_state_flags -= (state_flag::ready + flags_need_reinit);
		if (m_backend)
		{
			m_backend->SetWriteCallback(nullptr);
			m_backend->SetStateCallback(nullptr);
			m_backend->Close();
			m_backend.reset();
		}
	}

	bool ensure_backend()
	{
		const auto flags = m_state_flags.load();
		if (flags.test(state_flag::ready) && flags.none_of(flags_need_reinit))
		{
			return true;
		}

		std::lock_guard lock(m_init_mutex);
		return ensure_backend_locked();
	}

	bool ensure_backend_locked()
	{
		const auto flags = m_state_flags.load();
		if (flags.test(state_flag::ready) && flags.none_of(flags_need_reinit))
		{
			return true;
		}

		// Clear ready flag eagerly before inspecting/reopening so concurrent threads wait on m_init_mutex
		m_state_flags -= state_flag::ready;

		const bool had_config_dirty = m_state_flags.test_and_reset(state_flag::config_dirty);
		const bool had_device_change_signal = m_state_flags.test_and_reset(state_flag::device_maybe_changed);
		const bool had_backend_error = m_state_flags.load().test(state_flag::backend_error);

		const audio_renderer cur_renderer = g_cfg.audio.renderer.get();
		std::string cur_device = g_cfg.audio.audio_device.get();

		const bool settings_changed = !m_backend || m_opened_renderer != cur_renderer || m_opened_device != cur_device;
		const bool hw_device_changed = had_device_change_signal && m_backend && m_backend->DefaultDeviceChanged();
		const bool backend_broken = had_backend_error || (m_backend && !m_backend->Operational());
		const bool retry_from_null = m_backend && cur_renderer != audio_renderer::null && m_backend->GetName() == "Null"sv;

		if (!settings_changed && !hw_device_changed && !backend_broken && !retry_from_null)
		{
			m_state_flags += state_flag::ready;
			return true;
		}

		const auto now = steady_clock::now();

		// Rate-limit automatic retries after recent failure (but apply explicit settings changes immediately)
		if (!(had_config_dirty && settings_changed) && (now - m_last_init_fail_time < 500ms))
		{
			return m_backend && !backend_broken && !hw_device_changed;
		}

		if (!g_emu_callbacks.get_audio)
		{
			return false;
		}

		if (m_backend)
		{
			close_backend_locked();
		}

		auto backend = g_emu_callbacks.get_audio();
		if (!backend || !backend->Initialized())
		{
			m_last_init_fail_time = now;
			return false;
		}

		if (cur_renderer != audio_renderer::null && backend->GetName() == "Null"sv)
		{
			m_last_init_fail_time = now;
		}

		backend->SetStateCallback([this](AudioStateEvent event)
		{
			if (event == AudioStateEvent::DEFAULT_DEVICE_MAYBE_CHANGED)
			{
				m_state_flags += state_flag::device_maybe_changed;
			}
			else
			{
				m_state_flags += state_flag::backend_error;
			}
		});

		backend->SetWriteCallback([this](u32 byte_cnt, void* buffer) -> u32
		{
			return on_write_callback(byte_cnt, buffer);
		});

		if (!backend->Open(cur_device, AudioFreq::FREQ_48K, AudioSampleSize::FLOAT, AudioChannelCnt::STEREO, audio_channel_layout::stereo))
		{
			close_backend_locked();
			m_last_init_fail_time = now;
			return false;
		}

		m_opened_device = std::move(cur_device);
		m_opened_renderer = cur_renderer;

		backend->Play();
		m_backend = std::move(backend);
		m_state_flags -= (state_flag::backend_error + state_flag::device_maybe_changed);
		m_state_flags += state_flag::ready;
		return true;
	}

	u32 on_write_callback(u32 byte_cnt, void* buffer)
	{
		if (!buffer || byte_cnt == 0)
		{
			return byte_cnt;
		}

		std::memset(buffer, 0, byte_cnt);

		constexpr u32 frame_size = sizeof(f32) * CHANNELS;
		const u32 total_frames = byte_cnt / frame_size;
		if (total_frames == 0)
		{
			return byte_cnt;
		}

		f32* const out = static_cast<f32*>(buffer);
		u32 mixed_count = 0;

		{
			std::lock_guard lock(m_slots_mutex);

			u16 mask = m_active_mask;
			while (mask)
			{
				const u32 slot_idx = static_cast<u32>(std::countr_zero(mask));
				mask &= static_cast<u16>(mask - 1);

				auto& slot = m_voice_slots[slot_idx];
				const u64 cycle_frames = static_cast<u64>(slot.wave_size) + slot.loop_silence_frames;

				// Accumulate mono voices into left channel slots (out[f * 2]), then expand to stereo outside lock
				u32 written = 0;
				f32* dst = out;
				while (written < total_frames)
				{
					if (slot.wave_pos < slot.wave_size)
					{
						const u32 to_write = std::min(slot.wave_size - slot.wave_pos, total_frames - written);
						const f32* const src = slot.wave_data + slot.wave_pos;
						for (u32 i = 0; i < to_write; ++i, dst += CHANNELS)
						{
							*dst += src[i];
						}
						written += to_write;
						slot.wave_pos += to_write;
					}
					else
					{
						const u32 to_silence = static_cast<u32>(std::min<u64>(cycle_frames - slot.wave_pos, total_frames - written));
						written += to_silence;
						dst += static_cast<usz>(to_silence) * CHANNELS;
						slot.wave_pos += to_silence;
					}

					if (slot.wave_pos >= cycle_frames)
					{
						if (!slot.loop)
						{
							break;
						}
						slot.wave_pos = 0;
					}
				}

				mixed_count++;

				if (slot.wave_pos >= cycle_frames)
				{
					release_slot(slot_idx);
				}
			}
		}

		f32* const out_end = out + static_cast<usz>(total_frames) * CHANNELS;
		if (mixed_count == 1)
		{
			for (f32* frame = out; frame < out_end; frame += CHANNELS)
			{
				frame[1] = frame[0];
			}
		}
		else if (mixed_count > 1)
		{
			for (f32* frame = out; frame < out_end; frame += CHANNELS)
			{
				const f32 v = std::clamp(frame[0], -1.0f, 1.0f);
				frame[0] = v;
				frame[1] = v;
			}
		}

		return byte_cnt;
	}

	shared_mutex m_slots_mutex;
	u16 m_active_mask = 0;
	static constexpr u32 MAX_VOICE_SLOTS = sizeof(m_active_mask) * 8;
	std::array<buzzer_voice_slot, MAX_VOICE_SLOTS> m_voice_slots{};

	std::array<std::once_flag, static_cast<usz>(wave_cache_slot::slot_count)> m_wave_flags{};
	std::array<std::vector<f32>, static_cast<usz>(wave_cache_slot::slot_count)> m_wave_cache{};

	shared_mutex m_init_mutex;
	u64 m_next_owner_id = 1;
	u32 m_registered_instance_count = 0;
	std::shared_ptr<AudioBackend> m_backend;
	std::string m_opened_device;
	audio_renderer m_opened_renderer{audio_renderer::null};
	atomic_bs_t<state_flag> m_state_flags{};
	steady_clock::time_point m_last_init_fail_time{};
};

static buzzer_audio_manager* try_get_manager(u64 instance_id)
{
	return (instance_id != 0 && g_fxo->is_init()) ? g_fxo->try_get<buzzer_audio_manager>() : nullptr;
}

static void play_cached_slot(u64 instance_id, wave_cache_slot slot, bool loop = false, u32 loop_interval_ms = 0)
{
	if (auto* mgr = try_get_manager(instance_id))
	{
		mgr->play(instance_id, mgr->get_waveform(slot), loop, loop_interval_ms);
	}
}

buzzer_player::buzzer_player()
{
	if (g_fxo->is_init())
	{
		static shared_mutex s_fxo_init_mutex;
		std::lock_guard lock(s_fxo_init_mutex);
		g_fxo->need<buzzer_audio_manager>();
		m_instance_id = g_fxo->get<buzzer_audio_manager>().register_instance();
	}
}

buzzer_player::~buzzer_player()
{
	if (auto* mgr = try_get_manager(m_instance_id))
	{
		mgr->unregister_instance(m_instance_id);
	}
}

void buzzer_player::play_beep_1()
{
	if (auto* mgr = try_get_manager(m_instance_id))
	{
		mgr->play(m_instance_id, mgr->get_waveform(wave_cache_slot::beep_3).first(ms_to_frames(90)));
	}
}

void buzzer_player::play_beep_3()           { play_cached_slot(m_instance_id, wave_cache_slot::beep_3); }
void buzzer_player::play_periodic_burst()   { play_cached_slot(m_instance_id, wave_cache_slot::beep_3, true, 500); }
void buzzer_player::play_short_long_alert() { play_cached_slot(m_instance_id, wave_cache_slot::short_long_alert); }
void buzzer_player::play_descending_alert() { play_cached_slot(m_instance_id, wave_cache_slot::descending_alert); }
void buzzer_player::play_chromatic_siren()  { play_cached_slot(m_instance_id, wave_cache_slot::chromatic_siren, true, 270); }
void buzzer_player::play_arpeggio()         { play_cached_slot(m_instance_id, wave_cache_slot::arpeggio); }
void buzzer_player::play_scale()            { play_cached_slot(m_instance_id, wave_cache_slot::scale); }
void buzzer_player::play_click()            { play_cached_slot(m_instance_id, wave_cache_slot::click); }
void buzzer_player::play_high_scale()       { play_cached_slot(m_instance_id, wave_cache_slot::high_scale); }

void buzzer_player::play_count(u32 count)
{
	if (auto* mgr = try_get_manager(m_instance_id))
	{
		const usz offset = (4 - std::min(count, 4u)) * ms_to_frames(80);
		mgr->play(m_instance_id, mgr->get_waveform(wave_cache_slot::count_4).subspan(offset));
	}
}

void buzzer_player::stop()
{
	if (auto* mgr = try_get_manager(m_instance_id))
	{
		mgr->stop(m_instance_id);
	}
}

void buzzer_player::check_device()
{
	if (auto* mgr = try_get_manager(m_instance_id))
	{
		mgr->check_device();
	}
}

void buzzer_player::notify_settings_changed()
{
	if (g_fxo->is_init())
	{
		if (auto* mgr = g_fxo->try_get<buzzer_audio_manager>())
		{
			mgr->notify_settings_changed();
		}
	}
}
