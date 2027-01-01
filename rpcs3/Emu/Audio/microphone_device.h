#pragma once

#include "Emu/system_config_types.h"
#include "Emu/Cell/ErrorCodes.h"

#include "alc.h"

#include <array>
#include <string>
#include <vector>

enum CellMicSignalType : u8
{
	CELLMIC_SIGTYPE_NULL = 0,
	CELLMIC_SIGTYPE_DSP  = 1,
	CELLMIC_SIGTYPE_AUX  = 2,
	CELLMIC_SIGTYPE_RAW  = 4,
};

template <usz Size>
class simple_ringbuf
{
public:
	simple_ringbuf()
	{
		m_container.resize(Size);
	}

	bool has_data() const
	{
		return m_used != 0;
	}

	u32 read_bytes(u8* buf, const u32 size)
	{
		const u32 to_read = size > m_used ? m_used : size;
		if (!to_read)
			return 0;

		ensure(buf);

		u8* data = m_container.data();
		const u32 new_tail = m_tail + to_read;

		if (new_tail >= Size)
		{
			const u32 first_chunk_size = Size - m_tail;
			std::memcpy(buf, data + m_tail, first_chunk_size);
			std::memcpy(buf + first_chunk_size, data, to_read - first_chunk_size);
			m_tail = (new_tail - Size);
		}
		else
		{
			std::memcpy(buf, data + m_tail, to_read);
			m_tail = new_tail;
		}

		m_used -= to_read;

		return to_read;
	}

	void write_bytes(const u8* buf, const u32 size)
	{
		if (size == 0)
		{
			return;
		}

		ensure(size <= Size);

		const u32 over_size = m_used + size;

		if (over_size > Size)
		{
			m_tail += (over_size - Size);
			if (m_tail >= Size)
				m_tail -= Size;

			m_used = Size;
		}
		else
		{
			m_used = over_size;
		}

		u8* data = m_container.data();
		const u32 new_head = m_head + size;

		if (new_head >= Size)
		{
			const u32 first_chunk_size = Size - m_head;
			std::memcpy(data + m_head, buf, first_chunk_size);
			std::memcpy(data, buf + first_chunk_size, size - first_chunk_size);
			m_head = (new_head - Size);
		}
		else
		{
			std::memcpy(data + m_head, buf, size);
			m_head = new_head;
		}
	}

protected:
	std::vector<u8> m_container;
	u32 m_head = 0, m_tail = 0, m_used = 0;
};

class microphone_device
{
public:
	microphone_device(microphone_handler type = microphone_handler::null);

	void add_device(const std::string& name);

	void set_registered(bool registered) { mic_registered = registered; };

	error_code open_microphone(const u8 type, const u32 dsp_r, const u32 raw_r, const u8 channels = 2);
	error_code close_microphone();

	error_code start_microphone();
	error_code stop_microphone();

	std::string get_device_name() const { return devices.empty() ? "" : devices.front().name; }

	void update_audio();
	bool has_data() const;

	f32 calculate_energy_level();

	bool is_registered() const { return mic_registered; }
	bool is_opened() const { return mic_opened; }
	bool is_started() const { return mic_started; }
	u8 get_signal_types() const { return signal_types; }
	constexpr u8 get_bit_resolution() const { return bit_resolution; }
	u32 get_raw_samplingrate() const { return raw_samplingrate; }
	u8 get_num_channels() const { return num_channels; }
	u8 get_datatype() const
	{
		switch(device_type)
		{
		case microphone_handler::real_singstar:
		case microphone_handler::singstar:
			return 0; // LE
		default:
			return 1; // BE
		}
	}
	s32 get_mic_type() const;

	u32 read_raw(u8* buf, u32 size) { return rbuf_raw.read_bytes(buf, size); }
	u32 read_dsp(u8* buf, u32 size) { return rbuf_dsp.read_bytes(buf, size); }

	// Microphone attributes
	u32 attr_gain       = 3;                      // 0 to 5.   Default is 3.
	u32 attr_volume     = 145;                    // 0 to 241. Default is 145.
	u32 attr_agc        = 0;                      // 0 to 241. Default is 0.
	std::array<u32, 2> attr_chanvol = {100, 100}; // 0 to 100. Default is ?.
	u32 attr_led        = 0;
	u32 attr_dsptype    = 0;

private:
	template <u32 bytesize>
	static inline void variable_byteswap(const void* src, void* dst);
	inline u32 convert_16_bit_pcm_to_float(const std::vector<u8>& buffer, u32 num_bytes);

#ifndef WITHOUT_OPENAL
	void enumerate_devices();
	ALCdevice* open_device(const std::string& name, u32 samplingrate, ALCenum num_al_channels, u32 buf_size);
#endif

	u32 capture_audio();

	void get_data(const u32 num_samples);
	void get_raw(const u32 num_samples);
	void get_dsp(const u32 num_samples);

	microphone_handler device_type = microphone_handler::null;

	bool mic_registered = false;
	bool mic_opened  = false;
	bool mic_started = false;

	struct mic_device
	{
		std::string name;
		ALCdevice* device = nullptr;
		std::vector<u8> buf;
	};

	std::vector<std::string> enumerated_devices;
	std::vector<mic_device> devices;
	std::vector<u8> temp_buf;
	std::vector<u8> float_buf;

	// Sampling information provided at opening of mic
	u32 raw_samplingrate = 48000;
	u32 dsp_samplingrate = 48000;
	u32 aux_samplingrate = 48000;
	u8 num_channels      = 2;

	u8 signal_types = CELLMIC_SIGTYPE_NULL;

	u32 sample_size = 0; // Determined at opening for internal use

	static constexpr u8 bit_resolution = 16;
	static constexpr usz inbuf_size = 400000; // Default value unknown
	static constexpr usz float_buf_size = inbuf_size * (sizeof(f32) / sizeof(s16));

	simple_ringbuf<inbuf_size> rbuf_raw;
	simple_ringbuf<float_buf_size> rbuf_dsp;
	simple_ringbuf<inbuf_size> rbuf_aux;
};
