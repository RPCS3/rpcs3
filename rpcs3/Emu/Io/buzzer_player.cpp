#include "stdafx.h"
#include "buzzer_player.h"
#include "Emu/Audio/AudioBackend.h"
#include "Emu/emu_callbacks.h"
#include "Emu/system_config.h"
#include "Emu/IdManager.h"

#include <atomic>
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

	struct note_segment
	{
		u32 freq;
		u32 duration_ms;
	};

	constexpr usz ms_to_frames(u32 ms)
	{
		return static_cast<usz>(BUZZER_SAMPLE_RATE) * ms / 1000;
	}

	// Fade envelope durations (cover enough zero-crossings at 523–4186 Hz)
	constexpr usz FADE_IN_FRAMES  = ms_to_frames(1); // 1.0 ms = 48 frames
	constexpr usz FADE_OUT_FRAMES = ms_to_frames(4); // 4.0 ms = 192 frames

	constexpr f64 TWO_PI = std::numbers::pi_v<f64> * 2;
	constexpr std::array<u32, 5> HARMONICS = {1u, 3u, 5u, 7u, 9u};

	// Precomputed per-frequency harmonic coefficients (avoids std::exp in inner loop)
	struct harmonic_coeffs
	{
		std::array<f64, 5> coeff{};
		u32 count = 0;

		constexpr harmonic_coeffs() = default;

		explicit harmonic_coeffs(f64 freq)
		{
			for (u32 i = 0; i < HARMONICS.size(); ++i)
			{
				const f64 h_freq = freq * HARMONICS[i];
				if (h_freq >= 0.45 * BUZZER_SAMPLE_RATE)
					break;
				const f64 diff = (h_freq - 4500.0) / 1400.0;
				coeff[i] = (1.0 + 2.2 * std::exp(-(diff * diff))) / HARMONICS[i];
				count = i + 1;
			}
		}
	};

	f64 synthesize_buzzer_sample(f64 phase, const harmonic_coeffs& hc)
	{
		f64 wave = 0.0;
		for (u32 i = 0; i < hc.count; ++i)
		{
			wave += hc.coeff[i] * std::sin(HARMONICS[i] * phase);
		}
		return wave;
	}

	// Normalize peak to BUZZER_VOLUME and apply fade-in/fade-out envelope to a mono buffer
	void finalize_waveform(std::vector<f32>& wave)
	{
		if (wave.empty())
		{
			return;
		}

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
		const usz frames = ms_to_frames(duration_ms);
		const f64 step = TWO_PI * freq / BUZZER_SAMPLE_RATE;
		const harmonic_coeffs hc(freq);
		for (usz i = 0; i < frames; ++i)
		{
			wave[idx++] = static_cast<f32>(synthesize_buzzer_sample(phase, hc));
			phase += step;
			if (phase >= TWO_PI)
			{
				phase -= TWO_PI;
			}
		}
	}

	// Synthesize continuous-phase mono waveform from note segments and apply fade envelope
	std::vector<f32> generate_sequence_wave(std::span<const note_segment> notes)
	{
		usz total_frames = 0;
		for (const auto& note : notes)
		{
			total_frames += ms_to_frames(note.duration_ms);
		}

		std::vector<f32> wave(total_frames);
		f64 phase = 0.0;
		usz idx = 0;

		for (const auto& note : notes)
		{
			synthesize_tone_into(wave, idx, phase, note.freq, note.duration_ms);
		}

		finalize_waveform(wave);
		return wave;
	}

	std::vector<f32> generate_tone_wave(u32 freq, u32 duration_ms)
	{
		const note_segment seg{freq, duration_ms};
		return generate_sequence_wave({&seg, 1});
	}

	void append_tone_with_gap(std::vector<f32>& wave, std::span<const f32> tone, usz gap_frames)
	{
		wave.insert(wave.end(), tone.begin(), tone.end());
		wave.insert(wave.end(), gap_frames, 0.0f);
	}

	// Generate mono 4186 Hz beep sequence: count x [60 ms tone, 30 ms silence]
	std::vector<f32> generate_beep_wave(u32 count)
	{
		const std::vector<f32> tone = generate_tone_wave(BEEP_FREQ_HZ, 60);
		constexpr usz interval_frames = ms_to_frames(30);

		std::vector<f32> wave;
		wave.reserve(count * (tone.size() + interval_frames));

		for (u32 i = 0; i < count; ++i)
		{
			append_tone_with_gap(wave, tone, interval_frames);
		}

		return wave;
	}

	// Generate mono 0x04 short-long alert: 4 groups of [60 ON, 60 OFF, 480 ON, 60 OFF]
	std::vector<f32> generate_short_long_wave()
	{
		constexpr u32 groups = 4;
		const std::vector<f32> short_tone = generate_tone_wave(BEEP_FREQ_HZ, 60);
		const std::vector<f32> long_tone = generate_tone_wave(BEEP_FREQ_HZ, 480);
		constexpr usz interval_frames = ms_to_frames(60);

		std::vector<f32> wave;
		wave.reserve(groups * (short_tone.size() + long_tone.size() + 2 * interval_frames));

		for (u32 i = 0; i < groups; ++i)
		{
			append_tone_with_gap(wave, short_tone, interval_frames);
			append_tone_with_gap(wave, long_tone, interval_frames);
		}

		return wave;
	}

	// Generate mono 1175 Hz (NOTE_D6) count sequence: short_count x [40 ms tone, 40 ms silence] + 120 ms tone
	std::vector<f32> generate_count_wave(u32 short_count)
	{
		const std::vector<f32> short_tone = generate_tone_wave(COUNT_FREQ_HZ, 40);
		const std::vector<f32> long_tone = generate_tone_wave(COUNT_FREQ_HZ, 120);
		constexpr usz interval_frames = ms_to_frames(40);

		std::vector<f32> wave;
		wave.reserve(short_count * (short_tone.size() + interval_frames) + long_tone.size());

		for (u32 i = 0; i < short_count; ++i)
		{
			append_tone_with_gap(wave, short_tone, interval_frames);
		}

		wave.insert(wave.end(), long_tone.begin(), long_tone.end());
		return wave;
	}

	constexpr std::array<note_segment, 2> DESCENDING_ALERT_NOTES = {{{6272, 480}, {5274, 600}}};
	constexpr std::array<u32, 13> SIREN_FREQS = {3520, 3729, 3951, 4186, 4435, 4699, 4978, 5274, 5588, 5920, 6272, 6645, 7040};
	constexpr std::array<u32, 8> ARPEGGIO_FREQS = {587, 659, 698, 784, 880, 988, 1047, 1109};
	constexpr std::array<u32, 8> SCALE_C5_C6_FREQS = {523, 587, 659, 698, 784, 880, 988, 1047};
	constexpr std::array<u32, 8> SCALE_C6_C7_FREQS = {1047, 1175, 1319, 1397, 1568, 1760, 1976, 2093};

	// Generate mono continuous-phase scale/sweep without intermediate note vector allocations
	std::vector<f32> generate_scale_wave(std::span<const u32> freqs, u32 note_ms, u32 repeat = 1, u32 final_note_ms = 0)
	{
		if (freqs.empty() || repeat == 0)
		{
			return {};
		}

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

	enum class wave_cache_slot : usz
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
		case wave_cache_slot::beep_3:           return generate_beep_wave(3);
		case wave_cache_slot::short_long_alert: return generate_short_long_wave();
		case wave_cache_slot::descending_alert: return generate_sequence_wave(DESCENDING_ALERT_NOTES);
		case wave_cache_slot::chromatic_siren:  return generate_scale_wave(SIREN_FREQS, 30);
		case wave_cache_slot::arpeggio:         return generate_scale_wave(ARPEGGIO_FREQS, 20, 3, 40);
		case wave_cache_slot::scale:            return generate_scale_wave(SCALE_C5_C6_FREQS, 250);
		case wave_cache_slot::click:            return generate_tone_wave(5000, 10);
		case wave_cache_slot::count_4:          return generate_count_wave(4);
		case wave_cache_slot::high_scale:       return generate_scale_wave(SCALE_C6_C7_FREQS, 250);
		case wave_cache_slot::slot_count:       break;
		}
		return {};
	}
} // anonymous namespace

struct buzzer_voice_slot
{
	bool active = false;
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
		close_backend();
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
		const usz idx = static_cast<usz>(slot);
		std::call_once(m_wave_flags[idx], [this, slot, idx]()
		{
			m_wave_cache[idx] = build_cached_waveform(slot);
		});
		return m_wave_cache[idx];
	}

	void play(u64 owner_id, std::span<const f32> wave, bool loop = false, u32 loop_interval_ms = 0)
	{
		if (wave.empty() || !ensure_backend())
		{
			return;
		}

		std::lock_guard lock(m_slots_mutex);

		// Reuse existing slot owned by this instance, claim an inactive slot, or evict slot 0
		u32 target_idx = 0;
		bool found_owner = false;
		u32 first_free = MAX_VOICE_SLOTS;

		for (u32 i = 0; i < MAX_VOICE_SLOTS; ++i)
		{
			const auto& slot = m_voice_slots[i];
			if (slot.owner_id == owner_id)
			{
				target_idx = i;
				found_owner = true;
				break;
			}
			if (!slot.active && first_free == MAX_VOICE_SLOTS)
			{
				first_free = i;
			}
		}

		if (!found_owner)
		{
			target_idx = (first_free < MAX_VOICE_SLOTS) ? first_free : 0;
		}

		auto& target_slot = m_voice_slots[target_idx];
		target_slot.owner_id = owner_id;
		target_slot.wave_data = wave.data();
		target_slot.wave_size = static_cast<u32>(wave.size());
		target_slot.wave_pos = 0;
		target_slot.loop = loop;
		target_slot.loop_silence_frames = loop ? static_cast<u32>(ms_to_frames(loop_interval_ms)) : 0;
		target_slot.active = true;

		m_active_mask |= static_cast<u16>(1u << target_idx);
	}

	void stop(u64 owner_id)
	{
		std::lock_guard lock(m_slots_mutex);

		u16 mask = m_active_mask;
		while (mask)
		{
			const u32 i = std::countr_zero(mask);
			mask &= static_cast<u16>(mask - 1);

			if (m_voice_slots[i].owner_id == owner_id)
			{
				release_slot(i);
			}
		}
	}

	bool is_playing(u64 owner_id) const
	{
		std::lock_guard lock(m_slots_mutex);

		u16 mask = m_active_mask;
		while (mask)
		{
			const u32 i = std::countr_zero(mask);
			mask &= static_cast<u16>(mask - 1);

			const auto& slot = m_voice_slots[i];
			if (slot.owner_id == owner_id && slot.active)
			{
				return true;
			}
		}

		return false;
	}

	void check_device()
	{
		ensure_backend();
	}

	void notify_settings_changed()
	{
		m_state_flags.fetch_or(FLAG_CONFIG_DIRTY, std::memory_order_release);
	}

private:
	static constexpr u32 FLAG_READY                = 1u << 0;
	static constexpr u32 FLAG_CONFIG_DIRTY         = 1u << 1;
	static constexpr u32 FLAG_DEVICE_MAYBE_CHANGED = 1u << 2;
	static constexpr u32 FLAG_BACKEND_ERROR        = 1u << 3;
	static constexpr u32 FLAGS_NEED_REINIT         = FLAG_CONFIG_DIRTY | FLAG_DEVICE_MAYBE_CHANGED | FLAG_BACKEND_ERROR;

	void release_slot(u32 slot_idx)
	{
		auto& slot = m_voice_slots[slot_idx];
		slot.active = false;
		slot.loop = false;
		slot.loop_silence_frames = 0;
		slot.owner_id = 0;
		m_active_mask &= static_cast<u16>(~(1u << slot_idx));
	}

	void close_backend_locked()
	{
		m_state_flags.fetch_and(~(FLAG_READY | FLAG_DEVICE_MAYBE_CHANGED | FLAG_BACKEND_ERROR | FLAG_CONFIG_DIRTY), std::memory_order_acq_rel);
		if (m_backend)
		{
			m_backend->SetWriteCallback(nullptr);
			m_backend->SetStateCallback(nullptr);
			m_backend->Close();
			m_backend.reset();
		}
	}

	void close_backend()
	{
		std::lock_guard lock(m_init_mutex);
		close_backend_locked();
	}

	bool ensure_backend()
	{
		const u32 flags = m_state_flags.load(std::memory_order_acquire);
		if ((flags & FLAG_READY) && !(flags & FLAGS_NEED_REINIT))
		{
			return true;
		}

		std::lock_guard lock(m_init_mutex);
		return ensure_backend_locked();
	}

	bool ensure_backend_locked()
	{
		const u32 flags = m_state_flags.load(std::memory_order_acquire);
		if ((flags & FLAG_READY) && !(flags & FLAGS_NEED_REINIT))
		{
			return true;
		}

		// Clear FLAG_READY eagerly before inspecting/reopening so concurrent threads wait on m_init_mutex
		m_state_flags.fetch_and(~FLAG_READY, std::memory_order_acq_rel);

		const bool had_config_dirty = (m_state_flags.fetch_and(~FLAG_CONFIG_DIRTY, std::memory_order_acq_rel) & FLAG_CONFIG_DIRTY) != 0;
		const bool had_device_change_signal = (m_state_flags.fetch_and(~FLAG_DEVICE_MAYBE_CHANGED, std::memory_order_acq_rel) & FLAG_DEVICE_MAYBE_CHANGED) != 0;
		const bool had_backend_error = (m_state_flags.load(std::memory_order_acquire) & FLAG_BACKEND_ERROR) != 0;

		const audio_renderer cur_renderer = g_cfg.audio.renderer.get();
		const std::string cur_device = g_cfg.audio.audio_device.get();

		const bool renderer_changed = (m_backend && m_opened_renderer != cur_renderer);
		const bool device_setting_changed = (m_backend && m_opened_device != cur_device);
		const bool hw_device_changed = had_device_change_signal && m_backend && m_backend->DefaultDeviceChanged();
		const bool backend_broken = had_backend_error || (m_backend && !m_backend->Operational());
		const bool is_null_backend = (m_backend && m_backend->GetName() == "Null"sv);
		const bool should_retry_from_null = is_null_backend && (cur_renderer != audio_renderer::null);

		if (m_backend && !renderer_changed && !device_setting_changed && !hw_device_changed && !backend_broken && !should_retry_from_null)
		{
			m_state_flags.fetch_or(FLAG_READY, std::memory_order_release);
			return true;
		}

		const auto now = steady_clock::now();

		// Rate-limit automatic retries after recent failure (but apply explicit settings changes immediately)
		const bool config_changed = had_config_dirty && (!m_backend || renderer_changed || device_setting_changed);
		if (!config_changed && (now - m_last_init_fail_time < 500ms))
		{
			// Only keep using an existing non-broken Null fallback during rate limit; broken backends must report false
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

		// Record failure if we got a Null backend when a real one was configured
		if (cur_renderer != audio_renderer::null && backend->GetName() == "Null"sv)
		{
			m_last_init_fail_time = now;
		}

		backend->SetStateCallback([this](AudioStateEvent event)
			{
				if (event == AudioStateEvent::DEFAULT_DEVICE_MAYBE_CHANGED)
				{
					m_state_flags.fetch_or(FLAG_DEVICE_MAYBE_CHANGED, std::memory_order_release);
				}
				else
				{
					m_state_flags.fetch_or(FLAG_BACKEND_ERROR, std::memory_order_release);
				}
			});

		backend->SetWriteCallback([this](u32 byte_cnt, void* buffer) -> u32
			{
				return on_write_callback(byte_cnt, buffer);
			});

		m_opened_device = cur_device;
		m_opened_renderer = cur_renderer;

		if (!backend->Open(cur_device, AudioFreq::FREQ_48K, AudioSampleSize::FLOAT, AudioChannelCnt::STEREO, audio_channel_layout::stereo))
		{
			close_backend_locked();
			m_last_init_fail_time = now;
			return false;
		}

		backend->Play();
		m_backend = std::move(backend);
		m_state_flags.fetch_and(~(FLAG_BACKEND_ERROR | FLAG_DEVICE_MAYBE_CHANGED), std::memory_order_release);
		m_state_flags.fetch_or(FLAG_READY, std::memory_order_release);
		return true;
	}

	u32 on_write_callback(u32 byte_cnt, void* buffer)
	{
		constexpr u32 frame_size = sizeof(f32) * CHANNELS;
		if (!buffer || byte_cnt < frame_size)
		{
			if (buffer && byte_cnt > 0)
			{
				std::memset(buffer, 0, byte_cnt);
			}
			return byte_cnt;
		}

		const u32 total_frames = byte_cnt / frame_size;
		const u32 used_bytes = total_frames * frame_size;
		f32* const out = static_cast<f32*>(buffer);
		u32 mixed_count = 0;

		if (used_bytes < byte_cnt)
		{
			std::memset(static_cast<u8*>(buffer) + used_bytes, 0, byte_cnt - used_bytes);
		}

		{
			std::lock_guard lock(m_slots_mutex);

			u16 mask = m_active_mask;
			while (mask)
			{
				const u32 slot_idx = std::countr_zero(mask);
				mask &= static_cast<u16>(mask - 1);

				auto& slot = m_voice_slots[slot_idx];
				const u64 cycle_frames = static_cast<u64>(slot.wave_size) + slot.loop_silence_frames;
				if (!slot.active || !slot.wave_data || slot.wave_size == 0 || slot.wave_pos >= cycle_frames)
				{
					release_slot(slot_idx);
					continue;
				}

				// Accumulate mono voices into left channel elements (out[f * 2]), then expand to stereo below
				u32 written = 0;
				while (written < total_frames)
				{
					if (slot.wave_pos < slot.wave_size)
					{
						const u32 to_write = std::min(slot.wave_size - slot.wave_pos, total_frames - written);
						const f32* const src = slot.wave_data + slot.wave_pos;

						if (mixed_count == 0)
						{
							for (u32 i = 0; i < to_write; ++i)
							{
								out[(written + i) * CHANNELS] = src[i];
							}
						}
						else
						{
							for (u32 i = 0; i < to_write; ++i)
							{
								out[(written + i) * CHANNELS] += src[i];
							}
						}

						written += to_write;
						slot.wave_pos += to_write;
					}
					else
					{
						const u32 to_silence = static_cast<u32>(std::min<u64>(cycle_frames - slot.wave_pos, total_frames - written));
						if (mixed_count == 0)
						{
							for (u32 i = 0; i < to_silence; ++i)
							{
								out[(written + i) * CHANNELS] = 0.0f;
							}
						}

						written += to_silence;
						slot.wave_pos += to_silence;
					}

					if (slot.wave_pos >= cycle_frames)
					{
						if (slot.loop)
						{
							slot.wave_pos = 0;
						}
						else
						{
							break;
						}
					}
				}

				if (mixed_count == 0 && written < total_frames)
				{
					for (u32 i = written; i < total_frames; ++i)
					{
						out[i * CHANNELS] = 0.0f;
					}
				}

				mixed_count++;

				if (slot.wave_pos >= cycle_frames && !slot.loop)
				{
					release_slot(slot_idx);
				}
			}
		}

		if (mixed_count == 0)
		{
			std::memset(buffer, 0, used_bytes);
		}
		else if (mixed_count > 1)
		{
			for (u32 i = 0; i < total_frames; ++i)
			{
				const f32 v = std::clamp(out[i * CHANNELS], -1.0f, 1.0f);
				out[i * CHANNELS] = v;
				out[i * CHANNELS + 1] = v;
			}
		}
		else
		{
			for (u32 i = 0; i < total_frames; ++i)
			{
				out[i * CHANNELS + 1] = out[i * CHANNELS];
			}
		}

		return byte_cnt;
	}

	mutable std::mutex m_slots_mutex;
	u16 m_active_mask = 0;
	static constexpr usz MAX_VOICE_SLOTS = sizeof(m_active_mask) * 8;
	std::array<buzzer_voice_slot, MAX_VOICE_SLOTS> m_voice_slots{};

	std::array<std::once_flag, static_cast<usz>(wave_cache_slot::slot_count)> m_wave_flags{};
	std::array<std::vector<f32>, static_cast<usz>(wave_cache_slot::slot_count)> m_wave_cache{};

	std::mutex m_init_mutex;
	u64 m_next_owner_id = 1;
	u32 m_registered_instance_count = 0;
	std::shared_ptr<AudioBackend> m_backend;
	std::string m_opened_device;
	audio_renderer m_opened_renderer{audio_renderer::null};
	std::atomic<u32> m_state_flags{0};
	steady_clock::time_point m_last_init_fail_time{};
};

static buzzer_audio_manager* try_get_manager(u64 instance_id)
{
	return (instance_id != 0 && g_fxo->is_init()) ? g_fxo->try_get<buzzer_audio_manager>() : nullptr;
}

buzzer_player::buzzer_player()
	: m_instance_id([]() -> u64
	{
		if (g_fxo->is_init())
		{
			static std::mutex s_fxo_init_mutex;
			std::lock_guard lock(s_fxo_init_mutex);
			g_fxo->need<buzzer_audio_manager>();
			return g_fxo->get<buzzer_audio_manager>().register_instance();
		}
		return 0;
	}())
{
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
	play(wave_id::beep_1);
}

void buzzer_player::play_beep_3()
{
	play(wave_id::beep_3);
}

void buzzer_player::play_periodic_burst()
{
	play(wave_id::periodic_burst);
}

void buzzer_player::play_short_long_alert()
{
	play(wave_id::short_long_alert);
}

void buzzer_player::play_descending_alert()
{
	play(wave_id::descending_alert);
}

void buzzer_player::play_chromatic_siren()
{
	play(wave_id::chromatic_siren);
}

void buzzer_player::play_arpeggio()
{
	play(wave_id::arpeggio);
}

void buzzer_player::play_scale()
{
	play(wave_id::scale);
}

void buzzer_player::play_click()
{
	play(wave_id::click);
}

void buzzer_player::play_count(u32 count)
{
	play(wave_id::count, count);
}

void buzzer_player::play_high_scale()
{
	play(wave_id::high_scale);
}

void buzzer_player::stop()
{
	if (auto* mgr = try_get_manager(m_instance_id))
	{
		mgr->stop(m_instance_id);
	}
}

bool buzzer_player::is_playing() const
{
	if (const auto* mgr = try_get_manager(m_instance_id))
	{
		return mgr->is_playing(m_instance_id);
	}

	return false;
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

void buzzer_player::play(wave_id id, u32 count)
{
	auto* mgr = try_get_manager(m_instance_id);
	if (!mgr)
	{
		return;
	}

	std::span<const f32> wave;
	bool loop = false;
	u32 loop_interval_ms = 0;

	switch (id)
	{
	case wave_id::beep_1:
	{
		wave = mgr->get_waveform(wave_cache_slot::beep_3).first(ms_to_frames(90));
		break;
	}
	case wave_id::beep_3:
	{
		wave = mgr->get_waveform(wave_cache_slot::beep_3);
		break;
	}
	case wave_id::periodic_burst:
	{
		wave = mgr->get_waveform(wave_cache_slot::beep_3);
		loop = true;
		loop_interval_ms = 500;
		break;
	}
	case wave_id::short_long_alert:
	{
		wave = mgr->get_waveform(wave_cache_slot::short_long_alert);
		break;
	}
	case wave_id::descending_alert:
	{
		wave = mgr->get_waveform(wave_cache_slot::descending_alert);
		break;
	}
	case wave_id::chromatic_siren:
	{
		wave = mgr->get_waveform(wave_cache_slot::chromatic_siren);
		loop = true;
		loop_interval_ms = 270;
		break;
	}
	case wave_id::arpeggio:
	{
		wave = mgr->get_waveform(wave_cache_slot::arpeggio);
		break;
	}
	case wave_id::scale:
	{
		wave = mgr->get_waveform(wave_cache_slot::scale);
		break;
	}
	case wave_id::click:
	{
		wave = mgr->get_waveform(wave_cache_slot::click);
		break;
	}
	case wave_id::count:
	{
		wave = mgr->get_waveform(wave_cache_slot::count_4).subspan((4 - std::min(count, 4u)) * ms_to_frames(80));
		break;
	}
	case wave_id::high_scale:
	{
		wave = mgr->get_waveform(wave_cache_slot::high_scale);
		break;
	}
	}

	mgr->play(m_instance_id, wave, loop, loop_interval_ms);
}
