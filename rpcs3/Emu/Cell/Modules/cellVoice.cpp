#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"
#include "Emu/IdManager.h"
#include "Emu/System.h"
#include "Emu/system_config.h"

#include "Emu/Cell/lv2/sys_event.h"
#include "Emu/Cell/lv2/sys_process.h"
#include "cellVoice.h"
#include "cellMic.h"
#include "voice_chat_utils.h"

LOG_CHANNEL(cellVoice);

template<>
void fmt_class_string<CellVoiceError>::format(std::string& out, u64 arg)
{
	format_enum(out, arg, [](auto error)
	{
		switch (error)
		{
			STR_CASE(CELL_VOICE_ERROR_ADDRESS_INVALID);
			STR_CASE(CELL_VOICE_ERROR_ARGUMENT_INVALID);
			STR_CASE(CELL_VOICE_ERROR_CONTAINER_INVALID);
			STR_CASE(CELL_VOICE_ERROR_DEVICE_NOT_PRESENT);
			STR_CASE(CELL_VOICE_ERROR_EVENT_DISPATCH);
			STR_CASE(CELL_VOICE_ERROR_EVENT_QUEUE);
			STR_CASE(CELL_VOICE_ERROR_GENERAL);
			STR_CASE(CELL_VOICE_ERROR_LIBVOICE_INITIALIZED);
			STR_CASE(CELL_VOICE_ERROR_LIBVOICE_NOT_INIT);
			STR_CASE(CELL_VOICE_ERROR_NOT_IMPLEMENTED);
			STR_CASE(CELL_VOICE_ERROR_PORT_INVALID);
			STR_CASE(CELL_VOICE_ERROR_RESOURCE_INSUFFICIENT);
			STR_CASE(CELL_VOICE_ERROR_SERVICE_ATTACHED);
			STR_CASE(CELL_VOICE_ERROR_SERVICE_DETACHED);
			STR_CASE(CELL_VOICE_ERROR_SERVICE_HANDLE);
			STR_CASE(CELL_VOICE_ERROR_SERVICE_NOT_FOUND);
			STR_CASE(CELL_VOICE_ERROR_SHAREDMEMORY);
			STR_CASE(CELL_VOICE_ERROR_TOPOLOGY);
		}

		return unknown;
	});
}

namespace
{
	constexpr u32 voice_sample_rate = 16000;
	constexpr u32 voice_output_rate = 48000;
	constexpr u32 voice_frame_ms = 20;
	constexpr u32 voice_frame_samples = voice_sample_rate / 1000 * voice_frame_ms;
	constexpr u32 voice_frame_header_size = 4;
	constexpr u8 voice_frame_magic_8k = 0xa8;
	constexpr u8 voice_frame_magic_16k = 0xa6;
	constexpr u32 voice_max_buffered_frames = 100;
	constexpr u32 voice_max_catchup_frames = 5;
	constexpr usz voice_mic_max_pending = voice_frame_samples * 5;
	constexpr usz voice_output_prebuffer = voice_output_rate / 1000 * 40;
	constexpr usz voice_output_max = voice_output_rate / 1000 * 200;
	constexpr usz voice_max_connections = 256;
	constexpr u32 voice_default_pcm_buffer = 0x4000;
	constexpr u32 voice_max_pcm_buffer = 0xfc00;

	using voice_frame = std::array<f32, voice_frame_samples>;

	bool is_input_port(u32 type)
	{
		return type <= CELLVOICE_PORTTYPE_IN_VOICE;
	}

	bool is_output_port(u32 type)
	{
		return type >= CELLVOICE_PORTTYPE_OUT_PCMAUDIO && type <= CELLVOICE_PORTTYPE_OUT_SECONDARY;
	}

	bool is_low_rate(u32 bitrate)
	{
		return bitrate <= CELLVOICE_BITRATE_7300;
	}

	u32 voice_frame_size_for_magic(u8 magic)
	{
		switch (magic)
		{
		case voice_frame_magic_8k: return voice_frame_header_size + voice_frame_samples / 4;
		case voice_frame_magic_16k: return voice_frame_header_size + voice_frame_samples / 2;
		default: return 0;
		}
	}

	u32 voice_frame_size(u32 bitrate)
	{
		return voice_frame_size_for_magic(is_low_rate(bitrate) ? voice_frame_magic_8k : voice_frame_magic_16k);
	}

	u32 pcm_sample_size(u32 type)
	{
		switch (type)
		{
		case CELLVOICE_PCM_SHORT:
		case CELLVOICE_PCM_SHORT_LITTLE_ENDIAN:
			return 2;
		default:
			return 4;
		}
	}

	u32 port_frame_size(const CellVoicePortParam& info)
	{
		switch (info.portType)
		{
		case CELLVOICE_PORTTYPE_IN_VOICE:
		case CELLVOICE_PORTTYPE_OUT_VOICE:
			return voice_frame_size(info.voice.bitrate);
		case CELLVOICE_PORTTYPE_IN_PCMAUDIO:
		case CELLVOICE_PORTTYPE_OUT_PCMAUDIO:
			return pcm_sample_size(info.pcmaudio.format.dataType);
		default:
			return voice_frame_samples * sizeof(s16);
		}
	}

	u32 voice_threshold_frames(const CellVoicePortParam& info)
	{
		return std::clamp<u32>((info.threshold + voice_frame_ms - 1) / voice_frame_ms, 2, voice_max_buffered_frames);
	}

	usz port_capacity(const CellVoicePortParam& info)
	{
		switch (info.portType)
		{
		case CELLVOICE_PORTTYPE_IN_VOICE:
			return usz{voice_frame_size(info.voice.bitrate)} * std::max(voice_max_buffered_frames, voice_threshold_frames(info) * 2);
		case CELLVOICE_PORTTYPE_OUT_VOICE:
			return usz{voice_frame_size(info.voice.bitrate)} * voice_max_buffered_frames;
		case CELLVOICE_PORTTYPE_IN_PCMAUDIO:
		case CELLVOICE_PORTTYPE_OUT_PCMAUDIO:
		{
			const u32 sample_size = pcm_sample_size(info.pcmaudio.format.dataType);
			const u32 size = info.pcmaudio.bufSize ? std::clamp<u32>(info.pcmaudio.bufSize, voice_frame_samples * sample_size, voice_max_pcm_buffer) : voice_default_pcm_buffer;
			return size - size % sample_size;
		}
		default:
			return 0;
		}
	}

	s16 to_s16(f32 value)
	{
		return static_cast<s16>(std::clamp(value * 32768.0f, -32768.0f, 32767.0f));
	}

	f32 read_pcm_sample(std::span<const u8> src, usz pos, u32 type)
	{
		switch (type)
		{
		case CELLVOICE_PCM_FLOAT: return read_from_ptr<be_t<f32>>(src, pos);
		case CELLVOICE_PCM_FLOAT_LITTLE_ENDIAN: return read_from_ptr<le_t<f32>>(src, pos);
		case CELLVOICE_PCM_SHORT: return static_cast<s16>(read_from_ptr<be_t<s16>>(src, pos)) / 32768.0f;
		case CELLVOICE_PCM_SHORT_LITTLE_ENDIAN: return static_cast<s16>(read_from_ptr<le_t<s16>>(src, pos)) / 32768.0f;
		case CELLVOICE_PCM_INTEGER: return static_cast<f32>(static_cast<s32>(read_from_ptr<be_t<s32>>(src, pos)) / 2147483648.0);
		case CELLVOICE_PCM_INTEGER_LITTLE_ENDIAN: return static_cast<f32>(static_cast<s32>(read_from_ptr<le_t<s32>>(src, pos)) / 2147483648.0);
		default: return 0.0f;
		}
	}

	void write_pcm_sample(std::span<u8> dst, usz pos, f32 value, u32 type)
	{
		value = std::clamp(value, -1.0f, 1.0f);
		const s32 int_value = static_cast<s32>(std::clamp(value * 2147483648.0, -2147483648.0, 2147483647.0));

		switch (type)
		{
		case CELLVOICE_PCM_FLOAT: write_to_ptr<be_t<f32>>(dst, pos, value); break;
		case CELLVOICE_PCM_FLOAT_LITTLE_ENDIAN: write_to_ptr<le_t<f32>>(dst, pos, value); break;
		case CELLVOICE_PCM_SHORT: write_to_ptr<be_t<s16>>(dst, pos, to_s16(value)); break;
		case CELLVOICE_PCM_SHORT_LITTLE_ENDIAN: write_to_ptr<le_t<s16>>(dst, pos, to_s16(value)); break;
		case CELLVOICE_PCM_INTEGER: write_to_ptr<be_t<s32>>(dst, pos, int_value); break;
		case CELLVOICE_PCM_INTEGER_LITTLE_ENDIAN: write_to_ptr<le_t<s32>>(dst, pos, int_value); break;
		default: break;
		}
	}

	f32 energy_level(const voice_frame& frame)
	{
		f64 sum = 0.0;
		for (const f32 sample : frame)
		{
			sum += static_cast<f64>(sample) * sample;
		}

		const f64 rms = std::sqrt(sum / frame.size());
		return static_cast<f32>(std::clamp(20.0 * std::log10(std::max(rms, 0.00001)) + 100.0, 0.0, 100.0));
	}

	void pop_front(std::deque<u8>& buffer, std::span<u8> dst)
	{
		std::copy_n(buffer.begin(), dst.size(), dst.begin());
		buffer.erase(buffer.begin(), buffer.begin() + dst.size());
	}

	// Drops leading bytes that cannot start a frame and returns the number of complete frames
	u32 count_voice_frames(std::deque<u8>& buffer)
	{
		const usz garbage = std::distance(buffer.cbegin(), std::find_if(buffer.cbegin(), buffer.cend(), [](u8 value) { return voice_frame_size_for_magic(value); }));

		if (garbage)
		{
			cellVoice.warning("Dropping %u bytes of unknown voice data", garbage);
			buffer.erase(buffer.begin(), buffer.begin() + garbage);
		}

		u32 frames = 0;
		for (usz offset = 0; offset < buffer.size(); frames++)
		{
			const u32 size = voice_frame_size_for_magic(buffer[offset]);
			if (!size || offset + size > buffer.size())
			{
				break;
			}
			offset += size;
		}

		return frames;
	}

	void drop_voice_frame(std::deque<u8>& buffer)
	{
		if (buffer.empty())
		{
			return;
		}

		const usz size = std::min<usz>(buffer.size(), std::max<u32>(1, voice_frame_size_for_magic(buffer.front())));
		buffer.erase(buffer.begin(), buffer.begin() + size);
	}

	void encode_voice_frame(const voice_frame& in, u32 bitrate, s32& predictor, s32& index, std::deque<u8>& out)
	{
		const bool low_rate = is_low_rate(bitrate);
		const usz count = low_rate ? voice_frame_samples / 2 : voice_frame_samples;

		std::array<s16, voice_frame_samples> pcm{};
		if (low_rate)
		{
			for (usz i = 0; i < count; i++)
			{
				pcm[i] = to_s16((in[i * 2] + in[i * 2 + 1]) * 0.5f);
			}
		}
		else
		{
			for (usz i = 0; i < count; i++)
			{
				pcm[i] = to_s16(in[i]);
			}
		}

		std::array<u8, voice_frame_header_size + voice_frame_samples / 2> frame{};
		frame[0] = low_rate ? voice_frame_magic_8k : voice_frame_magic_16k;
		frame[1] = static_cast<u8>(index);
		write_to_ptr<le_t<s16>>(frame, 2, static_cast<s16>(predictor));
		voice_chat::ima_encode({pcm.data(), count}, frame.data() + voice_frame_header_size, predictor, index);

		out.insert(out.end(), frame.begin(), frame.begin() + voice_frame_header_size + count / 2);
	}

	void decode_voice_frame(std::deque<u8>& buffer, s16& last_sample, voice_frame& out)
	{
		std::array<u8, voice_frame_header_size + voice_frame_samples / 2> frame{};
		const u32 size = voice_frame_size_for_magic(buffer.front());
		pop_front(buffer, {frame.data(), size});

		const bool low_rate = frame[0] == voice_frame_magic_8k;
		const usz count = low_rate ? voice_frame_samples / 2 : voice_frame_samples;

		std::array<s16, voice_frame_samples> pcm{};
		voice_chat::ima_decode(frame.data() + voice_frame_header_size, {pcm.data(), count}, read_from_ptr<le_t<s16>>(frame, 2), frame[1]);

		if (low_rate)
		{
			for (usz i = 0; i < count; i++)
			{
				out[i * 2] = (static_cast<f32>(last_sample) + pcm[i]) / 65536.0f;
				out[i * 2 + 1] = pcm[i] / 32768.0f;
				last_sample = pcm[i];
			}
		}
		else
		{
			for (usz i = 0; i < count; i++)
			{
				out[i] = pcm[i] / 32768.0f;
			}
			last_sample = pcm[count - 1];
		}
	}

	bool is_microphone_present()
	{
		return g_cfg.net.voice_chat_enabled && voice_chat::microphone::is_configured();
	}
}

bool voice_manager::is_connected(u16 ips, u16 ops) const
{
	const u32 edge = (u32{ips} << 16) | ops;
	return std::ranges::contains(connections, edge);
}

void voice_manager::connect(u16 ips, u16 ops)
{
	if (!is_connected(ips, ops))
	{
		connections.push_back((u32{ips} << 16) | ops);
	}
}

bool voice_manager::disconnect(u16 ips, u16 ops)
{
	const u32 edge = (u32{ips} << 16) | ops;
	return std::erase(connections, edge) != 0;
}

void voice_manager::remove_port(u16 id)
{
	std::erase_if(connections, [id](u32 edge) { return (edge >> 16) == id || (edge & 0xffff) == id; });
	attrs.erase(id);
	runtime.erase(id);
	ports.erase(id);
}

u16 voice_manager::count_edges(u16 id) const
{
	return static_cast<u16>(std::count_if(connections.begin(), connections.end(), [id](u32 edge) { return (edge >> 16) == id || (edge & 0xffff) == id; }));
}

void voice_manager::send_event(u64 event, u64 port_id)
{
	for (auto& key_pair : queue_keys)
	{
		if (auto queue = lv2_event_queue::find(key_pair.first))
		{
			for (const auto& source : key_pair.second)
			{
				queue->send(source, event, port_id, 0);
			}
		}
	}
}

void voice_manager::clear_runtime()
{
	for (auto& [id, rt] : runtime)
	{
		rt = port_runtime_t{.paused = rt.paused};
	}
}

void voice_manager::reset()
{
	id_ctr = 0;
	port_source = 0;
	ports.clear();
	queue_keys.clear();
	connections.clear();
	attrs.clear();
	runtime.clear();
	mute_all = 0;
}

void voice_manager::save(utils::serial& ar)
{
	const s32 version = GET_OR_USE_SERIALIZATION_VERSION(ar.is_writing(), cellVoice);
	ar(id_ctr, port_source, ports, queue_keys, voice_service_started);

	if (ar.is_writing() || version >= 2)
	{
		ar(connections, attrs, mute_all);
	}
}

class voice_service
{
public:
	static constexpr auto thread_name = "cellVoice Service Thread"sv;

	void operator()()
	{
		while (thread_ctrl::state() != thread_state::aborting)
		{
			bool active = false;

			if (auto manager = g_fxo->try_get<voice_manager>())
			{
				std::lock_guard lock(manager->mtx);
				active = update(*manager);
			}

			thread_ctrl::wait_for(active ? 5'000 : 50'000);
		}
	}

	void mix(f32* out, u32 samples, u32 channels, f32 master_volume)
	{
		if (!out || !samples || !channels)
		{
			return;
		}

		std::lock_guard lock(m_output_mutex);

		if (!m_output_primed)
		{
			if (m_output.size() < voice_output_prebuffer)
			{
				return;
			}
			m_output_primed = true;
		}

		const usz count = std::min<usz>(samples, m_output.size());
		for (usz i = 0; i < count; i++)
		{
			const f32 sample = std::clamp(m_output[i] * master_volume, -1.0f, 1.0f);
			out[i * channels] += sample;
			if (channels > 1)
			{
				out[i * channels + 1] += sample;
			}
		}

		m_output.erase(m_output.begin(), m_output.begin() + count);
		m_output_primed = !m_output.empty();
	}

private:
	voice_chat::microphone m_microphone;
	std::vector<s16> m_mic_pending;
	bool m_mic_attached = false;
	steady_clock::time_point m_last_mic_attempt{};
	steady_clock::time_point m_next_tick{};

	shared_mutex m_output_mutex;
	std::deque<f32> m_output;
	bool m_output_primed = false;
	f32 m_last_output_sample = 0.0f;

	void stop_nl()
	{
		if (m_microphone.is_open())
		{
			m_microphone.close();
			cellVoice.notice("cellVoice microphone closed");
		}

		m_mic_pending.clear();
		m_mic_attached = false;
		m_last_mic_attempt = {};
		m_next_tick = {};
		m_last_output_sample = 0.0f;

		std::lock_guard lock(m_output_mutex);
		m_output.clear();
		m_output_primed = false;
	}

	static bool has_mic_port(const voice_manager& manager)
	{
		return std::any_of(manager.ports.begin(), manager.ports.end(), [](const auto& port) { return port.second.info.portType == CELLVOICE_PORTTYPE_IN_MIC; });
	}

	void update_microphone_nl(voice_manager& manager)
	{
		const bool wanted = has_mic_port(manager) && is_microphone_present();

		if (!wanted && m_microphone.is_open())
		{
			m_microphone.close();
			m_mic_pending.clear();
			cellVoice.notice("cellVoice microphone closed");
		}
		else if (wanted && !m_microphone.is_open() && steady_clock::now() - m_last_mic_attempt >= 5s)
		{
			m_last_mic_attempt = steady_clock::now();

			if (m_microphone.open(voice_sample_rate))
			{
				const microphone_device& device = m_microphone.get_device();
				cellVoice.notice("cellVoice microphone opened: '%s' (%d Hz, %d channel(s))", device.get_device_name(), device.get_raw_samplingrate(), device.get_num_channels());
			}
			else
			{
				cellVoice.error("Failed to open the configured microphone for cellVoice");
			}
		}

		if (m_microphone.is_open() != m_mic_attached)
		{
			m_mic_attached = m_microphone.is_open();

			for (const auto& [id, port] : manager.ports)
			{
				if (port.info.portType == CELLVOICE_PORTTYPE_IN_MIC)
				{
					manager.send_event(m_mic_attached ? CELLVOICE_EVENT_PORT_ATTACHED : CELLVOICE_EVENT_PORT_DETACHED, id);
				}
			}
		}
	}

	bool update(voice_manager& manager)
	{
		if (!manager.is_init || !manager.voice_service_started)
		{
			stop_nl();
			return false;
		}

		update_microphone_nl(manager);

		if (m_microphone.is_open())
		{
			m_microphone.read(m_mic_pending);

			if (m_mic_pending.size() > voice_mic_max_pending)
			{
				m_mic_pending.erase(m_mic_pending.begin(), m_mic_pending.end() - voice_mic_max_pending);
			}
		}

		const auto now = steady_clock::now();

		if (Emu.IsPaused())
		{
			m_next_tick = {};
			return true;
		}

		if (m_next_tick == steady_clock::time_point{} || now - m_next_tick > 200ms)
		{
			m_next_tick = now;
		}

		for (u32 i = 0; i < voice_max_catchup_frames && m_next_tick <= now; i++)
		{
			process_frame_nl(manager);
			m_next_tick += std::chrono::milliseconds(voice_frame_ms);
		}

		return true;
	}

	static bool read_mic_frame(const voice_manager::port_attr_t& attrs, voice_manager::port_runtime_t& rt, const std::array<s16, voice_frame_samples>& pcm, voice_frame& out)
	{
		rt.level = voice_chat::signal_level(pcm);

		const u32 vad = (attrs.vad == 0 || attrs.vad > 10) ? 5 : attrs.vad;
		const u32 threshold = std::max<u32>(1, vad * 2 / 5);

		if (rt.level >= threshold)
		{
			rt.dtx_hangover = std::max<u32>(1, attrs.silence_threshold / voice_frame_ms);
		}
		else if (rt.dtx_hangover)
		{
			rt.dtx_hangover--;
		}

		for (u32 i = 0; i < voice_frame_samples; i++)
		{
			out[i] = pcm[i] / 32768.0f;
		}

		rt.energy = energy_level(out);
		return !attrs.dtx || rt.dtx_hangover;
	}

	static bool read_pcm_frame(const CellVoicePortParam& info, voice_manager::port_runtime_t& rt, voice_frame& out)
	{
		const u32 type = info.pcmaudio.format.dataType;
		const u32 sample_size = pcm_sample_size(type);
		const usz frame_bytes = usz{voice_frame_samples} * sample_size;

		if (!rt.running)
		{
			const usz threshold = std::clamp<usz>(usz{info.threshold} * (voice_sample_rate / 1000) * sample_size, frame_bytes, std::max(frame_bytes, port_capacity(info)));
			if (rt.buffer.size() < threshold)
			{
				return false;
			}
			rt.running = true;
		}

		if (rt.buffer.size() < frame_bytes)
		{
			rt.running = false;
			return false;
		}

		std::array<u8, voice_frame_samples * 4> raw{};
		pop_front(rt.buffer, {raw.data(), frame_bytes});

		for (u32 i = 0; i < voice_frame_samples; i++)
		{
			out[i] = read_pcm_sample(raw, i * sample_size, type);
		}

		return true;
	}

	static bool read_voice_frame(const CellVoicePortParam& info, voice_manager::port_runtime_t& rt, voice_frame& out)
	{
		u32 frames = count_voice_frames(rt.buffer);
		const u32 needed = voice_threshold_frames(info);

		if (!rt.running)
		{
			if (frames < needed)
			{
				return false;
			}
			rt.running = true;
		}

		if (!frames)
		{
			rt.running = false;
			return false;
		}

		// Keep the latency bounded when the sender's clock runs faster than ours
		for (; frames > needed * 2 + 5; frames--)
		{
			drop_voice_frame(rt.buffer);
		}

		decode_voice_frame(rt.buffer, rt.last_decoded, out);
		return true;
	}

	void push_output(const voice_frame& frame)
	{
		std::lock_guard lock(m_output_mutex);

		f32 previous = m_last_output_sample;
		for (const f32 current : frame)
		{
			m_output.push_back(previous + (current - previous) * (1.0f / 3.0f));
			m_output.push_back(previous + (current - previous) * (2.0f / 3.0f));
			m_output.push_back(current);
			previous = current;
		}
		m_last_output_sample = previous;

		if (m_output.size() > voice_output_max)
		{
			m_output.erase(m_output.begin(), m_output.end() - voice_output_max);
		}
	}

	void process_frame_nl(voice_manager& manager)
	{
		std::optional<std::array<s16, voice_frame_samples>> mic_frame;

		if (m_mic_pending.size() >= voice_frame_samples)
		{
			mic_frame.emplace();
			std::copy_n(m_mic_pending.begin(), voice_frame_samples, mic_frame->begin());
			m_mic_pending.erase(m_mic_pending.begin(), m_mic_pending.begin() + voice_frame_samples);
		}

		std::unordered_map<u16, voice_frame> inputs;

		for (const auto& [id, port] : manager.ports)
		{
			const u32 type = port.info.portType;
			if (!is_input_port(type))
			{
				continue;
			}

			auto& rt = manager.access_runtime(id);
			rt.active = false;
			rt.energy = 0.0f;

			if (rt.paused)
			{
				continue;
			}

			voice_frame frame{};
			bool has_data = false;

			switch (type)
			{
			case CELLVOICE_PORTTYPE_IN_MIC:
				has_data = mic_frame && read_mic_frame(manager.access_attrs(id), rt, *mic_frame, frame);
				break;
			case CELLVOICE_PORTTYPE_IN_PCMAUDIO:
				has_data = read_pcm_frame(port.info, rt, frame);
				break;
			case CELLVOICE_PORTTYPE_IN_VOICE:
				has_data = read_voice_frame(port.info, rt, frame);
				break;
			default:
				break;
			}

			if (!has_data)
			{
				continue;
			}

			if (type != CELLVOICE_PORTTYPE_IN_MIC)
			{
				rt.energy = energy_level(frame);
			}

			if (port.info.bMute || manager.mute_all)
			{
				continue;
			}

			const f32 volume = port.info.volume;
			for (f32& sample : frame)
			{
				sample *= volume;
			}

			rt.active = true;
			inputs.emplace(id, frame);
		}

		for (const auto& [id, port] : manager.ports)
		{
			const u32 type = port.info.portType;
			if (!is_output_port(type))
			{
				continue;
			}

			auto& rt = manager.access_runtime(id);
			rt.active = false;
			rt.energy = 0.0f;

			if (rt.paused)
			{
				continue;
			}

			voice_frame mixed{};
			bool has_data = false;

			for (const u32 edge : manager.connections)
			{
				if ((edge & 0xffff) != id)
				{
					continue;
				}

				if (const auto found = inputs.find(static_cast<u16>(edge >> 16)); found != inputs.end())
				{
					for (u32 i = 0; i < voice_frame_samples; i++)
					{
						mixed[i] += found->second[i];
					}
					has_data = true;
				}
			}

			if (!has_data || port.info.bMute || manager.mute_all)
			{
				continue;
			}

			const f32 volume = port.info.volume;
			for (f32& sample : mixed)
			{
				sample = std::clamp(sample * volume, -1.0f, 1.0f);
			}

			rt.active = true;
			rt.energy = energy_level(mixed);

			switch (type)
			{
			case CELLVOICE_PORTTYPE_OUT_VOICE:
			{
				encode_voice_frame(mixed, port.info.voice.bitrate, rt.encoder_predictor, rt.encoder_index, rt.buffer);

				const usz capacity = port_capacity(port.info);
				while (rt.buffer.size() > capacity)
				{
					drop_voice_frame(rt.buffer);
				}
				break;
			}
			case CELLVOICE_PORTTYPE_OUT_PCMAUDIO:
			{
				const u32 data_type = port.info.pcmaudio.format.dataType;
				const u32 sample_size = pcm_sample_size(data_type);
				std::array<u8, voice_frame_samples * 4> raw{};

				for (u32 i = 0; i < voice_frame_samples; i++)
				{
					write_pcm_sample(raw, i * sample_size, mixed[i], data_type);
				}

				rt.buffer.insert(rt.buffer.end(), raw.begin(), raw.begin() + voice_frame_samples * sample_size);

				const usz capacity = port_capacity(port.info);
				if (rt.buffer.size() > capacity)
				{
					rt.buffer.erase(rt.buffer.begin(), rt.buffer.end() - capacity);
				}
				break;
			}
			case CELLVOICE_PORTTYPE_OUT_SECONDARY:
			{
				push_output(mixed);
				break;
			}
			default:
				break;
			}
		}
	}
};

using voice_service_thread = named_thread<voice_service>;

void cellVoiceMixOutput(f32* out_buffer, u32 sample_count, u32 channel_count, f32 master_volume)
{
	if (auto service = g_fxo->try_get<voice_service_thread>())
	{
		service->mix(out_buffer, sample_count, channel_count, master_volume);
	}
}

error_code cellVoiceConnectIPortToOPort(u32 ips, u32 ops)
{
	cellVoice.warning("cellVoiceConnectIPortToOPort(ips=%d, ops=%d)", ips, ops);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto iport = manager.access_port(ips);

	if (!iport || iport->info.portType >= CELLVOICE_PORTTYPE_OUT_PCMAUDIO)
		return CELL_VOICE_ERROR_TOPOLOGY;

	auto oport = manager.access_port(ops);

	if (!oport || oport->info.portType <= CELLVOICE_PORTTYPE_IN_VOICE)
		return CELL_VOICE_ERROR_TOPOLOGY;

	if (!manager.is_connected(static_cast<u16>(ips), static_cast<u16>(ops)) && manager.connections.size() >= voice_max_connections)
		return CELL_VOICE_ERROR_RESOURCE_INSUFFICIENT;

	manager.connect(static_cast<u16>(ips), static_cast<u16>(ops));
	return CELL_OK;
}

error_code cellVoiceCreateNotifyEventQueue(ppu_thread& ppu, vm::ptr<u32> id, vm::ptr<u64> key)
{
	cellVoice.warning("cellVoiceCreateNotifyEventQueue(id=*0x%x, key=*0x%x)", id, key);

	auto& manager = g_fxo->get<voice_manager>();

	reader_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	vm::var<sys_event_queue_attribute_t> attr;
	attr->protocol = SYS_SYNC_FIFO;
	attr->type = SYS_PPU_QUEUE;
	attr->name_u64 = 0;

	for (u64 i = 0; i < 10; i++)
	{
		// Create an event queue "bruteforcing" an available key
		const u64 key_value = 0x80004d494f323285ull + i;
		if (CellError res{sys_event_queue_create(ppu, id, attr, key_value, 0x40) + 0u})
		{
			if (res != CELL_EEXIST)
			{
				return res;
			}
		}
		else
		{
			*key = key_value;
			return CELL_OK;
		}
	}

	return CELL_VOICE_ERROR_EVENT_QUEUE;
}

error_code cellVoiceCreatePort(vm::ptr<u32> portId, vm::cptr<CellVoicePortParam> pArg)
{
	cellVoice.warning("cellVoiceCreatePort(portId=*0x%x, pArg=*0x%x)", portId, pArg);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	if (!pArg)
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;

	switch (pArg->portType)
	{
	case CELLVOICE_PORTTYPE_IN_PCMAUDIO:
	case CELLVOICE_PORTTYPE_OUT_PCMAUDIO:
	{
		if (pArg->pcmaudio.format.dataType > CELLVOICE_PCM_INTEGER_LITTLE_ENDIAN)
			return CELL_VOICE_ERROR_ARGUMENT_INVALID;

		break;
	}
	case CELLVOICE_PORTTYPE_IN_VOICE:
	case CELLVOICE_PORTTYPE_OUT_VOICE:
	{
		// Must be an exact value
		switch (pArg->voice.bitrate)
		{
		case CELLVOICE_BITRATE_3850:
		case CELLVOICE_BITRATE_4650:
		case CELLVOICE_BITRATE_5700:
		case CELLVOICE_BITRATE_7300:
		case CELLVOICE_BITRATE_14400:
		case CELLVOICE_BITRATE_16000:
		case CELLVOICE_BITRATE_22533:
			break;
		default:
		{
			return CELL_VOICE_ERROR_ARGUMENT_INVALID;
		}
		}
		break;
	}
	case CELLVOICE_PORTTYPE_IN_MIC:
	case CELLVOICE_PORTTYPE_OUT_SECONDARY:
	{
		break;
	}
	default:
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;
	}

	if (manager.ports.size() >= CELLVOICE_MAX_PORT)
		return CELL_VOICE_ERROR_RESOURCE_INSUFFICIENT;

	// Id: bits [8,15] seem to contain a "random" value
	// bits [0,7] are based on creation counter modulo 0xa0
	// The rest are set to zero and ignored.
	manager.id_ctr++; manager.id_ctr %= 0xa0;

	// It isn't known whether bits[8,15] are guaranteed to be non-zero
	constexpr u32 min_value = 1;

	for (u32 ctr2 = min_value; ctr2 < CELLVOICE_MAX_PORT + min_value; ctr2++)
	{
		const auto [port, success] = manager.ports.try_emplace(static_cast<u16>((ctr2 << 8) | manager.id_ctr));

		if (success)
		{
			port->second.info = *pArg;
			manager.attrs.erase(port->first);
			manager.runtime.erase(port->first);
			*portId = port->first;
			cellVoice.notice("cellVoiceCreatePort(): created port %d (type=%d, bitrate=%d, threshold=%d, volume=%f)", port->first, +pArg->portType, +pArg->voice.bitrate, pArg->threshold, pArg->volume);
			return CELL_OK;
		}
	}

	fmt::throw_exception("Unreachable");
}

error_code cellVoiceDeletePort(u32 portId)
{
	cellVoice.warning("cellVoiceDeletePort(portId=%d)", portId);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	if (!manager.access_port(portId))
		return CELL_VOICE_ERROR_TOPOLOGY;

	manager.remove_port(static_cast<u16>(portId));
	return CELL_OK;
}

error_code cellVoiceDisconnectIPortFromOPort(u32 ips, u32 ops)
{
	cellVoice.warning("cellVoiceDisconnectIPortFromOPort(ips=%d, ops=%d)", ips, ops);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto iport = manager.access_port(ips);

	if (!iport || iport->info.portType >= CELLVOICE_PORTTYPE_OUT_PCMAUDIO)
		return CELL_VOICE_ERROR_TOPOLOGY;

	auto oport = manager.access_port(ops);

	if (!oport || oport->info.portType <= CELLVOICE_PORTTYPE_IN_VOICE)
		return CELL_VOICE_ERROR_TOPOLOGY;

	manager.disconnect(static_cast<u16>(ips), static_cast<u16>(ops));
	return CELL_OK;
}

error_code cellVoiceEnd()
{
	cellVoice.warning("cellVoiceEnd()");

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	if (std::exchange(manager.voice_service_started, false))
	{
		manager.send_event(CELLVOICE_EVENT_SERVICE_DETACHED);
	}

	manager.reset();
	manager.is_init = false;

	return CELL_OK;
}

error_code cellVoiceGetBitRate(u32 portId, vm::ptr<u32> bitrate)
{
	cellVoice.warning("cellVoiceGetBitRate(portId=%d, bitrate=*0x%x)", portId, bitrate);

	auto& manager = g_fxo->get<voice_manager>();

	reader_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	// No nullptr check!

	// Constant value for errors (meaning unknown)
	*bitrate = 0x4f323285;

	auto port = manager.access_port(portId);

	if (!port || (port->info.portType != CELLVOICE_PORTTYPE_IN_VOICE && port->info.portType != CELLVOICE_PORTTYPE_OUT_VOICE))
		return CELL_VOICE_ERROR_TOPOLOGY;

	*bitrate = port->info.voice.bitrate;
	return CELL_OK;
}

error_code cellVoiceGetMuteFlag(u32 portId, vm::ptr<u16> bMuted)
{
	cellVoice.warning("cellVoiceGetMuteFlag(portId=%d, bMuted=*0x%x)", portId, bMuted);

	auto& manager = g_fxo->get<voice_manager>();

	reader_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto port = manager.access_port(portId);

	if (!port)
		return CELL_VOICE_ERROR_TOPOLOGY;

	*bMuted = port->info.bMute;
	return CELL_OK;
}

error_code cellVoiceGetPortAttr(u32 portId, u32 attr, vm::ptr<void> attrValue)
{
	cellVoice.trace("cellVoiceGetPortAttr(portId=%d, attr=%d, attrValue=*0x%x)", portId, attr, attrValue);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto port = manager.access_port(portId);

	if (!port)
		return CELL_VOICE_ERROR_TOPOLOGY;

	if (!attrValue)
		return CELL_VOICE_ERROR_ADDRESS_INVALID;

	const u16 id = static_cast<u16>(portId);
	const u32 type = port->info.portType;
	const bool is_mic = type == CELLVOICE_PORTTYPE_IN_MIC;
	const auto& attrs = manager.access_attrs(id);
	const auto& rt = manager.access_runtime(id);

	be_t<u32>* ival = vm::_ptr<u32>(attrValue.addr());
	be_t<f32>* fval = vm::_ptr<f32>(attrValue.addr());

	switch (attr)
	{
	case CELLVOICE_ATTR_ENERGY_LEVEL:
		*fval = attrs.energy_level ? rt.energy : 0.0f;
		return CELL_OK;
	case CELLVOICE_ATTR_LATENCY:
	{
		f32 latency = 0.0f;
		switch (type)
		{
		case CELLVOICE_PORTTYPE_IN_MIC:
			latency = 12.0f;
			break;
		case CELLVOICE_PORTTYPE_OUT_SECONDARY:
			latency = 40.0f;
			break;
		case CELLVOICE_PORTTYPE_IN_VOICE:
		case CELLVOICE_PORTTYPE_OUT_VOICE:
			latency = static_cast<f32>(rt.buffer.size() / port_frame_size(port->info) * voice_frame_ms);
			break;
		default:
			latency = static_cast<f32>(rt.buffer.size() / port_frame_size(port->info)) / (voice_sample_rate / 1000);
			break;
		}
		*fval = latency;
		return CELL_OK;
	}
	case CELLVOICE_ATTR_AUTO_RESAMPLE:
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;
	case CELLVOICE_ATTR_VAD:
	case CELLVOICE_ATTR_DTX:
	case CELLVOICE_ATTR_SILENCE_THRESHOLD:
	default:
		break;
	}

	if (!is_mic)
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;

	if (!is_microphone_present())
		return not_an_error(CELL_VOICE_ERROR_DEVICE_NOT_PRESENT);

	switch (attr)
	{
	case CELLVOICE_ATTR_VAD: *ival = (attrs.vad == 0 || attrs.vad > 10) ? 5 : attrs.vad; break;
	case CELLVOICE_ATTR_DTX: *ival = attrs.dtx; break;
	case CELLVOICE_ATTR_SILENCE_THRESHOLD: *ival = attrs.silence_threshold; break;
	default: *ival = 0; break;
	}

	return CELL_OK;
}

error_code cellVoiceGetPortInfo(u32 portId, vm::ptr<CellVoiceBasePortInfo> pInfo)
{
	cellVoice.trace("cellVoiceGetPortInfo(portId=%d, pInfo=*0x%x)", portId, pInfo);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto port = manager.access_port(portId);

	if (!port)
		return CELL_VOICE_ERROR_TOPOLOGY;

	if (!manager.voice_service_started)
		return CELL_VOICE_ERROR_SERVICE_DETACHED;

	if (!pInfo)
		return CELL_VOICE_ERROR_ADDRESS_INVALID;

	const u16 id = static_cast<u16>(portId);
	const u32 type = port->info.portType;
	const auto& rt = manager.access_runtime(id);
	const u32 frame_size = port_frame_size(port->info);

	CellVoicePortState state = CELLVOICE_PORTSTATE_RUNNING;

	if (rt.paused)
	{
		state = CELLVOICE_PORTSTATE_READY;
	}
	else if (type == CELLVOICE_PORTTYPE_IN_MIC)
	{
		state = is_microphone_present() ? CELLVOICE_PORTSTATE_RUNNING : CELLVOICE_PORTSTATE_READY;
	}
	else if (type == CELLVOICE_PORTTYPE_IN_PCMAUDIO || type == CELLVOICE_PORTTYPE_IN_VOICE)
	{
		state = rt.running ? CELLVOICE_PORTSTATE_RUNNING : rt.buffer.empty() ? CELLVOICE_PORTSTATE_READY : CELLVOICE_PORTSTATE_BUFFERING;
	}

	u32 num_bytes = 0;

	switch (type)
	{
	case CELLVOICE_PORTTYPE_IN_PCMAUDIO:
	case CELLVOICE_PORTTYPE_IN_VOICE:
	{
		const usz capacity = port_capacity(port->info);
		const usz free = capacity - std::min(capacity, rt.buffer.size());
		num_bytes = ::narrow<u32>(free - free % frame_size);
		break;
	}
	case CELLVOICE_PORTTYPE_OUT_PCMAUDIO:
	case CELLVOICE_PORTTYPE_OUT_VOICE:
		num_bytes = ::narrow<u32>(rt.buffer.size());
		break;
	default:
		break;
	}

	pInfo->portType = port->info.portType;
	pInfo->state = state;
	pInfo->numEdge = manager.count_edges(id);
	pInfo->numByte = num_bytes;
	pInfo->frameSize = frame_size;

	if (const vm::ptr<u32> edges = pInfo->pEdge)
	{
		u32 index = 0;
		for (const u32 edge : manager.connections)
		{
			if ((edge >> 16) == id)
			{
				edges[index++] = edge & 0xffff;
			}
			else if ((edge & 0xffff) == id)
			{
				edges[index++] = edge >> 16;
			}
		}
	}

	return CELL_OK;
}

error_code cellVoiceGetSignalState(u32 portId, u32 attr, vm::ptr<void> attrValue)
{
	cellVoice.trace("cellVoiceGetSignalState(portId=%d, attr=%d, attrValue=*0x%x)", portId, attr, attrValue);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto port = manager.access_port(portId);

	if (!port)
		return CELL_VOICE_ERROR_TOPOLOGY;

	if (port->info.portType != CELLVOICE_PORTTYPE_IN_MIC)
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;

	if (!is_microphone_present())
		return not_an_error(CELL_VOICE_ERROR_DEVICE_NOT_PRESENT);

	if (!attrValue)
		return CELL_VOICE_ERROR_ADDRESS_INVALID;

	const auto& rt = manager.access_runtime(static_cast<u16>(portId));

	be_t<u32>* ival = vm::_ptr<u32>(attrValue.addr());
	be_t<f32>* fval = vm::_ptr<f32>(attrValue.addr());

	switch (attr)
	{
	case CELLMIC_SIGSTATE_LOCTALK:
		*ival = rt.level;
		break;
	case CELLMIC_SIGSTATE_FARTALK:
		*ival = 0;
		break;
	case CELLMIC_SIGSTATE_NSR:
		*fval = 0.0f;
		break;
	case CELLMIC_SIGSTATE_AGC:
		*fval = 1.0f;
		break;
	case CELLMIC_SIGSTATE_MICENG:
		*fval = rt.energy;
		break;
	case CELLMIC_SIGSTATE_SPKENG:
		*fval = 0.0f;
		break;
	default:
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;
	}

	return CELL_OK;
}

error_code cellVoiceGetVolume(u32 portId, vm::ptr<f32> volume)
{
	cellVoice.warning("cellVoiceGetVolume(portId=%d, volume=*0x%x)", portId, volume);

	auto& manager = g_fxo->get<voice_manager>();

	reader_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto port = manager.access_port(portId);

	// No nullptr check!

	// Constant value for errors (meaning unknown)
	*volume = std::bit_cast<f32, s32>(0x4f323285);

	if (!port)
		return CELL_VOICE_ERROR_TOPOLOGY;

	*volume = port->info.volume;
	return CELL_OK;
}

error_code cellVoiceInit(vm::ptr<CellVoiceInitParam> pArg)
{
	cellVoice.warning("cellVoiceInit(pArg=*0x%x)", pArg);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_INITIALIZED;

	if (!pArg)
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;

	manager.is_init = true;

	return CELL_OK;
}

error_code cellVoiceInitEx(vm::ptr<CellVoiceInitParam> pArg)
{
	cellVoice.warning("cellVoiceInitEx(pArg=*0x%x)", pArg);

	auto& manager = g_fxo->get<voice_manager>();

	std::lock_guard lock(manager.mtx);

	if (manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_INITIALIZED;

	if (!pArg)
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;

	manager.is_init = true;

	return CELL_OK;
}

static error_code voice_set_paused(u32 portId, bool paused)
{
	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto port = manager.access_port(portId);

	if (!port)
		return CELL_VOICE_ERROR_TOPOLOGY;

	manager.access_runtime(static_cast<u16>(portId)).paused = paused;
	return CELL_OK;
}

static error_code voice_set_paused_all(bool paused)
{
	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	for (const auto& [id, port] : manager.ports)
	{
		manager.access_runtime(id).paused = paused;
	}

	return CELL_OK;
}

error_code cellVoicePausePort(u32 portId)
{
	cellVoice.warning("cellVoicePausePort(portId=%d)", portId);
	return voice_set_paused(portId, true);
}

error_code cellVoicePausePortAll()
{
	cellVoice.warning("cellVoicePausePortAll()");
	return voice_set_paused_all(true);
}

error_code cellVoiceRemoveNotifyEventQueue(u64 key)
{
	cellVoice.warning("cellVoiceRemoveNotifyEventQueue(key=0x%llx)", key);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	if (manager.queue_keys.erase(key) == 0)
		return CELL_VOICE_ERROR_EVENT_QUEUE;

	return CELL_OK;
}

error_code cellVoiceResetPort(u32 portId)
{
	cellVoice.warning("cellVoiceResetPort(portId=%d)", portId);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto port = manager.access_port(portId);

	if (!port)
		return CELL_VOICE_ERROR_TOPOLOGY;

	auto& rt = manager.access_runtime(static_cast<u16>(portId));
	rt = voice_manager::port_runtime_t{.paused = rt.paused};
	return CELL_OK;
}

error_code cellVoiceResumePort(u32 portId)
{
	cellVoice.warning("cellVoiceResumePort(portId=%d)", portId);
	return voice_set_paused(portId, false);
}

error_code cellVoiceResumePortAll()
{
	cellVoice.warning("cellVoiceResumePortAll()");
	return voice_set_paused_all(false);
}

error_code cellVoiceSetBitRate(u32 portId, CellVoiceBitRate bitrate)
{
	cellVoice.warning("cellVoiceSetBitRate(portId=%d, bitrate=%d)", portId, +bitrate);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto port = manager.access_port(portId);

	if (!port || (port->info.portType != CELLVOICE_PORTTYPE_IN_VOICE && port->info.portType != CELLVOICE_PORTTYPE_OUT_VOICE))
		return CELL_VOICE_ERROR_TOPOLOGY;

	// TODO: Check ordering of checks.
	switch (bitrate)
	{
	case CELLVOICE_BITRATE_3850:
	case CELLVOICE_BITRATE_4650:
	case CELLVOICE_BITRATE_5700:
	case CELLVOICE_BITRATE_7300:
	case CELLVOICE_BITRATE_14400:
	case CELLVOICE_BITRATE_16000:
	case CELLVOICE_BITRATE_22533:
		break;
	default:
	{
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;
	}
	}

	if (port->info.voice.bitrate != bitrate)
	{
		auto& rt = manager.access_runtime(static_cast<u16>(portId));
		rt = voice_manager::port_runtime_t{.paused = rt.paused};
	}

	port->info.voice.bitrate = bitrate;
	return CELL_OK;
}

error_code cellVoiceSetMuteFlag(u32 portId, u16 bMuted)
{
	cellVoice.warning("cellVoiceSetMuteFlag(portId=%d, bMuted=%d)", portId, bMuted);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto port = manager.access_port(portId);

	if (!port)
		return CELL_VOICE_ERROR_TOPOLOGY;

	port->info.bMute = bMuted;
	return CELL_OK;
}

error_code cellVoiceSetMuteFlagAll(u16 bMuted)
{
	cellVoice.warning("cellVoiceSetMuteFlagAll(bMuted=%d)", bMuted);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	// Doesn't change port->bMute value
	manager.mute_all = bMuted;
	return CELL_OK;
}

error_code cellVoiceSetNotifyEventQueue(u64 key, u64 source)
{
	cellVoice.warning("cellVoiceSetNotifyEventQueue(key=0x%llx, source=0x%llx)", key, source);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	// Note: it is allowed to enqueue the key twice (another source is enqueued with FIFO ordering)
	// It is not allowed to enqueue an invalid key

	if (!lv2_event_queue::find(key))
		return CELL_VOICE_ERROR_EVENT_QUEUE;

	if (!source)
	{
		// same thing as sys_event_port_send with port.name == 0
		// Try to give different port id everytime
		source = ((process_getpid() + 1ull) << 32) | (lv2_event_port::id_base + manager.port_source * lv2_event_port::id_step);
		manager.port_source = (manager.port_source + 1) % lv2_event_port::id_count;
	}

	manager.queue_keys[key].push_back(source);
	return CELL_OK;
}

error_code cellVoiceSetPortAttr(u32 portId, u32 attr, vm::ptr<void> attrValue)
{
	cellVoice.warning("cellVoiceSetPortAttr(portId=%d, attr=%d, attrValue=*0x%x)", portId, attr, attrValue);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto port = manager.access_port(portId);

	if (!port)
		return CELL_VOICE_ERROR_TOPOLOGY;

	if (!attrValue)
		return CELL_VOICE_ERROR_ADDRESS_INVALID;

	const u32 value = *vm::_ptr<u32>(attrValue.addr());
	const u32 type = port->info.portType;
	auto& attrs = manager.access_attrs(static_cast<u16>(portId));

	switch (attr)
	{
	case CELLVOICE_ATTR_ENERGY_LEVEL:
		attrs.energy_level = value != 0;
		return CELL_OK;
	case CELLVOICE_ATTR_LATENCY:
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;
	case CELLVOICE_ATTR_AUTO_RESAMPLE:
		if (type != CELLVOICE_PORTTYPE_IN_VOICE)
			return CELL_VOICE_ERROR_ARGUMENT_INVALID;
		attrs.auto_resample = value != 0;
		return CELL_OK;
	default:
		break;
	}

	if (type != CELLVOICE_PORTTYPE_IN_MIC)
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;

	if (!is_microphone_present())
		return not_an_error(CELL_VOICE_ERROR_DEVICE_NOT_PRESENT);

	switch (attr)
	{
	case CELLVOICE_ATTR_VAD: attrs.vad = value; break;
	case CELLVOICE_ATTR_DTX: attrs.dtx = value != 0; break;
	case CELLVOICE_ATTR_SILENCE_THRESHOLD: attrs.silence_threshold = value; break;
	default: break;
	}

	return CELL_OK;
}

error_code cellVoiceSetVolume(u32 portId, f32 volume)
{
	cellVoice.warning("cellVoiceSetVolume(portId=%d, volume=%f)", portId, volume);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	auto port = manager.access_port(portId);

	if (!port)
		return CELL_VOICE_ERROR_TOPOLOGY;

	port->info.volume = volume;
	return CELL_OK;
}

error_code VoiceStart(voice_manager& manager)
{
	if (std::exchange(manager.voice_service_started, true))
		return CELL_OK;

	manager.clear_runtime();
	manager.send_event(CELLVOICE_EVENT_SERVICE_ATTACHED);

	if (!is_microphone_present() && std::any_of(manager.ports.begin(), manager.ports.end(), [](const auto& port) { return port.second.info.portType == CELLVOICE_PORTTYPE_IN_MIC; }))
	{
		cellVoice.warning("cellVoice service started without a microphone (voice chat enabled=%d, microphone configured=%d)", g_cfg.net.voice_chat_enabled.get(), voice_chat::microphone::is_configured());
	}

	return CELL_OK;
}

error_code cellVoiceStart()
{
	cellVoice.warning("cellVoiceStart()");

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	return VoiceStart(manager);
}

error_code cellVoiceStartEx(vm::ptr<CellVoiceStartParam> pArg)
{
	cellVoice.warning("cellVoiceStartEx(pArg=*0x%x)", pArg);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	if (!pArg)
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;

	// TODO: Check provided memory container

	return VoiceStart(manager);
}

error_code cellVoiceStop()
{
	cellVoice.warning("cellVoiceStop()");

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	if (!std::exchange(manager.voice_service_started, false))
		return CELL_OK;

	manager.clear_runtime();
	manager.send_event(CELLVOICE_EVENT_SERVICE_DETACHED);

	return CELL_OK;
}

error_code cellVoiceUpdatePort(u32 portId, vm::cptr<CellVoicePortParam> pArg)
{
	cellVoice.warning("cellVoiceUpdatePort(portId=%d, pArg=*0x%x)", portId, pArg);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	if (!pArg)
		return CELL_VOICE_ERROR_ARGUMENT_INVALID;

	auto port = manager.access_port(portId);

	if (!port)
		return CELL_VOICE_ERROR_TOPOLOGY;

	// Not all info is updated
	port->info.bMute = pArg->bMute;
	port->info.volume = pArg->volume;
	port->info.threshold = pArg->threshold;

	if (port->info.portType == CELLVOICE_PORTTYPE_IN_VOICE || port->info.portType == CELLVOICE_PORTTYPE_OUT_VOICE)
	{
		if (port->info.voice.bitrate != pArg->voice.bitrate)
		{
			auto& rt = manager.access_runtime(static_cast<u16>(portId));
			rt = voice_manager::port_runtime_t{.paused = rt.paused};
		}

		port->info.voice.bitrate = pArg->voice.bitrate;
	}

	return CELL_OK;
}

static error_code voice_write_to_iport(u32 ips, vm::cptr<void> data, vm::ptr<u32> size)
{
	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	if (!size)
		return CELL_VOICE_ERROR_ADDRESS_INVALID;

	if (!manager.voice_service_started)
	{
		*size = 0;
		return CELL_VOICE_ERROR_SERVICE_DETACHED;
	}

	auto iport = manager.access_port(ips);

	if (!iport || (iport->info.portType != CELLVOICE_PORTTYPE_IN_PCMAUDIO && iport->info.portType != CELLVOICE_PORTTYPE_IN_VOICE))
		return CELL_VOICE_ERROR_TOPOLOGY;

	if (*size && !data)
		return CELL_VOICE_ERROR_ADDRESS_INVALID;

	auto& rt = manager.access_runtime(static_cast<u16>(ips));
	const usz capacity = port_capacity(iport->info);
	const u32 count = ::narrow<u32>(std::min<usz>(*size, capacity - std::min(capacity, rt.buffer.size())));

	const u8* src = static_cast<const u8*>(data.get_ptr());
	rt.buffer.insert(rt.buffer.end(), src, src + count);

	*size = count;
	return CELL_OK;
}

error_code cellVoiceWriteToIPort(u32 ips, vm::cptr<void> data, vm::ptr<u32> size)
{
	cellVoice.trace("cellVoiceWriteToIPort(ips=%d, data=*0x%x, size=*0x%x)", ips, data, size);

	return voice_write_to_iport(ips, data, size);
}

error_code cellVoiceWriteToIPortEx(u32 ips, vm::cptr<void> data, vm::ptr<u32> size, u32 numFrameLost)
{
	cellVoice.trace("cellVoiceWriteToIPortEx(ips=%d, data=*0x%x, size=*0x%x, numFrameLost=%d)", ips, data, size, numFrameLost);

	return voice_write_to_iport(ips, data, size);
}

error_code cellVoiceWriteToIPortEx2(u32 ips, vm::cptr<void> data, vm::ptr<u32> size, s16 frameGaps)
{
	cellVoice.trace("cellVoiceWriteToIPortEx2(ips=%d, data=*0x%x, size=*0x%x, frameGaps=%d)", ips, data, size, frameGaps);

	return voice_write_to_iport(ips, data, size);
}

error_code cellVoiceReadFromOPort(u32 ops, vm::ptr<void> data, vm::ptr<u32> size)
{
	cellVoice.trace("cellVoiceReadFromOPort(ops=%d, data=*0x%x, size=*0x%x)", ops, data, size);

	auto& manager = g_fxo->get<voice_manager>();

	std::scoped_lock lock(manager.mtx);

	if (!manager.is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	if (!size)
		return CELL_VOICE_ERROR_ADDRESS_INVALID;

	if (!manager.voice_service_started)
	{
		*size = 0;
		return CELL_VOICE_ERROR_SERVICE_DETACHED;
	}

	auto oport = manager.access_port(ops);

	if (!oport || !is_output_port(oport->info.portType))
		return CELL_VOICE_ERROR_TOPOLOGY;

	auto& rt = manager.access_runtime(static_cast<u16>(ops));
	const u32 frame_size = port_frame_size(oport->info);

	usz count = std::min<usz>(*size, rt.buffer.size());
	count -= count % frame_size;

	if (count && !data)
		return CELL_VOICE_ERROR_ADDRESS_INVALID;

	if (count)
	{
		pop_front(rt.buffer, {static_cast<u8*>(data.get_ptr()), count});
	}

	*size = ::narrow<u32>(count);
	return CELL_OK;
}

error_code cellVoiceDebugTopology()
{
	UNIMPLEMENTED_FUNC(cellVoice);

	if (!g_fxo->get<voice_manager>().is_init)
		return CELL_VOICE_ERROR_LIBVOICE_NOT_INIT;

	return CELL_VOICE_ERROR_NOT_IMPLEMENTED;
}

DECLARE(ppu_module_manager::cellVoice)("cellVoice", []()
{
	REG_FUNC(cellVoice, cellVoiceConnectIPortToOPort);
	REG_FUNC(cellVoice, cellVoiceCreateNotifyEventQueue);
	REG_FUNC(cellVoice, cellVoiceCreatePort);
	REG_FUNC(cellVoice, cellVoiceDeletePort);
	REG_FUNC(cellVoice, cellVoiceDisconnectIPortFromOPort);
	REG_FUNC(cellVoice, cellVoiceEnd);
	REG_FUNC(cellVoice, cellVoiceGetBitRate);
	REG_FUNC(cellVoice, cellVoiceGetMuteFlag);
	REG_FUNC(cellVoice, cellVoiceGetPortAttr);
	REG_FUNC(cellVoice, cellVoiceGetPortInfo);
	REG_FUNC(cellVoice, cellVoiceGetSignalState);
	REG_FUNC(cellVoice, cellVoiceGetVolume);
	REG_FUNC(cellVoice, cellVoiceInit);
	REG_FUNC(cellVoice, cellVoiceInitEx);
	REG_FUNC(cellVoice, cellVoicePausePort);
	REG_FUNC(cellVoice, cellVoicePausePortAll);
	REG_FUNC(cellVoice, cellVoiceRemoveNotifyEventQueue);
	REG_FUNC(cellVoice, cellVoiceResetPort);
	REG_FUNC(cellVoice, cellVoiceResumePort);
	REG_FUNC(cellVoice, cellVoiceResumePortAll);
	REG_FUNC(cellVoice, cellVoiceSetBitRate);
	REG_FUNC(cellVoice, cellVoiceSetMuteFlag);
	REG_FUNC(cellVoice, cellVoiceSetMuteFlagAll);
	REG_FUNC(cellVoice, cellVoiceSetNotifyEventQueue);
	REG_FUNC(cellVoice, cellVoiceSetPortAttr);
	REG_FUNC(cellVoice, cellVoiceSetVolume);
	REG_FUNC(cellVoice, cellVoiceStart);
	REG_FUNC(cellVoice, cellVoiceStartEx);
	REG_FUNC(cellVoice, cellVoiceStop);
	REG_FUNC(cellVoice, cellVoiceUpdatePort);
	REG_FUNC(cellVoice, cellVoiceWriteToIPort);
	REG_FUNC(cellVoice, cellVoiceWriteToIPortEx);
	REG_FUNC(cellVoice, cellVoiceWriteToIPortEx2);
	REG_FUNC(cellVoice, cellVoiceReadFromOPort);
	REG_FUNC(cellVoice, cellVoiceDebugTopology);
});
