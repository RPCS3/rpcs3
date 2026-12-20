#include "stdafx.h"
#include "nfc_reader.h"

LOG_CHANNEL(nfc_log, "NFC");

namespace
{
	struct reg_default_entry
	{
		u16 addr;
		u8 val;
	};

	// RC-S620/S accessible SFRs in 0xFF80..0xFFFF (superset of PN533 UM0801-03 Table 16's 26 SFRs)
	constexpr auto pn533_sfr_table = std::to_array<reg_default_entry>({
		{0xFF82, 0x0D}, {0xFF83, 0x2A}, {0xFF87, 0x00}, {0xFF88, 0x00}, {0xFF89, 0x10}, {0xFF8A, 0x00},
		{0xFF8B, 0xBA}, {0xFF8C, 0x00}, {0xFF8D, 0xF9}, {0xFF98, 0x00}, {0xFF99, 0x7F}, {0xFF9A, 0x03},
		{0xFF9B, 0x00}, {0xFF9C, 0x01}, {0xFF9D, 0x00}, {0xFF9E, 0xA9}, {0xFF9F, 0x00}, {0xFFA1, 0x04},
		{0xFFA2, 0x04}, {0xFFA3, 0xB5}, {0xFFA8, 0x80}, {0xFFAB, 0x01}, {0xFFAC, 0x07}, {0xFFAD, 0x06},
		{0xFFAE, 0x65}, {0xFFB0, 0x3E}, {0xFFB8, 0x08}, {0xFFC8, 0x00}, {0xFFC9, 0x00}, {0xFFCA, 0x00},
		{0xFFCB, 0x00}, {0xFFCC, 0x00}, {0xFFCD, 0x00}, {0xFFD0, 0x00}, {0xFFD1, 0x10}, {0xFFD2, 0x80},
		{0xFFD3, 0x00}, {0xFFD4, 0x14}, {0xFFD5, 0x03}, {0xFFD6, 0x00}, {0xFFD7, 0x07}, {0xFFD8, 0x03},
		{0xFFD9, 0xC3}, {0xFFDA, 0xF8}, {0xFFDB, 0x00}, {0xFFDF, 0x21}, {0xFFE0, 0x00}, {0xFFE8, 0x20},
		{0xFFE9, 0x00}, {0xFFEA, 0x00}, {0xFFEB, 0x00}, {0xFFEC, 0x08}, {0xFFED, 0x00}, {0xFFEE, 0x00},
		{0xFFEF, 0xA0}, {0xFFF0, 0x00}, {0xFFF4, 0x06}, {0xFFF5, 0x01}, {0xFFF7, 0x07}, {0xFFF8, 0x00},
		{0xFFFA, 0x00}, {0xFFFC, 0xC3}, {0xFFFD, 0x3F},
	});

	static_assert(std::ranges::is_sorted(pn533_sfr_table, {}, &reg_default_entry::addr));

	// RC-S620/S Mode 0 reset non-zero CIU/CL registers (0x6000..0x60FF and omitted addresses default to 0x00)
	constexpr auto ciu_defaults = std::to_array<reg_default_entry>({
		{0x6103, 0x04}, {0x6105, 0x0D}, {0x6106, 0x49}, {0x610D, 0x01}, {0x6200, 0x01}, {0x6201, 0x2E},
		{0x6202, 0x40}, {0x6203, 0xC0}, {0x6301, 0x3B}, {0x6304, 0x80}, {0x6306, 0x10}, {0x6307, 0x84},
		{0x6308, 0x84}, {0x6309, 0x4D}, {0x630C, 0x62}, {0x6311, 0xFF}, {0x6312, 0xFF}, {0x6313, 0xF8},
		{0x6314, 0x26}, {0x6315, 0x87}, {0x6316, 0x48}, {0x6317, 0x88}, {0x6318, 0x20}, {0x6319, 0x20},
		{0x6326, 0x40}, {0x6327, 0x80}, {0x6329, 0x0C}, {0x632A, 0x10}, {0x632B, 0x88}, {0x632C, 0xFF},
		{0x632E, 0x03}, {0x6331, 0x10}, {0x6332, 0x80}, {0x6334, 0x14}, {0x6335, 0x03}, {0x6337, 0x21},
		{0x633B, 0x08}, {0x633E, 0xA0},
	});

	// External I2C EEPROM (0xA000..0xA0FF) ReadRegister initial image
	constexpr std::array<u8, 256> eeprom_defaults = {
		0x55, 0xAA, 0x80, 0x00, 0x55, 0x55, 0x55, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x82,
		0xDC, 0xF4, 0x3F, 0x11, 0x4D, 0x85, 0x61, 0xF1, 0x26, 0x6A, 0x87, 0xEC, 0xFF, 0x3F, 0x0E, 0x4D,
		0x85, 0x61, 0xF1, 0xFF, 0x0E, 0x85, 0x55, 0x15, 0x8A, 0x55, 0x0A, 0xB2, 0x55, 0x05, 0xDA, 0xFC,
		0xF4, 0x3F, 0x11, 0x85, 0x61, 0xF1, 0x26, 0x6A, 0x87, 0xFC, 0x85, 0xFC, 0x85, 0x00, 0x00, 0x4E,
		0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
		0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
		0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
		0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
		0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
		0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
		0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
		0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0xD5,
		0xEC, 0x3F, 0x41, 0x55, 0xF4, 0x3F, 0x11, 0xF1, 0x26, 0x6A, 0x87, 0xFF, 0x3F, 0x0E, 0xF1, 0xFF,
		0x0E, 0x85, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
		0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0xEB, 0xFA, 0x6A, 0xFF, 0x61,
		0x46, 0x6B, 0xA3, 0x00, 0x48, 0x30, 0x34, 0x10, 0x06, 0xBF, 0x02, 0xFE, 0x20, 0x01, 0xD1, 0x61,
	};

	// PN533 UM0801-03 §8.4.1 Table 24 RF analog defaults applied by InPSL (0x4E)
	constexpr std::array<u8, 9> rf_analog_14443_4_defaults = {0x85, 0x15, 0x8A, 0x85, 0x0A, 0xB2, 0x85, 0x04, 0xDA};

	constexpr std::optional<usz> find_sfr_index(u16 addr) noexcept
	{
		const auto it = std::ranges::lower_bound(pn533_sfr_table, addr, {}, &reg_default_entry::addr);
		if (it != pn533_sfr_table.end() && it->addr == addr)
		{
			return static_cast<usz>(it - pn533_sfr_table.begin());
		}
		return std::nullopt;
	}
}

void nfc_reader::init_register_defaults()
{
	m_ciu_regs.fill(0x00);
	for (const auto& [addr, val] : ciu_defaults)
	{
		m_ciu_regs[addr - ciu_reg_base] = val;
	}
	m_ciu_txcontrol.release(0x80);

	// External I2C EEPROM (0xA000..0xA0FF, PN533 UM0801-03 §6.1 / §8.2.4)
	static_assert(eeprom_defaults.size() == eeprom_size);
	m_eeprom = eeprom_defaults;

	static_assert(pn533_sfr_table.size() == sfr_table_size);
	for (usz i = 0; i < sfr_table_size; ++i)
	{
		m_sfr_values[i] = pn533_sfr_table[i].val;
	}
	m_gpio_p3 = 0x20;
	m_gpio_p7 = 0x07;

	m_rf_analog_14443_4 = rf_analog_14443_4_defaults;
}

nfc_reader::nfc_reader()
{
	m_tx_buffer.reserve(300);
	m_sw_response.reserve(300);
	m_exec_response.reserve(300);
	init_register_defaults();
}

nfc_reader::~nfc_reader()
{
	stop_worker();
	if (m_pcsc)
	{
		m_pcsc->close();
	}
}

void nfc_reader::reset_device_session_locked(std::string_view active_name)
{
	m_worker_device_name = active_name;
	m_last_device_open_attempt = {};
	reset_card_session();
}

void nfc_reader::switch_to_fake_mode()
{
	std::lock_guard lifecycle_lock(m_worker_lifecycle_mutex);
	std::shared_ptr<pcsc_driver> old_pcsc;
	std::shared_ptr<pcsc_driver> opening_pcsc;
	{
		std::lock_guard buffer_lock(m_buffer_mutex);
		const u64 cutoff_seq = ++m_task_seq;
		m_min_worker_task_id.release(cutoff_seq);
		reset_sequence_tracking_locked();
		reset_tx_buffer_locked();
	}
	{
		std::lock_guard dev_lock(m_device_mutex);
		m_device_switch_pending.release(false);
		m_device_name = pcsc_driver::fake_reader_name;
		m_pcsc_active.release(false);
		m_pcsc_mode.release(false);
		old_pcsc = std::move(m_pcsc);
		opening_pcsc = m_opening_pcsc;
	}
	if (opening_pcsc)
	{
		opening_pcsc->cancel_io();
	}
	if (old_pcsc)
	{
		old_pcsc->cancel_io();
	}
	bool defer_close = false;
	{
		std::lock_guard task_lock(m_task_mutex);
		const bool worker_alive = m_worker_running.load();
		defer_close = old_pcsc && worker_alive;
		if (worker_alive)
		{
			// Let the worker close any pending driver asynchronously and exit so idle Fake sessions keep no live thread
			m_worker_stop.release(true);
		}
		clear_task_queue_locked();
		if (defer_close)
		{
			m_closing_pcsc_queue.push_back(std::move(old_pcsc));
		}
		m_task_cv.notify_all();
	}
	if (!defer_close && old_pcsc)
	{
		old_pcsc->close();
	}

	std::lock_guard exec_lock(m_exec_mutex);
	reset_device_session_locked(pcsc_driver::fake_reader_name);
}

void nfc_reader::request_pcsc_device(std::string_view target_name, bool start_worker)
{
	bool need_wake = false;
	{
		std::lock_guard dev_lock(m_device_mutex);
		if (m_device_name != target_name)
		{
			m_device_name = target_name;
			m_device_switch_pending.release(true);
			need_wake = true;
		}
		m_pcsc_mode.release(true);
	}
	if (!start_worker)
	{
		return;
	}
	if (need_wake || !m_pcsc_active.load() || !m_worker_running.load())
	{
		std::lock_guard lifecycle_lock(m_worker_lifecycle_mutex);
		ensure_worker_started_locked();
		std::lock_guard task_lock(m_task_mutex);
		m_task_cv.notify_one();
	}
}

void nfc_reader::apply_requested_device()
{
	std::string target_name;
	std::shared_ptr<pcsc_driver> old_pcsc;
	auto new_pcsc = std::shared_ptr<pcsc_driver>{};
	{
		std::lock_guard exec_lock(m_exec_mutex);
		{
			std::lock_guard dev_lock(m_device_mutex);
			m_device_switch_pending.release(false);
			if (m_device_name == m_worker_device_name)
			{
				return;
			}
			target_name = m_device_name;
			m_pcsc_active.release(false);
			old_pcsc = std::move(m_pcsc);
		}

		reset_device_session_locked(target_name);
		m_last_device_open_attempt = steady_clock::now();

		if (target_name != pcsc_driver::fake_reader_name)
		{
			new_pcsc = std::make_shared<pcsc_driver>();
			std::lock_guard dev_lock(m_device_mutex);
			if (m_device_name != target_name)
			{
				new_pcsc.reset();
			}
			else
			{
				m_opening_pcsc = new_pcsc;
			}
		}
	}

	bool initial_rf_retries = false;
	if (new_pcsc)
	{
		std::lock_guard sw_lock(m_sw_state_mutex);
		initial_rf_retries = (m_max_rty_com != 0);
	}

	// Perform blocking close()/open() without holding m_exec_mutex so pure software commands do not stall
	if (old_pcsc)
	{
		{
			std::lock_guard task_lock(m_task_mutex);
			m_active_closing_pcsc = old_pcsc;
		}
		old_pcsc->close();
		old_pcsc.reset();
		{
			std::lock_guard task_lock(m_task_mutex);
			m_active_closing_pcsc.reset();
		}
	}

	bool opened = false;
	if (new_pcsc)
	{
		new_pcsc->set_rf_retries(initial_rf_retries);
		opened = new_pcsc->open(target_name);
	}

	std::shared_ptr<pcsc_driver> sync_retries_pcsc;
	bool sync_retries_val = false;
	std::shared_ptr<pcsc_driver> stale_pcsc;
	{
		std::lock_guard exec_lock(m_exec_mutex);
		if (new_pcsc)
		{
			if (!opened && m_worker_device_name == target_name)
			{
				// Allow automatic retry once an external claim releases or reader recovers without needing a switch to Fake
				m_worker_device_name = pcsc_driver::fake_reader_name;
			}

			bool latest_rf_retries = initial_rf_retries;
			if (opened)
			{
				std::lock_guard sw_lock(m_sw_state_mutex);
				latest_rf_retries = (m_max_rty_com != 0);
			}

			std::lock_guard dev_lock(m_device_mutex);
			m_opening_pcsc.reset();
			if (opened && m_device_name == target_name && m_pcsc_mode.load())
			{
				if (latest_rf_retries != initial_rf_retries)
				{
					sync_retries_pcsc = new_pcsc;
					sync_retries_val = latest_rf_retries;
				}
				m_pcsc = std::move(new_pcsc);
				m_pcsc_active.release(true);
			}
			else if (opened)
			{
				stale_pcsc = std::move(new_pcsc);
			}
		}
	}

	if (sync_retries_pcsc)
	{
		sync_retries_pcsc->set_rf_retries(sync_retries_val);
	}

	if (stale_pcsc)
	{
		stale_pcsc->cancel_io();
		std::lock_guard task_lock(m_task_mutex);
		m_closing_pcsc_queue.push_back(std::move(stale_pcsc));
	}
}

std::shared_ptr<pcsc_driver> nfc_reader::get_pcsc() const
{
	std::lock_guard lock(m_device_mutex);
	return m_pcsc;
}

namespace
{
	// Parses PN533 InListPassiveTarget InitiatorData UID (stripping Cascade Tag 0x88 per UM0801-03 §8.4.5)
	// and checks whether the target UID matches it as a prefix.
	bool matches_type_a_uid_filter(std::span<const u8> init_data, std::span<const u8> uid)
	{
		if (init_data.empty())
		{
			return true;
		}

		// Strip ISO/IEC 14443-3 Cascade Tag (0x88) prefixes from UM0801-03 §8.4.5 InitiatorData
		std::array<u8, 10> req_uid{};
		usz req_len = 0;
		if (uid.size() >= 7)
		{
			// RC-S620/S: 7-byte (and 10-byte) Type A UID filtering strictly requires Cascade Tag 0x88
			if (init_data[0] != 0x88)
			{
				return false;
			}
			if (init_data.size() == 1)
			{
				return true;
			}
			if (init_data.size() >= 6 && init_data.size() <= 12 && init_data[4] == 0x88 && uid.size() >= 10)
			{
				std::memcpy(req_uid.data(), init_data.data() + 1, 3);
				req_len = 3 + (init_data.size() - 5);
				std::memcpy(req_uid.data() + 3, init_data.data() + 5, init_data.size() - 5);
			}
			else if (init_data.size() <= 8)
			{
				req_len = init_data.size() - 1;
				std::memcpy(req_uid.data(), init_data.data() + 1, req_len);
			}
			else
			{
				return false;
			}
		}
		else if (init_data.size() <= req_uid.size())
		{
			req_len = init_data.size();
			std::memcpy(req_uid.data(), init_data.data(), req_len);
		}
		else
		{
			return false;
		}

		if (uid.size() < req_len)
		{
			return false;
		}
		return std::memcmp(uid.data(), req_uid.data(), req_len) == 0;
	}

	constexpr bool has_write_reg_addr_in_range(std::span<const u8> payload, u16 min_addr, u16 max_addr) noexcept
	{
		for (usz i = 1; i + 2 < payload.size(); i += 3)
		{
			const u16 addr = read_from_ptr<be_t<u16>>(payload, i);
			if (addr >= min_addr && addr <= max_addr)
			{
				return true;
			}
		}
		return false;
	}

	constexpr bool is_rf_off_rfconfig(std::span<const u8> payload) noexcept
	{
		return payload.size() == 3 && payload[0] == 0x32 && payload[1] == 0x01 && (payload[2] & 0x01) == 0;
	}

	constexpr bool is_valid_power_down_payload(std::span<const u8> payload) noexcept
	{
		// RC-S620/S: WakeUpEnable accepts mask 0x1B (bits 4, 3, 1, 0)
		return payload.size() == 2 && payload[0] == 0x16 && (payload[1] & ~0x1B) == 0;
	}

	constexpr std::array<u8, 6> default_iso14443_4_ats = {0x06, 0x75, 0x77, 0x81, 0x02, 0x80};
	constexpr std::array<u8, 8> default_felica_pmm = {0x03, 0x00, 0x4B, 0x02, 0x4F, 0x49, 0x8A, 0x8A};
	constexpr std::chrono::milliseconds device_open_retry_interval = 50ms;

	constexpr std::span<const u8> get_felica_pmm(std::span<const u8> pmm)
	{
		return (pmm.size() >= 8) ? pmm.first(8) : std::span<const u8>(default_felica_pmm);
	}

	constexpr bool is_mifare_auth_op(u8 cmd)
	{
		return cmd == static_cast<u8>(mifare_cmd::auth_key_a) || cmd == static_cast<u8>(mifare_cmd::auth_key_b);
	}

	constexpr bool is_non_native_mifare_auth(std::span<const u8> data_out)
	{
		return !data_out.empty() && is_mifare_auth_op(data_out[0]) &&
		       !(data_out[0] == static_cast<u8>(mifare_cmd::auth_key_a) && data_out.size() == 1);
	}

	constexpr bool is_mifare_value_op(u8 cmd)
	{
		return cmd == static_cast<u8>(mifare_cmd::decrement) ||
		       cmd == static_cast<u8>(mifare_cmd::increment) ||
		       cmd == static_cast<u8>(mifare_cmd::restore) ||
		       cmd == static_cast<u8>(mifare_cmd::transfer);
	}

	constexpr bool is_valid_felica_tsn(u8 tsn)
	{
		return tsn == 0x00 || tsn == 0x01 || tsn == 0x03 || tsn == 0x07 || tsn == 0x0F;
	}

	enum class mifare_frame_check : u8
	{
		ok,
		invalid_length,
		unsupported_cmd,
	};

	constexpr mifare_frame_check validate_mifare_in_data_exchange(std::span<const u8> data_out)
	{
		if (data_out.empty())
		{
			return mifare_frame_check::invalid_length;
		}

		const usz sz = data_out.size();
		switch (data_out[0])
		{
		case static_cast<u8>(mifare_cmd::auth_key_a):
		case static_cast<u8>(mifare_cmd::auth_key_b):
			// PN533 UM0801-03 §8.4.8: Cmd + Addr + 6B Key + 4B UID = 12 bytes
			return (sz == 12) ? mifare_frame_check::ok : mifare_frame_check::invalid_length;
		case static_cast<u8>(mifare_cmd::read_16_bytes):
		case static_cast<u8>(mifare_cmd::transfer):
			return (sz == 2) ? mifare_frame_check::ok : mifare_frame_check::invalid_length;
		case static_cast<u8>(mifare_cmd::write_16_bytes):
			return (sz == 18) ? mifare_frame_check::ok : mifare_frame_check::invalid_length;
		case static_cast<u8>(mifare_cmd::write_4_bytes):
		case static_cast<u8>(mifare_cmd::increment):
		case static_cast<u8>(mifare_cmd::decrement):
			return (sz == 6) ? mifare_frame_check::ok : mifare_frame_check::invalid_length;
		case static_cast<u8>(mifare_cmd::restore):
			return (sz == 2 || sz == 6) ? mifare_frame_check::ok : mifare_frame_check::invalid_length;
		default:
			return mifare_frame_check::unsupported_cmd;
		}
	}

	// Appends ISO/IEC 14443-3B TargetData ([Tg] [ATQB(12B)] [ATTRIB_RES len] [ATTRIB_RES]) per PN533 UM0801-03 §8.4.5.
	bool append_type_b_target(std::vector<u8>& resp, u8 tg, std::span<const u8> uid, std::span<const u8> historical_bytes = {})
	{
		if (uid.size() < 4)
		{
			return false;
		}

		resp.reserve(resp.size() + 15);
		resp.push_back(tg);
		resp.push_back(0x50); // ATQB header
		resp.insert(resp.end(), uid.begin(), uid.begin() + 4);
		if (historical_bytes.size() >= 7)
		{
			// PC/SC Part 3 Type B ATR historical bytes: 4B Application Data + 3B Protocol Info (+ optional 1B MBLI/CID)
			resp.insert(resp.end(), historical_bytes.begin(), historical_bytes.begin() + 7);
		}
		else
		{
			resp.insert(resp.end(), {0x00, 0x00, 0x00, 0x00, 0x00, 0x81, 0x71});
		}
		resp.push_back(0x01); // ATTRIB_RES length
		resp.push_back(historical_bytes.size() >= 8 ? historical_bytes[7] : 0x01);
		return true;
	}

	// MIFARE Ultralight EV1 opcodes (MF0ULX1 §10)
	enum class ultralight_cmd : u8
	{
		read_cnt            = 0x39,
		fast_read           = 0x3A,
		read_sig            = 0x3C,
		check_tearing_event = 0x3E,
		inc_cnt             = 0xA5,
	};

	constexpr bool is_ul_ev1_nak_cmd(std::span<const u8> data_out) noexcept
	{
		if (data_out.empty())
		{
			return false;
		}
		const u8 cmd = data_out[0];
		const usz sz = data_out.size();
		return (cmd == static_cast<u8>(ultralight_cmd::fast_read) && sz == 3) ||
		       (cmd == static_cast<u8>(ultralight_cmd::read_cnt) && sz == 2) ||
		       (cmd == static_cast<u8>(ultralight_cmd::read_sig) && sz == 2) ||
		       (cmd == static_cast<u8>(ultralight_cmd::check_tearing_event) && sz == 2) ||
		       (cmd == static_cast<u8>(ultralight_cmd::inc_cnt) && sz == 6);
	}

	// RC-S620/S: ReadRegister (0x06) and WriteRegister (0x08) only permit 0x6000..0x63FF, 0xA000..0xA0FF,
	// and the 63 SFRs in pn533_sfr_table. XRAM (0x0000..0x03C7) and other addresses return Syntax Error (7F).
	constexpr bool is_valid_register_address(u16 address) noexcept
	{
		if (address >= 0x6000 && address <= 0x63FF)
		{
			return true;
		}
		if (address >= 0xA000 && address <= 0xA0FF)
		{
			return true;
		}
		if ((address & 0xFF00) == 0xFF00)
		{
			return find_sfr_index(address).has_value();
		}
		return false;
	}

	constexpr bool is_mifare_classic_raw_2b_crc_cmd(std::span<const u8> data_out) noexcept
	{
		if (data_out.size() != 2)
		{
			return false;
		}
		const u8 cmd = data_out[0];
		return cmd == static_cast<u8>(mifare_cmd::write_16_bytes) ||
		       cmd == static_cast<u8>(mifare_cmd::write_4_bytes) ||
		       cmd == static_cast<u8>(mifare_cmd::restore) ||
		       cmd == static_cast<u8>(mifare_cmd::transfer) ||
		       cmd == 0x1A || cmd == 0x99;
	}

	constexpr bool has_valid_reg_addrs(std::span<const u8> args, usz stride)
	{
		for (usz i = 0; i + 1 < args.size(); i += stride)
		{
			const u16 addr = read_from_ptr<be_t<u16>>(args, i);
			if (!is_valid_register_address(addr))
			{
				return false;
			}
		}
		return true;
	}
}

u8 nfc_reader::read_register_value(u16 address) const
{
	if (address >= ciu_reg_base && address < ciu_reg_base + ciu_reg_size)
	{
		return m_ciu_regs[address - ciu_reg_base];
	}

	if (address >= 0xA000 && address <= 0xA0FF)
	{
		return m_eeprom[address - 0xA000];
	}

	if (const auto idx = find_sfr_index(address))
	{
		return m_sfr_values[*idx];
	}

	return 0x00;
}

void nfc_reader::write_register_value(u16 address, u8 value)
{
	if (address >= ciu_reg_base && address < ciu_reg_base + ciu_reg_size)
	{
		m_ciu_regs[address - ciu_reg_base] = value;
		if (address == 0x6304)
		{
			m_ciu_txcontrol.release(value);
		}
		return;
	}

	if (address >= 0xA000 && address <= 0xA0FF)
	{
		m_eeprom[address - 0xA000] = value;
		return;
	}

	if (const auto idx = find_sfr_index(address))
	{
		if (address == 0xFFB0)
		{
			m_gpio_p3 = value & 0x3F; // PN533 §8.2.6: P35..P30
			m_sfr_values[*idx] = m_gpio_p3;
			return;
		}
		if (address == 0xFFF7)
		{
			m_gpio_p7 = value & 0x06; // PN533 §8.2.6: P72..P71
			m_sfr_values[*idx] = m_gpio_p7;
			return;
		}
		m_sfr_values[*idx] = value;
	}
}

usz nfc_reader::get_buffer_size() const
{
	std::lock_guard lock(m_buffer_mutex);
	return m_tx_buffer.size() - m_tx_read_pos;
}

void nfc_reader::write_buffer(std::vector<u8>& out, usz max_size)
{
	std::lock_guard lock(m_buffer_mutex);
	const usz count = std::min(max_size, m_tx_buffer.size() - m_tx_read_pos);
	if (count == 0)
	{
		return;
	}

	out.insert(out.end(), m_tx_buffer.begin() + m_tx_read_pos, m_tx_buffer.begin() + m_tx_read_pos + count);
	m_tx_read_pos += count;
}

bool nfc_reader::is_wakeup_sequence(std::span<const u8> in) noexcept
{
	// RC-S620/S §1.1.1 (8N1, LSB first) & §8.2.3 (UART wakeup >= 5 rising edges).
	// Caller already ensured extract_verified_frame(in).empty(); on an idle-high UART line each byte forms
	// 10 bits [start=0, b0..b7, stop=1], whose stop(1)->start(0) boundary is always falling, so rising edges add across bytes.
	u32 rising_edges = 0;
	for (const u8 byte : in)
	{
		const u32 wire_bits = 0x200u | (static_cast<u32>(byte) << 1);
		rising_edges += static_cast<u32>(std::popcount((~wire_bits) & (wire_bits >> 1)));
		if (rising_edges >= 5)
		{
			return true;
		}
	}

	return false;
}

std::span<const u8> nfc_reader::extract_verified_frame(std::span<const u8> in)
{
	// PN533 UM0801-03 §7.1.1.6: Skip 0..n undetermined preamble bytes until synchronization pattern 0x00 0xFF
	const auto start_it = std::search(in.begin(), in.end(), start_code.begin(), start_code.end());
	const std::span<const u8> candidate{start_it, in.end()};

	if (candidate.size() < ack_frame.size())
	{
		return {};
	}

	if (std::equal(ack_frame.begin(), ack_frame.end(), candidate.begin()) ||
		std::equal(nack_frame.begin(), nack_frame.end(), candidate.begin())) // Ignore any trailing postamble bytes
	{
		return candidate.first(ack_frame.size());
	}

	if (candidate.size() < sizeof(frame_header))
	{
		return {};
	}

	usz tfi_offset = 0; // TFI is the last byte of either header
	usz len = 0;
	u8 len_checksum = 0;

	if (is_extended_frame(candidate)) // Extended Information Frame
	{
		if (candidate.size() < sizeof(extended_frame_header))
		{
			return {};
		}

		const auto header = read_from_ptr<extended_frame_header>(candidate);
		tfi_offset = offsetof(extended_frame_header, tfi);
		len = header.len;
		len_checksum = static_cast<u8>((len >> 8) + (len & 0xFF) + header.lcs);
	}
	else // Normal Information Frame
	{
		const auto header = read_from_ptr<frame_header>(candidate);
		tfi_offset = offsetof(frame_header, tfi);
		len = header.len;
		len_checksum = static_cast<u8>(header.len + header.lcs);
	}

	// len covers TFI + data; accept any data-link-valid normal/extended frame (len >= 1, LCS & DCS == 0)
	// so invalid TFI (e.g. 0xD5) or empty command data still triggers ACK + Error frame per PN533 UM0801-03 §7.1.1.2 / RC-S620/S §3.2.3
	const usz frame_len = tfi_offset + len + sizeof(frame_footer::dcs);
	if (len < 1 || len_checksum != 0x00 || candidate.size() < frame_len)
	{
		return {};
	}

	// TFI + data + DCS
	u8 data_checksum = 0;
	for (usz i = tfi_offset; i < frame_len; ++i)
	{
		data_checksum += candidate[i];
	}

	if (data_checksum != 0x00)
	{
		return {};
	}

	// Return exact frame slice excluding any trailing 0..n undetermined postamble bytes
	return candidate.first(frame_len);
}

nfc_reader::frame_header_info nfc_reader::parse_frame_header_info(std::span<const u8> frame) noexcept
{
	if (is_extended_frame(frame))
	{
		const auto hdr = read_from_ptr<extended_frame_header>(frame);
		return {static_cast<usz>(hdr.len), sizeof(extended_frame_header), hdr.tfi};
	}
	const auto hdr = read_from_ptr<frame_header>(frame);
	return {static_cast<usz>(hdr.len), sizeof(frame_header), hdr.tfi};
}

bool nfc_reader::is_valid_host_command_frame(std::span<const u8> frame) noexcept
{
	const auto info = parse_frame_header_info(frame);
	return info.hdr_len >= 2 && info.tfi == frame_identifier::to_device;
}

void nfc_reader::build_prefixed_response(std::vector<u8>& out, std::span<const u8> prefix, std::span<const u8> in) const
{
	const bool strip_ambles = remove_pre_and_postamble();
	const usz prefix_size = prefix.size();
	const usz in_size = in.size();
	const usz payload_size = prefix_size + in_size;
	const bool in_place = !in.empty() && in.data() == out.data() && in_size == out.size();

	if (!in_place)
	{
		out.clear();
	}

	if (payload_size == 0)
	{
		out.reserve(error_frame.size() + 2);
		if (!strip_ambles)
		{
			out.push_back(preamble);
		}

		out.insert(out.end(), error_frame.begin(), error_frame.end());

		if (!strip_ambles)
		{
			out.push_back(postamble);
		}

		return;
	}

	const usz total_len = payload_size + 1; // Including TFI
	const bool is_ext = (total_len > 0xFF);
	const usz hdr_len = is_ext ? sizeof(extended_frame_header) : sizeof(frame_header);
	const usz hdr_offset = strip_ambles ? 0 : 1;
	const usz frame_hdr_len = hdr_offset + hdr_len;
	const usz body_offset = frame_hdr_len + prefix_size;

	out.reserve(body_offset + in_size + sizeof(frame_footer) + 1);
	if (in_place)
	{
		out.resize(body_offset + in_size);
		std::memmove(out.data() + body_offset, out.data(), in_size);
	}
	else
	{
		out.resize(body_offset);
		if (!in.empty())
		{
			out.insert(out.end(), in.begin(), in.end());
		}
	}

	if (!strip_ambles)
	{
		out[0] = preamble;
	}

	if (is_ext) // Extended Information Frame
	{
		extended_frame_header header{};
		header.len = ::narrow<u16>(total_len);
		header.lcs = static_cast<u8>(0x00 - ((total_len >> 8) + (total_len & 0xFF)));
		write_to_ptr(out, hdr_offset, header);
	}
	else // Normal Information Frame
	{
		frame_header header{};
		header.len = ::narrow<u8>(total_len);
		header.lcs = static_cast<u8>(0x00 - total_len);
		write_to_ptr(out, hdr_offset, header);
	}

	if (!prefix.empty())
	{
		std::memcpy(out.data() + frame_hdr_len, prefix.data(), prefix_size);
	}

	u8 dcs = static_cast<u8>(0x00 - static_cast<u8>(frame_identifier::to_host));
	for (usz i = frame_hdr_len; i < out.size(); ++i)
	{
		dcs -= out[i];
	}
	out.push_back(dcs);

	if (!strip_ambles)
	{
		out.push_back(postamble);
	}
}

bool nfc_reader::is_ultralight_card(std::span<const u8> card)
{
	// MIFARE Ultralight / EV1 / C standard sizes: 64B (MF0ICU1), 80B (MF0UL11), 164B (MF0UL21), 192B (MF0ICU2)
	if (card.size() != 64 && card.size() != 80 && card.size() != 164 && card.size() != 192)
	{
		return false;
	}

	// Verify ISO/IEC 14443-3 Cascade Tag check bytes (MF0ULX1 §8.5.1 Fig. 7): BCC0 = 0x88^SN0^SN1^SN2, BCC1 = SN3^SN4^SN5^SN6
	const u8 bcc0 = 0x88 ^ card[0] ^ card[1] ^ card[2];
	const u8 bcc1 = card[4] ^ card[5] ^ card[6] ^ card[7];
	return card[3] == bcc0 && card[8] == bcc1;
}

bool nfc_reader::is_7byte_classic_uid(std::span<const u8> card)
{
	if (card.size() < 7 || is_ultralight_card(card))
	{
		return false;
	}

	const auto is_classic_4b_sak = [](u8 sak)
	{
		return sak == 0x08 || sak == 0x18 || sak == 0x88 || sak == 0x09 ||
			sak == 0x20 || sak == 0x28 || sak == 0x38;
	};
	const u8 bcc4 = card[0] ^ card[1] ^ card[2] ^ card[3];

	if (card.size() == 7)
	{
		// Distinguish a raw 7-byte UID from a truncated 7-byte [UID0..3][BCC][SAK][ATQA0] 4-byte NUID file
		const bool truncated_4b_header = (card[4] == bcc4) && is_classic_4b_sak(card[5]) && (card[6] == 0x04 || card[6] == 0x02);
		return !truncated_4b_header;
	}

	// MIFARE Classic 4-byte NUID (MF1S503yX): Block 0 has [UID0..3] [BCC] [SAK] [ATQA0..1]
	// MIFARE Classic 7-byte UID (MF1S500yX): Block 0 has [UID0..6] [MfgData...] (no BCC/SAK/ATQA)
	if (card[4] == bcc4)
	{
		const bool looks_like_4b_meta = is_classic_4b_sak(card[5]) ||
			(card[5] == 0x00 && card[7] == 0x00 && (card[6] == 0x04 || card[6] == 0x02 || card[6] == 0x00));
		if (looks_like_4b_meta)
		{
			return false;
		}
	}

	const bool looks_like_4b_sak_atqa = is_classic_4b_sak(card[5]) && card[5] != 0x20 &&
		(card[7] == 0x00) && (card[6] == 0x04 || card[6] == 0x02);
	return !looks_like_4b_sak_atqa;
}

void nfc_reader::ensure_card_initialized(std::vector<u8>& card)
{
	const usz orig_size = card.size();
	if (orig_size >= mifare_1k_size || is_ultralight_card(card))
	{
		return;
	}

	static constexpr std::array<u8, mifare_block_size> factory_trailer = {
		0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, // Key A
		0xFF, 0x07, 0x80, 0x69,             // Access bits (FF 07 80) + GPB (69)
		0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF  // Key B
	};

	const bool is_7b = (orig_size > 0) && is_7byte_classic_uid(card);

	// Extend up to 1K size without overwriting any pre-existing bytes in [0, orig_size)
	card.resize(mifare_1k_size, 0x00);

	if (!is_7b)
	{
		// 4-byte NUID MIFARE Classic 1K Block 0 defaults (missing fields filled non-destructively)
		if (orig_size <= 4)
		{
			card[4] = card[0] ^ card[1] ^ card[2] ^ card[3]; // BCC
		}
		if (orig_size <= 5)
		{
			card[5] = 0x08; // SAK (MIFARE Classic 1K)
		}
		if (orig_size <= 6)
		{
			card[6] = 0x04; // ATQA LSB
		}
		if (orig_size <= 7)
		{
			card[7] = 0x00; // ATQA MSB
		}
	}

	// Manufacturer data byte 11 default (0x20 per MF1S50YYX_V1 Table 19)
	if (orig_size <= 11)
	{
		card[11] = 0x20;
	}

	// Populate default Block 3 Sector Trailers for every sector without overwriting bytes < orig_size
	for (usz block = 3; block < mifare_1k_blocks; block += 4)
	{
		const usz trailer_off = block * mifare_block_size;
		if (orig_size >= trailer_off + mifare_block_size)
		{
			continue;
		}
		const usz start_in_trailer = (orig_size > trailer_off) ? (orig_size - trailer_off) : 0;
		std::memcpy(card.data() + trailer_off + start_in_trailer, factory_trailer.data() + start_in_trailer, mifare_block_size - start_in_trailer);
	}
}

nfc_reader::card_type nfc_reader::get_card_type(std::span<const u8> card)
{
	if (is_ultralight_card(card))
	{
		return card_type::mifare_ultralight;
	}

	if (card.size() >= mifare_uid_size)
	{
		return card_type::mifare_classic;
	}

	return card_type::unknown;
}

std::optional<std::array<u8, mifare_uid_size>> nfc_reader::get_card_uid(std::span<const u8> card)
{
	if (card.size() < mifare_uid_size)
	{
		return std::nullopt;
	}

	std::array<u8, mifare_uid_size> uid{};
	if (is_7byte_classic_uid(card))
	{
		// MF1S50YYX §10.1.3 Table 16: Sequence 1 (UIDF0) Crypto1 auth uses CL2 bytes UID3..UID6
		std::memcpy(uid.data(), card.data() + 3, mifare_uid_size);
	}
	else
	{
		std::memcpy(uid.data(), card.data(), mifare_uid_size);
	}
	return uid;
}

std::span<const u8> nfc_reader::get_card_uid_bytes(std::span<const u8> card, std::array<u8, 7>& out_uid)
{
	const auto card_t = get_card_type(card);
	if (card_t == card_type::mifare_ultralight)
	{
		// MIFARE Ultralight / EV1: 7-byte UID ([0..2] = SN0..SN2, [4..7] = SN3..SN6)
		out_uid = {card[0], card[1], card[2], card[4], card[5], card[6], card[7]};
		return out_uid;
	}
	else if (is_7byte_classic_uid(card))
	{
		std::memcpy(out_uid.data(), card.data(), 7);
		return out_uid;
	}

	// MIFARE Classic 1K / 4K 4-byte NUID from Block 0 (bytes 0..3)
	if (card.size() < mifare_uid_size)
	{
		return {};
	}

	std::memcpy(out_uid.data(), card.data(), mifare_uid_size);
	return std::span<const u8>(out_uid.data(), mifare_uid_size);
}

std::span<const u8> nfc_reader::get_block_span(std::span<const u8> card, u8 block)
{
	const usz offset = static_cast<usz>(block) * mifare_block_size;
	if (offset + mifare_block_size <= card.size())
	{
		return card.subspan(offset, mifare_block_size);
	}
	return {};
}

nfc_reader::access_bits nfc_reader::get_access_bits_bytes(std::span<const u8> access_bytes, u8 cond_index)
{
	if (access_bytes.size() < 3 || cond_index >= 4)
	{
		return {};
	}

	const u8 b6 = access_bytes[0];
	const u8 b7 = access_bytes[1];
	const u8 b8 = access_bytes[2];

	// Non-inverted bits
	const u8 c1 = (b7 >> (4 + cond_index)) & 1;
	const u8 c2 = (b8 >> cond_index) & 1;
	const u8 c3 = (b8 >> (4 + cond_index)) & 1;

	// Inverted bits
	const u8 inv_c1 = (b6 >> cond_index) & 1;
	const u8 inv_c2 = (b6 >> (4 + cond_index)) & 1;
	const u8 inv_c3 = (b7 >> cond_index) & 1;

	// Redundancy check: each non-inverted bit must be the inverse of the inverted bit
	const bool valid = (c1 != inv_c1) && (c2 != inv_c2) && (c3 != inv_c3);

	return {c1, c2, c3, valid};
}

nfc_reader::access_bits nfc_reader::get_access_bits(std::span<const u8> trailer, u8 cond_index)
{
	if (trailer.size() < mifare_block_size)
	{
		return {};
	}

	return get_access_bits_bytes(trailer.subspan(6, 3), cond_index);
}

bool nfc_reader::are_sector_access_bits_valid(std::span<const u8> trailer)
{
	if (trailer.size() < mifare_block_size)
	{
		return false;
	}

	const auto access_bytes = trailer.subspan(6, 3);
	for (u8 cond_idx = 0; cond_idx < 4; ++cond_idx)
	{
		if (!get_access_bits_bytes(access_bytes, cond_idx).valid)
		{
			return false;
		}
	}
	return true;
}

bool nfc_reader::get_value_from_block(std::span<const u8> block, s32& out_value, u8& out_addr)
{
	if (block.size() < mifare_block_size)
	{
		return false;
	}

	for (usz i = 0; i < 4; ++i)
	{
		if (block[i] != static_cast<u8>(~block[4 + i]) || block[i] != block[8 + i])
		{
			return false;
		}
	}

	if (block[12] != static_cast<u8>(~block[13]) || block[12] != block[14] || block[13] != block[15])
	{
		return false;
	}

	out_value = read_from_ptr<le_t<s32>>(block, 0);
	out_addr = block[12];
	return true;
}

bool nfc_reader::is_mifare_data_access_allowed(u8 cmd, u8 c, auth_key key)
{
	switch (cmd)
	{
	case static_cast<u8>(mifare_cmd::read_16_bytes):
		// MF1S50YYX Table 7: Read allowed by Key A when C in {0, 1, 2, 4, 6}; by Key B when C != 7
		return (key == auth_key::key_a && (c == 0 || c == 1 || c == 2 || c == 4 || c == 6)) ||
		       (key == auth_key::key_b && c != 7);
	case static_cast<u8>(mifare_cmd::write_16_bytes):
		// MF1S50YYX Table 7: Write allowed by Key A when C == 0; by Key B when C in {0, 3, 4, 6}
		return (key == auth_key::key_a && c == 0) ||
		       (key == auth_key::key_b && (c == 0 || c == 3 || c == 4 || c == 6));
	case static_cast<u8>(mifare_cmd::increment):
		return (key == auth_key::key_a && c == 0) ||
		       (key == auth_key::key_b && (c == 0 || c == 6));
	case static_cast<u8>(mifare_cmd::decrement):
	case static_cast<u8>(mifare_cmd::restore):
	case static_cast<u8>(mifare_cmd::transfer):
		// MF1S50YYX Table 7: Decrement (0xC0), Restore (0xC2), Transfer (0xB0) allowed by Key A|B when C in {0, 1, 6}
		return (key != auth_key::none) && (c == 0 || c == 1 || c == 6);
	default:
		return false;
	}
}

nfc_reader::mifare_stage_result nfc_reader::stage_mifare_transfer_buffer(u8 cmd, u8 block, std::span<const u8> block_data, std::span<const u8> data_out)
{
	s32 current_val = 0;
	u8 current_addr = 0;
	if (!get_value_from_block(block_data, current_val, current_addr))
	{
		return mifare_stage_result::rejected;
	}

	s32 operand = 0;
	if (cmd == static_cast<u8>(mifare_cmd::restore))
	{
		std::memcpy(m_transfer_buffer.data(), block_data.data(), mifare_block_size);
	}
	else
	{
		if (data_out.size() < 6)
		{
			return mifare_stage_result::rejected;
		}
		// MIFARE Classic ALU masks bit 31 (operand & 0x7FFFFFFF)
		operand = static_cast<s32>(read_from_ptr<le_t<u32>>(data_out, 2) & 0x7FFFFFFFu);
		const bool is_inc = (cmd == static_cast<u8>(mifare_cmd::increment));
		const s64 next_val = is_inc ? (static_cast<s64>(current_val) + static_cast<s64>(operand)) : (static_cast<s64>(current_val) - static_cast<s64>(operand));
		if (is_inc && next_val > max_v<s32>)
		{
			return mifare_stage_result::inc_overflow;
		}
		if (!is_inc && (next_val < min_v<s32> || (current_val == min_v<s32> && operand == 0)))
		{
			return mifare_stage_result::dec_underflow;
		}
		const s32 new_val = static_cast<s32>(next_val);
		const u8 inv_a = static_cast<u8>(~current_addr);
		write_to_ptr<le_t<s32>>(m_transfer_buffer, 0, new_val);
		write_to_ptr<le_t<s32>>(m_transfer_buffer, 4, ~new_val);
		write_to_ptr<le_t<s32>>(m_transfer_buffer, 8, new_val);
		m_transfer_buffer[12] = current_addr;
		m_transfer_buffer[13] = inv_a;
		m_transfer_buffer[14] = current_addr;
		m_transfer_buffer[15] = inv_a;
	}

	m_transfer_buffer_valid = true;
	m_transfer_src_block = block;
	m_transfer_op = cmd;
	m_transfer_operand = operand;
	return mifare_stage_result::ok;
}

void nfc_reader::build_status_response(std::vector<u8>& out, u8 res, status err)
{
	if (err != status::success)
	{
		m_last_error.release(static_cast<u8>(err));
	}
	build_response(out, {res, static_cast<u8>(err)});
}

void nfc_reader::reset_card_session()
{
	m_authenticated_sector = -1;
	m_authenticated_key = auth_key::none;
	m_classic_card_halted = false;
	m_cached_trailer_sector = -1;
	m_ul_authenticated = false;
	m_ul_card_halted = false;
	m_ul_pending_comp_write.reset();
	m_transfer_buffer_valid = false;
	m_transfer_src_block = 0;
	m_transfer_op = 0;
	m_transfer_operand = 0;
}

void nfc_reader::reset_pcsc_session(const std::shared_ptr<pcsc_driver>& pcsc)
{
	if (pcsc && pcsc->is_open() && m_authenticated_sector >= 0)
	{
		pcsc->release_target(true);
	}
	reset_card_session();
}

void nfc_reader::activate_target_state(u8 br, u8 type, bool is_type_a)
{
	m_ul_card_halted = false;
	clear_type_a_last_read();
	m_ul_pending_comp_write.reset();
	m_rfoff_42_len1_pending = false;
	std::lock_guard sw_lock(m_sw_state_mutex);
	m_mode.release(operating_mode::initiator);
	m_initiator_state.release(initiator_target_state::selected);
	m_tg1_br.release(br);
	m_tg1_type.release(type);
	if (is_type_a)
	{
		// RC-S620/S: Type A activation sets CIU_TxAuto (0x6305) to 0x4F
		write_register_value(0x6305, 0x4F);
	}
}

void nfc_reader::clear_target_session()
{
	reset_card_session();
	m_exec_card_info.clear();
	m_ul_auth_fail_count = 0;
}

void nfc_reader::reset_target_state()
{
	clear_target_session();
	std::lock_guard sw_lock(m_sw_state_mutex);
	m_tg1_br.release(0x00);
	m_tg1_type.release(0x00);
	m_initiator_state.release(initiator_target_state::released);
	if (m_mode.load() == operating_mode::initiator)
	{
		m_mode.release(operating_mode::idle);
	}
}

void nfc_reader::clear_rf_field_reg_locked()
{
	write_register_value(0x6304, static_cast<u8>(read_register_value(0x6304) & ~0x03));
}

void nfc_reader::enter_standby_mode(const std::shared_ptr<pcsc_driver>& pcsc)
{
	if (pcsc && pcsc->is_open())
	{
		// Reset active PICC/Crypto1 session via SCARD_UNPOWER_CARD on Standby.
		pcsc->unpower_card();
	}

	std::lock_guard sw_lock(m_sw_state_mutex);
	m_mode.release(operating_mode::idle);
	clear_rf_field_reg_locked();
}

void nfc_reader::apply_reset_state()
{
	// RC-S620/S: Reset (0x18 0x01 + ACK) switches Mode to 0x00 (idle) while retaining NbTg, m_last_error, and CIU_TxControl (0x6304 / RF field)
	reset_card_session();
	m_ul_auth_fail_count = 0;
	clear_type_a_last_read();
	m_rfoff_42_len1_pending = false;
	std::lock_guard sw_lock(m_sw_state_mutex);
	m_mode.release(operating_mode::idle);
}

void nfc_reader::apply_rf_field_registers_locked(u8 rf_field)
{
	const bool rf_on = (rf_field & 0x01) != 0;
	const u8 r04 = read_register_value(0x6304);
	write_register_value(0x6304, rf_on ? (r04 | 0x03) : (r04 & ~0x03));
	if (!rf_on)
	{
		const u8 r05 = read_register_value(0x6305);
		// RC-S620/S: turning RF off (CfgItem 0x01 = 0x00) clears CIU_TxAuto (0x6305) bits 1:0; RF on preserves them
		write_register_value(0x6305, static_cast<u8>(r05 & ~0x03));
	}
}

std::span<const u8> nfc_reader::extract_frame_payload(std::span<const u8> frame) noexcept
{
	const auto info = parse_frame_header_info(frame);
	if (info.hdr_len < 2 || frame.size() < info.data_offset + (info.hdr_len - 1))
	{
		return {};
	}
	return frame.subspan(info.data_offset, info.hdr_len - 1);
}

void nfc_reader::append_type_a_target_data(u8 tg, u16 atqa, u8 sak, std::span<const u8> uid, std::span<const u8> ats)
{
	const usz base = m_exec_response.size();
	m_exec_response.reserve(base + 5 + uid.size() + ats.size());
	m_exec_response.resize(base + 5);
	m_exec_response[base] = tg;
	// PN533 UM0801-03 §8.4.5 footnote 14: SENS_RES is transmitted MSB first on RC-S620/S
	write_to_ptr<be_t<u16>>(m_exec_response, base + 1, atqa);
	m_exec_response[base + 3] = sak;
	m_exec_response[base + 4] = ::narrow<u8>(uid.size());
	m_exec_response.insert(m_exec_response.end(), uid.begin(), uid.end());
	if (!ats.empty())
	{
		m_exec_response.insert(m_exec_response.end(), ats.begin(), ats.end());
	}
}

void nfc_reader::append_felica_pol_res(u8 tg, std::span<const u8> idm, std::span<const u8> pmm, std::optional<u16> sys_code)
{
	m_exec_response.reserve(m_exec_response.size() + 3 + idm.size() + pmm.size() + (sys_code ? 2u : 0u));
	m_exec_response.push_back(tg);
	m_exec_response.push_back(sys_code ? 0x14 : 0x12); // POL_RES length including this length byte
	m_exec_response.push_back(0x01);                   // POL_RES response code
	m_exec_response.insert(m_exec_response.end(), idm.begin(), idm.end());
	m_exec_response.insert(m_exec_response.end(), pmm.begin(), pmm.end());
	if (sys_code)
	{
		const usz pos = m_exec_response.size();
		m_exec_response.resize(pos + 2);
		write_to_ptr<be_t<u16>>(m_exec_response, pos, *sys_code);
	}
}

void nfc_reader::fail_classic_value_op(u8 res, std::optional<u8> extra)
{
	reset_card_session();
	m_classic_card_halted = true;
	m_last_error.release(static_cast<u8>(status::success));
	if (extra)
	{
		build_response({res, static_cast<u8>(status::success), *extra});
	}
	else
	{
		build_response({res, static_cast<u8>(status::success)});
	}
}

void nfc_reader::finish_mifare_stage_response(u8 res, mifare_stage_result stage_res, bool rty_enabled)
{
	if (stage_res == mifare_stage_result::inc_overflow)
	{
		// RC-S620/S: increment overflow halts the card and returns 0x13 (0x01 when MaxRtyCOM > 0)
		fail_classic_halted(res, map_retried_error(status::format_error, rty_enabled));
		return;
	}
	if (stage_res == mifare_stage_result::dec_underflow)
	{
		// RC-S620/S: decrement underflow / INT32_MIN dec(0) returns D5 41 00 04 and drops session
		fail_classic_value_op(res, 0x04);
		return;
	}
	if (stage_res != mifare_stage_result::ok)
	{
		// RC-S620/S: non-value-block value op returns D5 41 00 and halts card (next op 0x01)
		fail_classic_value_op(res);
		return;
	}
	build_response({res, static_cast<u8>(status::success)});
}

void nfc_reader::fail_classic_halted(u8 res, status err)
{
	reset_card_session();
	m_classic_card_halted = true;
	if (err == status::mifare_auth_error)
	{
		clear_type_a_last_read();
	}
	build_status_response(res, err);
}

void nfc_reader::fail_ul_halted(u8 res, status err)
{
	reset_card_session();
	m_ul_card_halted = true;
	build_status_response(res, err);
}

void nfc_reader::fail_ul_write_a2_reject(u8 res)
{
	// RC-S620/S: UL 0x40 0xA2 rejected target returns D5 41 00 without overwriting m_last_error, and halts card
	reset_card_session();
	m_ul_card_halted = true;
	build_response({res, static_cast<u8>(status::success)});
}

void nfc_reader::begin_ul_comp_write(u8 res, std::span<const u8> data_out, bool rty_enabled, bool phase1_ok, bool phase1_got_nak)
{
	if (data_out.size() != 2 || rty_enabled)
	{
		// RC-S620/S: invalid length or 0x42 Phase-1 retry with MaxRtyCOM > 0 fails with 0x01 and halts the card
		fail_ul_halted(res, status::timeout);
		return;
	}
	if (!phase1_ok)
	{
		// RC-S620/S: Phase-1 NAK (e.g. read-only/OOR page) halts the card and returns 0x02 (crc_error)
		fail_ul_halted(res, phase1_got_nak ? status::crc_error : status::timeout);
		return;
	}
	// RC-S620/S: Phase 1 of two-phase 0x42/0xA0 COMP_WRITE (4-bit ACK without CRC -> 0x02)
	m_ul_pending_comp_write = data_out[1];
	build_status_response(res, status::crc_error);
}

void nfc_reader::release_target_preserving_type(const std::shared_ptr<pcsc_driver>& pcsc, bool is_pcsc)
{
	if (is_pcsc)
	{
		pcsc->unpower_card();
	}
	// RC-S620/S: retain m_tg1_type so post-release 0x42/0xA0 preserve the last RF protocol
	std::lock_guard sw_lock(m_sw_state_mutex);
	m_tg1_br.release(0x00);
	m_initiator_state.release(initiator_target_state::released);
}

void nfc_reader::mark_target_lost(const std::shared_ptr<pcsc_driver>& pcsc)
{
	reset_card_session();
	m_ul_auth_fail_count = 0;
	if (pcsc && pcsc->is_open())
	{
		pcsc->unpower_card();
	}
	std::lock_guard sw_lock(m_sw_state_mutex);
	m_initiator_state.release(initiator_target_state::card_lost);
}

void nfc_reader::finish_no_target_found(u8 res, const std::shared_ptr<pcsc_driver>& pcsc, bool skip_pcsc_unpower)
{
	// RC-S620/S: 4A failure clears target state (NbTg=0) while preserving operating Mode and keeping CIU_TxControl (0x6304) RF ON (0x83)
	clear_target_session();
	if (!skip_pcsc_unpower && pcsc && pcsc->is_open())
	{
		pcsc->unpower_card();
	}
	{
		std::lock_guard sw_lock(m_sw_state_mutex);
		m_tg1_br.release(0x00);
		m_tg1_type.release(0x00);
		m_initiator_state.release(initiator_target_state::released);
	}
	build_response({res, 0x00});
}

void nfc_reader::finish_standby_timeout(u8 res, const std::shared_ptr<pcsc_driver>& pcsc, bool keep_rf_on)
{
	// RC-S620/S: 46/56 failure preserves operating Mode;
	// passive (act_pass=0) keeps RF ON (6304=83) with NbTg=1 in Mode 0 / NbTg=0 in Mode 6,
	// while active (act_pass=1) clears RF (6304=80) with NbTg=0 in Mode 0 / NbTg=1 in Mode 6.
	clear_target_session();
	if (pcsc && pcsc->is_open())
	{
		pcsc->unpower_card();
	}
	{
		std::lock_guard sw_lock(m_sw_state_mutex);
		const bool was_initiator = (m_mode.load() == operating_mode::initiator);
		m_tg1_br.release(0x00);
		m_tg1_type.release(0x00);
		m_initiator_state.release((keep_rf_on == was_initiator)
			? initiator_target_state::released
			: initiator_target_state::selected);
		if (!keep_rf_on)
		{
			clear_rf_field_reg_locked();
		}
	}
	build_status_response(res, status::timeout);
}

void nfc_reader::finish_target_timeout(u8 res, const std::shared_ptr<pcsc_driver>& pcsc)
{
	// PN533 UM0801-03 §8.4.8 / §8.4.11-§8.4.13: Preserve logical Tg identity until InRelease / Reset / RF off
	mark_target_lost(pcsc);
	build_status_response(res, status::timeout);
}

void nfc_reader::build_general_status_response(std::vector<u8>& out, u8 res, u8 last_err, bool has_target, u8 br_rx, u8 br_tx, u8 type) const
{
	// RC-S620/S appends SAM status and operating Mode (0x00/0x06) -> 11B with target, 7B without;
	// PN532 UM0701-02 §7.2.3 reads CLAD (bit 7) high in idle Virtual Card mode without external RF.
	const u8 sam_status = (m_sam_mode.load() == sam_mode::virtual_card) ? 0x80 : 0x00;
	const u8 mode = static_cast<u8>(m_mode.load());
	if (has_target)
	{
		build_response(out, {res, last_err, 0x00, 0x01, 0x01, br_rx, br_tx, type, sam_status, mode});
	}
	else
	{
		build_response(out, {res, last_err, 0x00, 0x00, sam_status, mode});
	}
}

bool nfc_reader::in_data_exchange_verifies_rf_presence(const pcsc_driver::card_status& card_info, u8 tg1_type, std::span<const u8> data_out) noexcept
{
	if (!card_info.present || data_out.empty())
	{
		return false;
	}
	if (card_info.is_felica)
	{
		return tg1_type == 0x10;
	}
	if (!card_info.is_mifare)
	{
		return !is_non_native_mifare_auth(data_out) &&
			!(data_out.size() == 2 && data_out[0] == static_cast<u8>(mifare_cmd::read_16_bytes));
	}
	const auto check = validate_mifare_in_data_exchange(data_out);
	if (check == mifare_frame_check::unsupported_cmd)
	{
		return card_info.is_iso14443_4;
	}
	if (check != mifare_frame_check::ok)
	{
		return false;
	}
	const u8 cmd = data_out[0];
	if (card_info.is_ultralight())
	{
		return !is_mifare_auth_op(cmd) && !is_mifare_value_op(cmd);
	}
	return is_mifare_auth_op(cmd);
}

void nfc_reader::append_iso14443_4_ats(std::vector<u8>& resp, const pcsc_driver::card_info& card_info)
{
	if (card_info.ats.size() >= 2 && card_info.ats[0] == card_info.ats.size())
	{
		resp.insert(resp.end(), card_info.ats.begin(), card_info.ats.end());
		return;
	}

	if (!card_info.historical_bytes.empty())
	{
		// T0 high nibble = 0 (no TA1/TB1/TC1), low nibble = FSCI = 8 (FSC = 256 bytes) per ISO/IEC 14443-4 §5.2.2
		const usz hist_len = std::min<usz>(card_info.historical_bytes.size(), 253);
		resp.push_back(::narrow<u8>(2 + hist_len));
		resp.push_back(0x08);
		resp.insert(resp.end(), card_info.historical_bytes.begin(), card_info.historical_bytes.begin() + hist_len);
		return;
	}

	resp.insert(resp.end(), default_iso14443_4_ats.begin(), default_iso14443_4_ats.end());
}

void nfc_reader::finish_type_a_activation(u8 res, const pcsc_driver::card_info& card_info, bool auto_rats, const std::shared_ptr<pcsc_driver>& pcsc)
{
	reset_pcsc_session(pcsc);
	activate_target_state(0x00, 0x00, true);

	m_exec_response.assign({res, 0x01});
	append_type_a_target_data(0x01, card_info.atqa, card_info.sak, card_info.uid);
	if (auto_rats)
	{
		append_iso14443_4_ats(m_exec_response, card_info);
	}
	build_response(m_exec_response);
}

bool nfc_reader::finish_type_b_activation(u8 res, const pcsc_driver::card_info& card_info, const std::shared_ptr<pcsc_driver>& pcsc, u8 br)
{
	m_exec_response.assign({res, 0x01});
	if (!append_type_b_target(m_exec_response, 0x01, card_info.uid, card_info.historical_bytes))
	{
		return false;
	}

	reset_pcsc_session(pcsc);
	activate_target_state(br, 0x00);
	build_response(m_exec_response);
	return true;
}

void nfc_reader::finish_fake_type_a_activation(u8 res, card_type card_t, std::span<const u8> card, std::span<const u8> uid_bytes)
{
	reset_card_session(); // Reset Crypto1/auth state for new card activation
	activate_target_state(0x00, 0x00, true);

	u16 atqa = 0x0044;
	u8 sak = 0x00;
	if (card_t != card_type::mifare_ultralight)
	{
		const bool is_4k = is_4k_card(card);
		const bool is_7b = (uid_bytes.size() == 7);
		sak = is_4k ? 0x18 : ((!is_7b && card.size() >= 8 && card[5] != 0) ? card[5] : 0x08);
		atqa = is_4k ? 0x0002 : 0x0004;
		if (!is_7b && card.size() >= 8 && (card[6] != 0 || card[7] != 0))
		{
			atqa = read_from_ptr<le_t<u16>>(card, 6);
		}
		else if (is_7b)
		{
			atqa |= 0x0040; // MF1S50YYX Table 11: 0x0044 / 44 00 (1K 7B), 0x0042 / 42 00 (4K 7B)
		}
	}

	m_exec_response.assign({res, 0x01});
	append_type_a_target_data(0x01, atqa, sak, uid_bytes);
	build_response(m_exec_response);
}

bool nfc_reader::ats_supports_br(std::span<const u8> ats, u8 br_r, u8 br_s) noexcept
{
	if (br_r == 0 && br_s == 0)
	{
		return true;
	}
	// ISO/IEC 14443-4 §5.2.3: TA1 is present only when T0 bit 4 (0x10) is set
	if (ats.size() < 3 || (ats[1] & 0x10) == 0)
	{
		return false;
	}
	const u8 ta1 = ats[2];
	if ((ta1 & 0x80) != 0 && br_r != br_s)
	{
		return false;
	}
	// DS (PICC->PCD, br_r) uses bits 2..0; DR (PCD->PICC, br_s) uses bits 6..4
	const bool ds_ok = (br_r == 0) || ((ta1 & (1u << (br_r - 1))) != 0);
	const bool dr_ok = (br_s == 0) || ((ta1 & (1u << (br_s + 3))) != 0);
	return ds_ok && dr_ok;
}

void nfc_reader::handle_ultralight_exchange(u8 res, std::span<const u8> data_out, std::vector<u8>& card, bool type_a_mi_replay_read, bool rty_enabled)
{
	const bool is_raw_thru = (res == response_code(command_code::in_communicate_thru) ||
	                          res == response_code(command_code::communicate_thru_ex));
	const auto fail_ul_timeout = [&]()
	{
		// MF0ULX1 §8.4.4/§8.4.5: Unexpected frames drop ACTIVE/AUTHENTICATED state with no answer -> timeout (0x01)
		fail_ul_halted(res, status::timeout);
	};

	const u8 total_pages = ::narrow<u8>(card.size() / 4);
	const bool is_ul11 = (total_pages == 20);
	const bool is_ul21 = (total_pages == 41);
	const bool is_ev1 = (is_ul11 || is_ul21);
	const u8 cfg0_page = is_ul11 ? 0x10 : 0x25;
	const u8 cfg1_page = is_ul11 ? 0x11 : 0x26;
	const u8 pwd_page = is_ul11 ? 0x12 : 0x27;
	const u8 pack_page = is_ul11 ? 0x13 : 0x28;

	const u8 auth0 = is_ev1 ? card[static_cast<usz>(cfg0_page) * 4 + 3] : 0xFF;
	const u8 access = is_ev1 ? card[static_cast<usz>(cfg1_page) * 4] : 0x00;
	const bool prot = (access & 0x80) != 0;
	const bool cfglck = (access & 0x40) != 0;
	const u8 authlim = access & 0x07;

	const auto try_write_ul_page = [&](u8 page, std::span<const u8, 4> wdata, bool dry_run = false) -> bool
	{
		if (page < 2 || page >= total_pages ||
			(is_ev1 && !m_ul_authenticated && page >= auth0) ||
			(is_ev1 && cfglck && (page == cfg0_page || page == cfg1_page)))
		{
			return false;
		}

		// Static lock checks (Page 2 bytes 2..3)
		const u8 lock0 = card[10];
		const u8 lock1 = card[11];
		if ((page == 3 && (lock0 & 0x08)) ||
			(page >= 4 && page <= 7 && (lock0 & (1 << page))) ||
			(page >= 8 && page <= 15 && (lock1 & (1 << (page - 8)))))
		{
			return false;
		}

		// Dynamic lock checks for MF0UL21 (Page 0x24 covering pages 0x10..0x23)
		if (is_ul21 && page >= 16 && page <= 35)
		{
			constexpr usz dl_off = 0x24 * 4;
			const bool dyn_locked = (page <= 31)
				? ((card[dl_off] & (1 << ((page - 16) / 2))) != 0)
				: ((card[dl_off + 1] & (1 << ((page - 32) / 2))) != 0);
			if (dyn_locked)
			{
				return false;
			}
		}

		if (dry_run)
		{
			return true;
		}

		if (page == 2)
		{
			// Bytes 0..1 unaffected; bytes 2..3 bitwise OR'd respecting BL freeze bits
			u8 allow0 = 0xFF;
			if (lock0 & 0x01)
			{
				allow0 &= ~0x08; // BL_OTP freezes L_OTP
			}
			if (lock0 & 0x02)
			{
				allow0 &= ~0xF0; // BL9-4 freezes L4..L7
			}
			u8 allow1 = 0xFF;
			if (lock0 & 0x02)
			{
				allow1 &= ~0x03; // BL9-4 freezes L8..L9
			}
			if (lock0 & 0x04)
			{
				allow1 &= ~0xFC; // BL15-10 freezes L10..L15
			}
			card[10] |= (wdata[2] & allow0);
			card[11] |= (wdata[3] & allow1);
		}
		else if (page == 3)
		{
			// OTP page: bitwise OR (irreversible)
			for (usz i = 0; i < 4; ++i)
			{
				card[12 + i] |= wdata[i];
			}
		}
		else if (is_ul21 && page == 0x24)
		{
			// Dynamic lock page 36 (0x24): bitwise OR respecting BL16-19..BL32-35; byte 3 ignored
			constexpr usz dl_off = 0x24 * 4;
			const u8 bl = card[dl_off + 2];
			u8 allow2 = 0xFF;
			if (bl & 0x01)
			{
				allow2 &= ~0x03;
			}
			if (bl & 0x02)
			{
				allow2 &= ~0x0C;
			}
			if (bl & 0x04)
			{
				allow2 &= ~0x30;
			}
			if (bl & 0x08)
			{
				allow2 &= ~0xC0;
			}
			const u8 allow3 = (bl & 0x10) ? 0x00 : 0x03;
			card[dl_off] |= (wdata[0] & allow2);
			card[dl_off + 1] |= (wdata[1] & allow3);
			card[dl_off + 2] |= (wdata[2] & 0x1F);
		}
		else
		{
			std::memcpy(card.data() + static_cast<usz>(page) * 4, wdata.data(), 4);
		}
		return true;
	};

	if (is_raw_thru && m_ul_pending_comp_write.has_value())
	{
		// RC-S620/S: Phase 2 of two-phase 0x42/0xA0 COMP_WRITE
		const u8 cw_page = *std::exchange(m_ul_pending_comp_write, std::nullopt);
		if (m_ul_card_halted)
		{
			build_status_response(res, status::timeout);
			return;
		}
		if (data_out.size() != 16)
		{
			fail_ul_timeout();
			return;
		}
		// Write first 4 bytes using the same page/lock checks; 4-bit ACK yields 0x02, failure halts and maps retries
		if (!try_write_ul_page(cw_page, std::span<const u8, 4>(data_out.data(), 4)))
		{
			fail_ul_halted(res, map_retried_error(status::crc_error, rty_enabled));
			return;
		}
		build_status_response(res, status::crc_error);
		return;
	}

	// RC-S620/S: InDataExchange only permits standard MIFARE command codes and exact lengths
	// (except 0x30 and 0xC0..0xB0 on UL, which are handled directly)
	if (!is_raw_thru && !type_a_mi_replay_read && !data_out.empty())
	{
		const auto chk = validate_mifare_in_data_exchange(data_out);
		const bool ul_relaxed = data_out[0] == static_cast<u8>(mifare_cmd::read_16_bytes) || is_mifare_value_op(data_out[0]);
		if (chk != mifare_frame_check::ok && !(chk == mifare_frame_check::invalid_length && ul_relaxed))
		{
			clear_type_a_last_read();
			build_response();
			return;
		}
	}
	else if (!is_raw_thru && !type_a_mi_replay_read)
	{
		build_response();
		return;
	}
	const u8 cmd = type_a_mi_replay_read ? static_cast<u8>(mifare_cmd::read_16_bytes) : data_out[0];
	if (!is_raw_thru && is_mifare_auth_op(cmd))
	{
		// RC-S620/S: valid 12B MIFARE Auth A/B (0x60/0x61) on UL returns 0x14 (mifare_auth_error), halts card, and clears the 0x40 0x41 replay slot even when already halted
		clear_type_a_last_read();
		fail_ul_halted(res, status::mifare_auth_error);
		return;
	}
	if (m_ul_card_halted)
	{
		build_status_response(res, status::timeout);
		return;
	}

	const auto fail_ul_ev1_or_timeout = [&]()
	{
		fail_ul_halted(res, map_retried_error((is_raw_thru && is_ul_ev1_nak_cmd(data_out)) ? status::crc_error : status::timeout, rty_enabled));
	};

	const auto read_page_bytes = [&](u8 page, u8* dst)
	{
		if (is_ev1 && (page == pwd_page || page == pack_page))
		{
			// MF0ULX1 §8.6.1: PWD and PACK always read as 00h
			std::memset(dst, 0x00, 4);
			return;
		}
		std::memcpy(dst, card.data() + static_cast<usz>(page) * 4, 4);
		if (is_ul21 && page == 0x24)
		{
			// MF0ULX1 §8.5.3: Byte 3 of dynamic lock page 36 (0x24) always reads as BDh
			dst[3] = 0xBD;
		}
	};

	switch (cmd)
	{
	case 0x60: // GET_VERSION (raw 1B on EV1 per MF0ULX1 §10.1) or Classic Auth A (no response -> timeout 0x01)
	{
		if (data_out.size() == 1 && is_ev1)
		{
			const u8 storage = is_ul11 ? 0x0B : 0x0E;
			build_response({res, static_cast<u8>(status::success), 0x00, 0x04, 0x03, 0x01, 0x01, 0x00, storage, 0x03});
			return;
		}
		break;
	}
	case 0x1B: // PWD_AUTH (MF0ULX1 §10.7)
	{
		if (data_out.size() != 5 || !is_ev1 || (authlim != 0 && m_ul_auth_fail_count >= authlim))
		{
			fail_ul_timeout();
			return;
		}

		const usz pwd_off = static_cast<usz>(pwd_page) * 4;
		if (std::memcmp(data_out.data() + 1, card.data() + pwd_off, 4) == 0)
		{
			m_ul_authenticated = true;
			m_ul_auth_fail_count = 0;
			const usz pack_off = static_cast<usz>(pack_page) * 4;
			build_response({res, static_cast<u8>(status::success), card[pack_off], card[pack_off + 1]});
			return;
		}
		if (authlim != 0)
		{
			++m_ul_auth_fail_count;
		}
		fail_ul_timeout();
		return;
	}
	case static_cast<u8>(mifare_cmd::read_16_bytes): // 0x30 READ (4 pages with roll-over)
	{
		if (is_raw_thru && data_out.size() != 2)
		{
			fail_ul_timeout();
			return;
		}
		// RC-S620/S: on Ultralight 0x40, short 0x30 reuses last read page (or 0x00), trailing bytes are ignored
		const u8 page = resolve_type_a_read_block(data_out, type_a_mi_replay_read);
		if (page >= total_pages)
		{
			// RC-S620/S: UL 0x30 OOR returns 0x13 (0x40) or 0x02 (0x42/0xA0), halts the card, and times out to 0x01 when retries are enabled
			fail_ul_halted(res, map_retried_error(is_raw_thru ? status::crc_error : status::format_error, rty_enabled));
			return;
		}

		u8 wrap_pages = total_pages;
		if (is_ev1 && prot && !m_ul_authenticated && auth0 < total_pages)
		{
			if (page >= auth0)
			{
				fail_ul_halted(res, is_raw_thru ? status::crc_error : status::timeout);
				return;
			}
			wrap_pages = auth0;
		}

		m_exec_response.resize(2 + mifare_block_size);
		m_exec_response[0] = res;
		m_exec_response[1] = static_cast<u8>(status::success);
		for (usz i = 0; i < 4; ++i)
		{
			const u8 src_page = static_cast<u8>((page + i) % wrap_pages);
			read_page_bytes(src_page, m_exec_response.data() + 2 + i * 4);
		}
		if (!is_raw_thru)
		{
			m_type_a_has_last_read = true;
			m_type_a_last_read_page = page;
		}
		build_response(m_exec_response);
		return;
	}
	case static_cast<u8>(ultralight_cmd::fast_read): // FAST_READ (MF0ULX1 §10.3)
	{
		if (data_out.size() != 3)
		{
			fail_ul_timeout();
			return;
		}
		const u8 start_page = data_out[1];
		const u8 end_page = data_out[2];
		if (!is_ev1 || start_page > end_page || end_page >= total_pages ||
			(prot && !m_ul_authenticated && end_page >= auth0))
		{
			fail_ul_ev1_or_timeout();
			return;
		}

		const usz num_pages = static_cast<usz>(end_page - start_page) + 1;
		m_exec_response.resize(2 + num_pages * 4);
		m_exec_response[0] = res;
		m_exec_response[1] = static_cast<u8>(status::success);
		for (usz i = 0; i < num_pages; ++i)
		{
			read_page_bytes(static_cast<u8>(start_page + i), m_exec_response.data() + 2 + i * 4);
		}
		build_response(m_exec_response);
		return;
	}
	case static_cast<u8>(ultralight_cmd::read_cnt): // READ_CNT (MF0ULX1 §10.8)
	{
		if (data_out.size() != 2 || !is_ev1 || data_out[1] >= 3)
		{
			fail_ul_ev1_or_timeout();
			return;
		}

		// Return zeroed counters when emulated from raw UL dump data
		build_response({res, static_cast<u8>(status::success), 0x00, 0x00, 0x00});
		return;
	}
	case static_cast<u8>(ultralight_cmd::read_sig): // READ_SIG (MF0ULX1 §10.4)
	{
		if (data_out.size() != 2 || !is_ev1 || data_out[1] != 0x00)
		{
			fail_ul_ev1_or_timeout();
			return;
		}

		// Return 32-byte zeroed ECC signature in Fake mode
		m_exec_response.assign(34, 0x00);
		m_exec_response[0] = res;
		m_exec_response[1] = static_cast<u8>(status::success);
		build_response(m_exec_response);
		return;
	}
	case static_cast<u8>(ultralight_cmd::check_tearing_event): // CHECK_TEARING_EVENT (MF0ULX1 §10.10)
	{
		if (data_out.size() != 2 || !is_ev1 || data_out[1] >= 3)
		{
			fail_ul_ev1_or_timeout();
			return;
		}

		build_response({res, static_cast<u8>(status::success), 0xBD});
		return;
	}
	case static_cast<u8>(mifare_cmd::write_4_bytes):  // 0xA2 WRITE (4B)
	case static_cast<u8>(mifare_cmd::write_16_bytes): // 0xA0 COMPATIBILITY_WRITE (16B -> first 4B)
	{
		if (is_raw_thru && cmd == static_cast<u8>(mifare_cmd::write_16_bytes))
		{
			static constexpr std::array<u8, 4> empty_wdata{};
			const bool p1_ok = (data_out.size() == 2) && try_write_ul_page(data_out[1], empty_wdata, true);
			begin_ul_comp_write(res, data_out, rty_enabled, p1_ok, true);
			return;
		}
		const usz expected_len = (cmd == static_cast<u8>(mifare_cmd::write_4_bytes)) ? 6 : 18;
		if (data_out.size() != expected_len)
		{
			fail_ul_timeout();
			return;
		}

		const auto fail_ul_write = [&]()
		{
			if (is_raw_thru)
			{
				fail_ul_halted(res, map_retried_error(status::crc_error, rty_enabled));
			}
			else if (cmd == static_cast<u8>(mifare_cmd::write_4_bytes))
			{
				fail_ul_write_a2_reject(res);
			}
			else
			{
				fail_ul_timeout();
			}
		};

		const u8 page = data_out[1];
		if (!try_write_ul_page(page, std::span<const u8, 4>(data_out.data() + 2, 4)))
		{
			fail_ul_write();
			return;
		}

		if (is_raw_thru && cmd == static_cast<u8>(mifare_cmd::write_4_bytes))
		{
			// RC-S620/S: UL 0x42/0xA0 0xA2 success receives a 4-bit ACK (no CRC) -> 0x02 without retry even when MaxRtyCOM > 0
			build_status_response(res, status::crc_error);
		}
		else
		{
			build_response({res, static_cast<u8>(status::success)});
		}
		return;
	}
	default:
		// MIFARE Classic Auth B (0x61), Value Block ops (0xC0/0xC1/0xC2/0xB0), INC_CNT (0xA5), and other unsupported opcodes
		break;
	}

	fail_ul_ev1_or_timeout();
}

void nfc_reader::handle_fake_classic_exchange(u8 res, std::span<const u8> data_out, bool is_raw_thru, std::vector<u8>& card, bool rty_enabled, bool type_a_mi_replay_read)
{
	const bool is_raw_2b_auth = is_raw_thru && data_out.size() == 2 && is_mifare_auth_op(data_out[0]);
	const bool is_raw_crc_err = is_raw_thru && (is_mifare_classic_raw_2b_crc_cmd(data_out) ||
		(data_out.size() == 2 && data_out[0] == static_cast<u8>(mifare_cmd::read_16_bytes)));
	const auto fail_exchange = [&](status st, bool force_reset = false, bool halt_on_exchange = false)
	{
		const bool was_authenticated = (m_authenticated_sector >= 0);
		if (is_raw_thru || force_reset)
		{
			reset_card_session();
		}
		if (halt_on_exchange && !is_raw_thru)
		{
			m_classic_card_halted = true;
		}
		// RC-S620/S: 0x42/0xA0 2B frames on MIFARE Classic (except 0x50 HLTA -> 0x01) return 0x02 (crc_error),
		// except authenticated 2B 0x60/0x61 which return 0x03 (parity_error); 0x40/0x42 time out to 0x01 when MaxRtyCOM > 0.
		const status raw_st = is_raw_2b_auth
			? (was_authenticated ? status::parity_error : status::crc_error)
			: (is_raw_crc_err ? status::crc_error : status::timeout);
		build_status_response(res, map_retried_error(is_raw_thru ? raw_st : st, rty_enabled));
	};

	const auto mifare_check = type_a_mi_replay_read ? mifare_frame_check::ok : validate_mifare_in_data_exchange(data_out);
	const u8 cmd = type_a_mi_replay_read ? static_cast<u8>(mifare_cmd::read_16_bytes) : (data_out.empty() ? u8{0} : data_out[0]);
	const bool len_relaxed = !is_raw_thru && !type_a_mi_replay_read &&
		(cmd == static_cast<u8>(mifare_cmd::read_16_bytes) || is_mifare_value_op(cmd));
	if (mifare_check != mifare_frame_check::ok && !(mifare_check == mifare_frame_check::invalid_length && len_relaxed))
	{
		if (is_raw_thru)
		{
			fail_exchange(status::timeout);
			return;
		}
		build_response(); // PN533 UM0801-03 §8.4.8: Syntax error on unknown MIFARE Cmd or invalid length
		return;
	}

	const u8 block = (cmd == static_cast<u8>(mifare_cmd::read_16_bytes))
		? resolve_type_a_read_block(data_out, type_a_mi_replay_read)
		: ((data_out.size() >= 2) ? data_out[1] : u8{0});
	const usz total_blocks = is_4k_card(card) ? mifare_4k_blocks : mifare_1k_blocks;

	if (m_classic_card_halted && !is_raw_thru)
	{
		// RC-S620/S: halted card rejects auth with 0x14 (clearing the 0x40 0x41 replay slot) and other ops with 0x01 (timeout)
		const bool is_auth_cmd = is_mifare_auth_op(cmd);
		if (is_auth_cmd)
		{
			clear_type_a_last_read();
		}
		build_status_response(res, is_auth_cmd ? status::mifare_auth_error : status::timeout);
		return;
	}

	// PN533 UM0801-03 §8.4.9: InCommunicateThru sends single raw frames without 2-phase MIFARE write/value protocol handling
	if (is_raw_thru && (cmd == static_cast<u8>(mifare_cmd::write_16_bytes) || is_mifare_value_op(cmd)))
	{
		fail_exchange(status::timeout);
		return;
	}

	switch (cmd)
	{
	case static_cast<u8>(mifare_cmd::auth_key_a):
	case static_cast<u8>(mifare_cmd::auth_key_b):
	{
		// PN533 UM0801-03 §8.4.9: InCommunicateThru does not perform Crypto1 authentication
		if (is_raw_thru)
		{
			fail_exchange(status::timeout);
			return;
		}

		if (block >= total_blocks)
		{
			fail_classic_halted(res, status::mifare_auth_error);
			return;
		}

		const auto info = get_mifare_block_info(block);
		const auto trailer = get_block_span(card, info.trailer_block);

		// MF1S503x Section 8.6.2: Corrupt access bits lock the entire sector
		if (!are_sector_access_bits_valid(trailer))
		{
			fail_classic_halted(res, status::mifare_auth_error);
			return;
		}

		const auto card_uid = get_card_uid(card);
		if (!card_uid || !std::equal(card_uid->begin(), card_uid->end(), data_out.begin() + 8))
		{
			fail_classic_halted(res, status::mifare_auth_error);
			return;
		}

		const bool is_key_a = (cmd == static_cast<u8>(mifare_cmd::auth_key_a));
		const u8 c_trailer = get_access_bits(trailer, 3).code();
		// Table 6: In configurations 000, 001, 010, Key B is readable as data and cannot authenticate
		const bool key_can_auth = is_key_a || (c_trailer != 0 && c_trailer != 1 && c_trailer != 2);
		const usz key_off = is_key_a ? 0 : 10;

		if (key_can_auth && std::memcmp(data_out.data() + 2, trailer.data() + key_off, 6) == 0)
		{
			m_authenticated_sector = info.sector;
			m_authenticated_key = is_key_a ? auth_key::key_a : auth_key::key_b;
			m_classic_card_halted = false;
			build_response({res, static_cast<u8>(status::success)});
			return;
		}
		fail_classic_halted(res, status::mifare_auth_error);
		return;
	}
	case static_cast<u8>(mifare_cmd::read_16_bytes):
	{
		const auto check = check_mifare_block_access(card, block, true, true);
		if (!check.ok())
		{
			// RC-S620/S: unauth/cross-sector/OOR 0x30 read halts card and returns 0x13 (0x01 when MaxRtyCOM > 0)
			fail_exchange(status::format_error, true, true);
			return;
		}

		if (!check.info.is_trailer)
		{
			if (!is_mifare_data_access_allowed(cmd, check.c, m_authenticated_key))
			{
				// RC-S620/S: access-denied 0x30 read halts card and returns 0x13 (0x01 when MaxRtyCOM > 0)
				fail_exchange(status::format_error, true, true);
				return;
			}

			build_prefixed_response(std::array<u8, 2>{res, static_cast<u8>(status::success)}, std::span<const u8>(card.data() + check.offset, mifare_block_size));
		}
		else
		{
			// Sector Trailer: Table 6 access conditions
			// Key A: NEVER readable
			// Access Bits: readable by Key A or Key B in all valid states
			// Key B: readable by Key A or Key B only if C in {0, 1, 2}
			const auto trailer = get_block_span(card, check.info.trailer_block);
			m_exec_response.resize(2 + mifare_block_size);
			m_exec_response[0] = res;
			m_exec_response[1] = static_cast<u8>(status::success);

			std::fill_n(m_exec_response.data() + 2, 6, u8{0x00});
			std::memcpy(m_exec_response.data() + 8, trailer.data() + 6, 4);

			if (check.c <= 2)
			{
				std::memcpy(m_exec_response.data() + 12, trailer.data() + 10, 6);
			}
			else
			{
				std::fill_n(m_exec_response.data() + 12, 6, u8{0x00});
			}

			build_response(m_exec_response);
		}
		if (!is_raw_thru)
		{
			m_type_a_has_last_read = true;
			m_type_a_last_read_page = block;
		}
		return;
	}
	case static_cast<u8>(mifare_cmd::write_16_bytes):
	{
		const auto check = check_mifare_block_access(card, block, true, true);
		if (!check.ok())
		{
			// RC-S620/S: unauth/cross-sector/OOR 0xA0 write returns 0x01 (timeout) and halts card
			fail_classic_halted(res, status::timeout);
			return;
		}

		if (!check.info.is_trailer)
		{
			if (!is_mifare_data_access_allowed(cmd, check.c, m_authenticated_key))
			{
				// RC-S620/S: access-denied 0xA0 write returns 0x01 (timeout) and halts card
				fail_exchange(status::timeout, true, true);
				return;
			}

			std::memcpy(card.data() + check.offset, data_out.data() + 2, mifare_block_size);
			build_response({res, static_cast<u8>(status::success)});
		}
		else
		{
			// Table 6 Sector trailer write:
			// Key A write: C in {0, 1} with Key A; C in {3, 4} with Key B
			// Access bits write: C in {3, 5} with Key B; C == 1 with Key A
			// Key B write: C in {0, 1} with Key A; C in {3, 4} with Key B
			bool can_write_key_a = false;
			bool can_write_access = false;
			bool can_write_key_b = false;

			if (m_authenticated_key == auth_key::key_a)
			{
				can_write_key_a = (check.c == 0 || check.c == 1);
				can_write_access = (check.c == 1);
				can_write_key_b = (check.c == 0 || check.c == 1);
			}
			else if (m_authenticated_key == auth_key::key_b)
			{
				can_write_key_a = (check.c == 3 || check.c == 4);
				can_write_access = (check.c == 3 || check.c == 5);
				can_write_key_b = (check.c == 3 || check.c == 4);
			}

			if (!can_write_key_a && !can_write_access && !can_write_key_b)
			{
				// RC-S620/S: access-denied trailer 0xA0 write returns 0x01 (timeout) and halts card
				fail_exchange(status::timeout, true, true);
				return;
			}

			if (can_write_key_a)
			{
				std::memcpy(card.data() + check.offset, data_out.data() + 2, 6);
			}
			if (can_write_access)
			{
				std::memcpy(card.data() + check.offset + 6, data_out.data() + 8, 4);

				// Sector corruption simulation: MIFARE Classic writes invalid access bits into EEPROM (write succeeds),
				// but all blocks become permanently inaccessible and the active auth session is immediately lost.
				if (!are_sector_access_bits_valid(get_block_span(card, check.info.trailer_block)))
				{
					reset_card_session();
				}
			}
			if (can_write_key_b)
			{
				std::memcpy(card.data() + check.offset + 10, data_out.data() + 12, 6);
			}

			build_response({res, static_cast<u8>(status::success)});
		}
		return;
	}
	case static_cast<u8>(mifare_cmd::write_4_bytes):
	{
		// MIFARE Classic does not support 4-byte WRITE (0xA2) -> timeout (0x01), reset session, and halt on 0x40
		fail_exchange(status::timeout, true, true);
		return;
	}
	case static_cast<u8>(mifare_cmd::increment):
	case static_cast<u8>(mifare_cmd::decrement):
	case static_cast<u8>(mifare_cmd::restore):
	{
		if (mifare_check != mifare_frame_check::ok)
		{
			fail_classic_value_op(res);
			return;
		}
		const auto check = check_mifare_block_access(card, block, false, false);
		if (!check.ok() || !is_mifare_data_access_allowed(cmd, check.c, m_authenticated_key))
		{
			// RC-S620/S: invalid/unauth/Block0/Trailer/OOR value ops return D5 41 00 and halt card (next op 0x01)
			fail_classic_value_op(res);
			return;
		}
		const auto stage_res = stage_mifare_transfer_buffer(cmd, block, std::span<const u8>(card.data() + check.offset, mifare_block_size), data_out);
		finish_mifare_stage_response(res, stage_res, rty_enabled);
		return;
	}
	case static_cast<u8>(mifare_cmd::transfer):
	{
		if (mifare_check != mifare_frame_check::ok || !m_transfer_buffer_valid)
		{
			// RC-S620/S: malformed Transfer or Transfer without staged buffer returns D5 41 00 and halts card (next op 0x01)
			fail_classic_value_op(res);
			return;
		}

		const auto check = check_mifare_block_access(card, block, false, false);
		if (!check.ok() || !is_mifare_data_access_allowed(cmd, check.c, m_authenticated_key))
		{
			// RC-S620/S: invalid/unauth/Block0/Trailer/OOR Transfer returns D5 41 00 and halts card (next op 0x01)
			fail_classic_value_op(res);
			return;
		}

		std::memcpy(card.data() + check.offset, m_transfer_buffer.data(), mifare_block_size);

		// In MIFARE Classic hardware (MF1S503x §8.6.2.1), the transfer buffer retains its content
		// until overwritten by another Increment, Decrement or Restore command.
		build_response({res, static_cast<u8>(status::success)});
		return;
	}
	default:
		build_response();
		return;
	}
}

nfc_reader::mifare_check_result nfc_reader::check_mifare_block_access(std::span<const u8> card, u8 block, bool allow_trailer, bool allow_block_0) const
{
	const auto info = get_mifare_block_info(block);

	// Check sector authentication before OOR bounds check; callers map failures to RC-S620/S status codes (0x13/0x01/0x00)
	if (m_authenticated_sector != info.sector || m_authenticated_key == auth_key::none)
	{
		return {.error = status::mifare_auth_error};
	}

	const usz total_blocks = is_4k_card(card) ? mifare_4k_blocks : mifare_1k_blocks;
	if (block >= total_blocks)
	{
		return {.error = status::timeout};
	}

	// Block 0 (Manufacturer Block) is read-only
	if (!allow_block_0 && block == 0)
	{
		return {.error = status::mifare_auth_error};
	}

	// Value operations cannot target Sector Trailer
	if (!allow_trailer && info.is_trailer)
	{
		return {.error = status::mifare_auth_error};
	}

	const auto block_data = get_block_span(card, block);
	if (block_data.empty())
	{
		return {.error = status::mifare_auth_error};
	}

	const auto trailer = get_block_span(card, info.trailer_block);
	// In MIFARE Classic (MF1S503x Section 8.6.2), if access bits for any block are corrupt, the entire sector is irreversibly locked
	if (!are_sector_access_bits_valid(trailer))
	{
		return {.error = status::mifare_auth_error};
	}

	const auto bits = get_access_bits(trailer, info.cond_index);
	const usz offset = static_cast<usz>(block) * mifare_block_size;
	return {info, bits.code(), offset, status::success};
}

void nfc_reader::ensure_worker_started_locked()
{
	if (m_worker_running.load() && !m_worker_stop.load())
	{
		return;
	}

	if (m_worker_thread)
	{
		m_worker_thread.reset();
	}

	m_worker_stop.release(false);
	m_worker_running.release(true);
	m_worker_thread = std::make_unique<named_thread<std::function<void()>>>("NFC Reader Worker Thread", [this]()
	{
		worker_loop();
	});
}

std::vector<u8> nfc_reader::alloc_task_frame_locked(std::span<const u8> frame)
{
	std::vector<u8> buf;
	if (!m_free_task_frames.empty())
	{
		buf = std::move(m_free_task_frames.back());
		m_free_task_frames.pop_back();
	}
	else
	{
		buf.reserve(std::max<usz>(frame.size(), 300));
	}
	buf.assign(frame.begin(), frame.end());
	return buf;
}

void nfc_reader::recycle_task_frame_locked(std::vector<u8>& frame)
{
	frame.clear();
	if (frame.capacity() > 0 && frame.capacity() <= 4096 &&
		!m_worker_stop.load() &&
		m_free_task_frames.size() < max_pooled_task_frames)
	{
		if (m_free_task_frames.empty())
		{
			m_free_task_frames.reserve(max_pooled_task_frames);
		}
		m_free_task_frames.push_back(std::move(frame));
	}
}

void nfc_reader::clear_task_queue_locked()
{
	for (auto& queued : m_task_queue)
	{
		recycle_task_frame_locked(queued.frame);
	}
	m_task_queue.clear();
}

void nfc_reader::cancel_pending_io()
{
	std::shared_ptr<pcsc_driver> active_pcsc;
	std::shared_ptr<pcsc_driver> opening_pcsc;
	std::shared_ptr<pcsc_driver> active_closing;
	{
		std::lock_guard dev_lock(m_device_mutex);
		active_pcsc = m_pcsc;
		opening_pcsc = m_opening_pcsc;
	}
	{
		std::lock_guard task_lock(m_task_mutex);
		active_closing = m_active_closing_pcsc;
	}
	for (const auto& pc : {active_pcsc, opening_pcsc, active_closing})
	{
		if (pc)
		{
			pc->cancel_io();
		}
	}
}

void nfc_reader::stop_worker()
{
	std::lock_guard lifecycle_lock(m_worker_lifecycle_mutex);
	if (!m_worker_running.load() && !m_worker_thread)
	{
		return;
	}

	std::vector<std::shared_ptr<pcsc_driver>> pending_close;
	{
		std::lock_guard lock(m_task_mutex);
		m_worker_stop.release(true);
		clear_task_queue_locked();
		while (!m_closing_pcsc_queue.empty())
		{
			pending_close.push_back(std::move(m_closing_pcsc_queue.front()));
			m_closing_pcsc_queue.pop_front();
		}
		m_task_seq.release(0);
		m_task_cv.notify_all();
	}

	if (m_worker_thread)
	{
		cancel_pending_io();
		for (const auto& pc : pending_close)
		{
			if (pc)
			{
				pc->cancel_io();
			}
		}
		m_worker_thread.reset();
	}

	{
		std::lock_guard lock(m_task_mutex);
		m_worker_task_busy = false;
		m_free_task_frames.clear();
	}

	{
		std::lock_guard buffer_lock(m_buffer_mutex);
		reset_sequence_tracking_locked();
	}

	for (const auto& pc : pending_close)
	{
		if (pc)
		{
			pc->close();
		}
	}

	m_worker_running.release(false);
}

void nfc_reader::prune_superseded_tasks_locked()
{
	// Remove obsolete or ACK-aborted tasks anywhere in the queue when superseded by newer commands.
	// Never prune ACK-aborted activation commands (so cleanup_aborted_activation still runs),
	// internal apply_reset tasks, non-ACKed RF data exchanges, or register/config mutations.
	if (m_task_queue.empty())
	{
		return;
	}

	const u64 current_seq = m_task_seq.load();
	const u64 aborted_act_id = m_aborted_activation_id.load();
	const u64 aborted_tsk_id = m_aborted_task_id.load();

	bool has_later_teardown = false;
	bool has_later_activation = false;
	bool has_later_select_or_deselect = false;

	const auto should_prune = [&](const worker_task& t, bool is_last) noexcept -> bool
	{
		if (t.kind != worker_task_kind::command)
		{
			return false;
		}
		const u8 cmd = extract_cmd_byte(t.frame);
		if (is_abortable_rf_exchange(cmd) && t.id <= aborted_tsk_id)
		{
			return true;
		}
		if (is_last || t.id >= current_seq)
		{
			return false;
		}
		if (is_activation_command(cmd))
		{
			return t.id > aborted_act_id && (has_later_teardown || has_later_activation);
		}
		if (cmd == static_cast<u8>(command_code::in_select))
		{
			return has_later_teardown || has_later_activation || has_later_select_or_deselect;
		}
		if (cmd == static_cast<u8>(command_code::in_deselect))
		{
			return has_later_teardown || has_later_activation;
		}
		return cmd == static_cast<u8>(command_code::get_general_status) ||
		       cmd == static_cast<u8>(command_code::diagnose);
	};

	const auto update_later_flags = [&](const worker_task& t) noexcept
	{
		if (t.kind == worker_task_kind::apply_reset)
		{
			has_later_teardown = true;
			return;
		}
		const std::span<const u8> payload = extract_frame_payload(t.frame);
		const u8 cmd = payload.empty() ? 0 : payload[0];
		if (cmd == static_cast<u8>(command_code::reset) ||
			cmd == static_cast<u8>(command_code::in_release) ||
			cmd == static_cast<u8>(command_code::power_down) ||
			is_rf_off_rfconfig(payload))
		{
			has_later_teardown = true;
		}
		if (is_activation_command(cmd))
		{
			has_later_activation = true;
		}
		if (cmd == static_cast<u8>(command_code::in_select) ||
			cmd == static_cast<u8>(command_code::in_deselect))
		{
			has_later_select_or_deselect = true;
		}
	};

	// Reverse pass marks obsolete entries by zeroing and clearing frame buffers in-place (zero heap allocs)
	usz pruned_count = 0;
	for (usz i = m_task_queue.size(); i-- > 0;)
	{
		auto& t = m_task_queue[i];
		if (should_prune(t, i + 1 == m_task_queue.size()))
		{
			recycle_task_frame_locked(t.frame);
			++pruned_count;
		}
		else
		{
			update_later_flags(t);
		}
	}

	if (pruned_count == 0)
	{
		return;
	}

	usz write_idx = 0;
	for (usz read_idx = 0; read_idx < m_task_queue.size(); ++read_idx)
	{
		if (m_task_queue[read_idx].kind == worker_task_kind::apply_reset || !m_task_queue[read_idx].frame.empty())
		{
			if (write_idx != read_idx)
			{
				m_task_queue[write_idx] = std::move(m_task_queue[read_idx]);
			}
			++write_idx;
		}
	}
	m_task_queue.resize(write_idx);
}

void nfc_reader::ensure_worker_pcsc_ready()
{
	if (m_device_switch_pending.load() ||
		(m_pcsc_mode.load() && !m_pcsc_active.load() &&
		 steady_clock::now() - m_last_device_open_attempt >= device_open_retry_interval))
	{
		apply_requested_device();
	}
}

void nfc_reader::execute_worker_command_locked(worker_task& task, std::vector<u8>& dummy_card)
{
	const u8 task_cmd = extract_cmd_byte(task.frame);
	const bool task_is_activation = is_activation_command(task_cmd);

	bool already_aborted_activation = false;
	bool already_aborted_exchange = false;
	if (task_is_activation)
	{
		already_aborted_activation = (task.id <= m_aborted_activation_id.load());
	}
	else if (is_abortable_rf_exchange(task_cmd))
	{
		already_aborted_exchange = (task.id <= m_aborted_task_id.load());
	}

	bool pending_reset = false;
	if (!already_aborted_activation && !already_aborted_exchange)
	{
		m_active_exec_task_id.store(task.id);
		pending_reset = execute_command(task.frame, dummy_card, false);
		m_active_exec_task_id.release(0);
	}
	task.frame.clear();

	bool cleanup_aborted_activation = false;
	{
		std::lock_guard buffer_lock(m_buffer_mutex);
		const u64 latest_aborted = m_aborted_activation_id.load();
		// Check m_task_seq while holding m_buffer_mutex so process_request cannot clear/increment between check and write
		const bool task_is_current = !already_aborted_activation && !already_aborted_exchange &&
			(task.id == m_task_seq.load());
		if (task_is_current && !m_exec_response.empty())
		{
			clear_power_down_tracking_locked();
			append_response_to_tx_locked(m_exec_response);
			if (task.id == m_pending_worker_task_id)
			{
				m_pending_worker_task_id = 0;
			}
			if (task.id == m_pending_activation_id)
			{
				m_pending_activation_id = 0;
			}
			set_pending_ack_locked(task.id, pending_reset);
		}
		else if (task_is_current && task.id == m_pending_power_down_task_id)
		{
			// RC-S620/S §8.2.3: PowerDown enters soft power-down after ACK and defers D5 17 00 until WakeUpEnable triggers
			if (task.id == m_pending_worker_task_id)
			{
				m_pending_worker_task_id = 0;
			}
			clear_pending_ack_locked();
			if (m_power_down_wakeup_seen && (m_power_down_wakeup_flags & 0x10) != 0)
			{
				append_deferred_power_down_response_locked();
				clear_power_down_tracking_locked();
			}
			else
			{
				m_power_down_awaiting_wakeup = true;
			}
		}
		else
		{
			if (task.id == m_pending_power_down_task_id)
			{
				clear_power_down_tracking_locked();
			}
			if (task.id == m_pending_worker_task_id)
			{
				m_pending_worker_task_id = 0;
			}
			if (task.id == m_pending_activation_id)
			{
				m_pending_activation_id = 0;
			}
			if (task_is_activation && task.id <= latest_aborted)
			{
				// Host ACK aborted this activation command before its response was committed (RC-S620/S §3.2.2 / PN533 UM0801-03 §3.1.2.7 & §7.1.2.1)
				cleanup_aborted_activation = true;
				if (latest_aborted == task.id)
				{
					m_aborted_activation_id.store(0);
				}
			}
		}
		m_exec_response.clear();
	}

	if (cleanup_aborted_activation)
	{
		const bool had_active_session =
			(m_initiator_state.load() != initiator_target_state::released) ||
			(m_authenticated_sector >= 0);
		reset_target_state();
		const auto pcsc = m_pcsc_active.load() ? get_pcsc() : nullptr;
		const bool has_live_card = pcsc && pcsc->is_open() && pcsc->has_card_handle();
		enter_standby_mode((had_active_session || has_live_card) ? pcsc : nullptr);
	}
}

void nfc_reader::worker_loop()
{
	std::vector<u8> dummy_card;
	worker_task task;

	while (true)
	{
		std::shared_ptr<pcsc_driver> close_pcsc;
		bool need_device_open = false;
		{
			std::unique_lock lock(m_task_mutex);
			m_worker_task_busy = false;
			if (task.frame.capacity() > 0)
			{
				recycle_task_frame_locked(task.frame);
			}
			task = {};

			while (true)
			{
				if (!m_closing_pcsc_queue.empty())
				{
					close_pcsc = std::move(m_closing_pcsc_queue.front());
					m_closing_pcsc_queue.pop_front();
					m_active_closing_pcsc = close_pcsc;
					break;
				}
				if (m_worker_stop.load() && m_task_queue.empty())
				{
					// Mark stopped while holding m_task_mutex so switch_to_fake_mode() cannot defer close to an exiting worker
					m_worker_running.release(false);
					return;
				}
				if (!m_task_queue.empty())
				{
					prune_superseded_tasks_locked();
					task = std::move(m_task_queue.front());
					m_task_queue.pop_front();
					m_worker_task_busy = true;
					break;
				}
				if (m_device_switch_pending.load())
				{
					need_device_open = true;
					break;
				}
				m_task_cv.wait(lock);
			}
		}

		if (close_pcsc)
		{
			close_pcsc->close();
			close_pcsc.reset();
			std::lock_guard lock(m_task_mutex);
			m_active_closing_pcsc.reset();
			continue;
		}

		if (need_device_open)
		{
			ensure_worker_pcsc_ready();
			continue;
		}

		if (task.kind == worker_task_kind::command)
		{
			dummy_card.clear();
		}
		ensure_worker_pcsc_ready();

		std::lock_guard exec_lock(m_exec_mutex);
		if (!m_pcsc_mode.load() ||
			task.id <= m_min_worker_task_id.load())
		{
			task.frame.clear();
		}
		else if (task.kind == worker_task_kind::apply_reset)
		{
			apply_reset_state();
		}
		else
		{
			execute_worker_command_locked(task, dummy_card);
		}
	}
}

bool nfc_reader::commit_sync_response(std::vector<u8>& response_buf, bool pending_reset, std::optional<u8> power_down_wakeup)
{
	std::lock_guard lock(m_buffer_mutex);
	clear_power_down_tracking_locked();
	const bool aborted_activation = mark_inflight_aborted_locked();
	const u64 seq = ++m_task_seq;
	set_pending_ack_locked(seq, pending_reset);
	reset_tx_buffer_locked();
	append_ack_to_tx();
	if (!response_buf.empty())
	{
		m_response_offset = m_tx_buffer.size();
		m_tx_buffer.insert(m_tx_buffer.end(), response_buf.begin(), response_buf.end());
		response_buf.clear();
	}
	if (power_down_wakeup.has_value())
	{
		m_power_down_awaiting_wakeup = true;
		m_power_down_wakeup_flags = *power_down_wakeup;
	}
	return aborted_activation;
}

void nfc_reader::append_response_to_tx_locked(std::vector<u8>& response_buf)
{
	if (m_response_offset == no_response_offset && m_tx_read_pos == m_tx_buffer.size())
	{
		// Host already consumed ACK; hand off buffer without copying or losing capacity
		m_tx_buffer.clear();
		m_tx_buffer.swap(response_buf);
		m_tx_read_pos = 0;
		m_response_offset = 0;
	}
	else
	{
		m_response_offset = m_tx_buffer.size();
		m_tx_buffer.insert(m_tx_buffer.end(), response_buf.begin(), response_buf.end());
		response_buf.clear();
	}
}

void nfc_reader::append_deferred_power_down_response_locked()
{
	build_response(m_power_down_tx_scratch, {response_code(command_code::power_down), static_cast<u8>(status::success)});
	append_response_to_tx_locked(m_power_down_tx_scratch);
}

bool nfc_reader::can_prune_queue_for_inline_locked(bool allow_deferred_reset_bypass)
{
	const u64 aborted_act_id = m_aborted_activation_id.load();
	const u64 aborted_tsk_id = m_aborted_task_id.load();
	bool preserve_deferred_cleanup = false;
	for (const auto& t : m_task_queue)
	{
		if (t.kind == worker_task_kind::apply_reset)
		{
			if (!allow_deferred_reset_bypass)
			{
				return false;
			}
			preserve_deferred_cleanup = true;
			continue;
		}
		const u8 cmd = extract_cmd_byte(t.frame);
		if (t.id <= aborted_act_id)
		{
			if (!allow_deferred_reset_bypass)
			{
				return false;
			}
			preserve_deferred_cleanup = true;
			continue;
		}
		if (is_abortable_rf_exchange(cmd) && t.id <= aborted_tsk_id)
		{
			// ACK-aborted RF data exchanges skip execution with no hardware cleanup and can always be pruned
			preserve_deferred_cleanup = true;
			continue;
		}
		if (cmd != static_cast<u8>(command_code::in_list_passive_target) &&
			cmd != static_cast<u8>(command_code::in_select) &&
			cmd != static_cast<u8>(command_code::get_general_status))
		{
			return false;
		}
	}
	if (!preserve_deferred_cleanup)
	{
		clear_task_queue_locked();
	}
	else
	{
		prune_superseded_tasks_locked();
	}
	return true;
}

bool nfc_reader::try_execute_sw_command_locked(
	std::span<const u8> payload, bool is_pcsc, const std::shared_ptr<pcsc_driver>& pcsc,
	std::vector<u8>& out, bool& out_pending_reset, bool prune_queue_if_inline)
{
	out_pending_reset = false;
	const auto rf_off_now = [&]() -> bool
	{
		return is_rf_field_off_state(is_pcsc, pcsc);
	};

	const bool oversized = payload.empty() || payload.size() > max_host_payload_size;
	const auto command = oversized ? command_code::diagnose : static_cast<command_code>(payload[0]);
	bool can_handle_inline = oversized;
	bool queue_independent = oversized;
	if (!oversized)
	{
		const auto init_state = m_initiator_state.load();
		switch (command)
		{
		case command_code::diagnose:
		{
			// RC-S620/S: NumTst 0x04 polls 212k/424k FeliCa in Mode 0; NumTst 0x06 depends on active T=CL state in Mode 6.
			const bool is_d04_pcsc = is_pcsc && payload.size() == 3 && payload[1] == 0x04 &&
				(payload[2] == 0x01 || payload[2] == 0x02) && m_mode.load() == operating_mode::idle;
			const bool is_d06_tcl = is_pcsc && payload.size() == 2 && payload[1] == 0x06 &&
				m_mode.load() == operating_mode::initiator && init_state != initiator_target_state::released &&
				auto_rats_enabled();
			can_handle_inline = !is_d04_pcsc && !is_d06_tcl;
			queue_independent = (payload.size() < 2 || (payload[1] != 0x06 && payload[1] != 0x04));
			break;
		}
		case command_code::get_general_status:
			can_handle_inline = payload.size() != 1 || !is_pcsc ||
			                    rf_off_now() || init_state != initiator_target_state::selected;
			break;
		case command_code::rf_configuration:
		{
			// CfgItem 0x01 in PC/SC mode requires worker m_exec_mutex for unpower_card()/set_rf_field(true);
			// CfgItem 0x04 retry-enable transitions sync Identiv Escape 0xA7 on the worker without holding m_sw_state_mutex.
			// Other items (except 0x82, which requires Mode 0) do not depend on deferred Reset teardown.
			const bool is_pcsc_active_mode = m_pcsc_mode.load() || is_pcsc;
			const bool is_cfg_01 = payload.size() >= 2 && payload[1] == 0x01;
			const bool is_pcsc_cfg_04_toggle = is_pcsc_active_mode && payload.size() == 3 && payload[1] == 0x04 &&
			                                   ((payload[2] != 0) != (m_max_rty_com != 0));
			can_handle_inline = !is_cfg_01 && (!prune_queue_if_inline || !is_pcsc_cfg_04_toggle);
			queue_independent = (payload.size() < 2) || (!is_cfg_01 && !is_pcsc_cfg_04_toggle && payload[1] != 0x82);
			break;
		}
		case command_code::in_deselect:
			// Route valid non-deselected InDeselect (Fake and PC/SC) through execute_command so reset_card_session() runs under m_exec_mutex
			can_handle_inline = m_mode.load() != operating_mode::initiator ||
			                    payload.size() != 3 || payload[1] != 0x01 || payload[2] != 0x01 ||
			                    rf_off_now() ||
			                    init_state == initiator_target_state::released ||
			                    init_state == initiator_target_state::deselected;
			break;
		case command_code::in_select:
			// Re-selecting a deselected or timed-out PC/SC target with RF ON requires worker presence/UID probing
			can_handle_inline = m_mode.load() != operating_mode::initiator ||
			                    payload.size() != 2 || payload[1] != 0x01 ||
			                    rf_off_now() || !is_pcsc ||
			                    (init_state != initiator_target_state::deselected &&
			                     init_state != initiator_target_state::card_lost);
			break;
		case command_code::write_register:
			// Writes touching CIU_TxControl (0x6304) in PC/SC mode sync RF state inside execute_command;
			// CIU-register writes remain ordered behind any queued Reset or aborted activation cleanup.
			can_handle_inline = !prune_queue_if_inline || !((m_pcsc_mode.load() || is_pcsc) && has_write_reg_addr_in_range(payload, 0x6304, 0x6304));
			queue_independent = !has_write_reg_addr_in_range(payload, 0x6100, 0x63FF);
			break;
		case command_code::get_firmware_version:
		case command_code::read_register:
		case command_code::read_gpio:
		case command_code::write_gpio:
		case command_code::set_serial_baud_rate: // AN10682 §5.3 / PN532 §7.2.8: arming only until host ACK arrives
		case command_code::sam_configuration:
		case command_code::reset: // RC-S620/S §8.2.5: arming only until host ACK arrives
		case command_code::rf_regulation_test:
			can_handle_inline = true;
			queue_independent = true;
			break;
		case command_code::set_parameters:
			can_handle_inline = true;
			// Do not bypass pending apply_reset / aborted cleanup in the worker queue
			queue_independent = false;
			break;
		case command_code::tg_get_data:
		case command_code::tg_get_initiator_command:
		case command_code::tg_get_target_status:
		case command_code::tg_set_data:
		case command_code::tg_response_to_initiator:
		case command_code::tg_set_general_bytes:
		case command_code::tg_set_meta_data:
		case command_code::tg_set_data_secure:
		case command_code::tg_set_meta_data_secure:
			can_handle_inline = true;
			break;
		default:
			can_handle_inline = false;
			break;
		}
	}

	if (!can_handle_inline)
	{
		return false;
	}

	if (prune_queue_if_inline)
	{
		std::lock_guard task_lock(m_task_mutex);
		if (((command == command_code::in_select || command == command_code::in_deselect) && m_worker_task_busy) ||
			!can_prune_queue_for_inline_locked(queue_independent))
		{
			return false;
		}
	}

	out.clear();

	// RC-S620/S §5.2.2: Any packet received while in Mode 1 cancels TgInitTarget and returns to Mode 0
	if (m_mode.load() == operating_mode::target_init)
	{
		m_mode.release(operating_mode::idle);
	}

	if (oversized)
	{
		build_error_response(out);
		return true;
	}

	const u8 res = response_code(command);
	switch (command)
	{
	case command_code::diagnose:
	{
		// PN533 UM0801-03 §8.2.1 Diagnose (0x00)
		if (payload.size() < 2)
		{
			build_error_response(out);
			break;
		}

		const u8 num_tst = payload[1];
		switch (num_tst)
		{
		case 0x00: // Communication Line Test
		{
			// RC-S620/S: omits NumTst (0x00) echo from response (00 00 <data> -> D5 01 <data>)
			const std::array<u8, 1> prefix{res};
			build_prefixed_response(out, prefix, payload.subspan(2));
			break;
		}
		case 0x01: // ROM Test: 0x00 = OK
		case 0x02: // RAM Test: 0x00 = OK
		{
			if (payload.size() != 2)
			{
				build_error_response(out);
				break;
			}
			build_response(out, {res, 0x00});
			break;
		}
		case 0x04: // Polling Test to Target (0x01 = 212k, 0x02 = 424k)
		{
			// RC-S620/S: Mode 0 returns D5 01 00 if FeliCa responds or D5 01 80 if not; Mode 6 returns 7F
			if (m_mode.load() != operating_mode::idle || payload.size() != 3 || (payload[2] != 0x01 && payload[2] != 0x02))
			{
				build_error_response(out);
				break;
			}
			// RC-S620/S: NumTst 0x04 enables RF (6304: 80->83) and leaves RF ON
			write_register_value(0x6304, static_cast<u8>(read_register_value(0x6304) | 0x03));
			build_response(out, {res, 0x80});
			break;
		}
		case 0x05: // Echo Back Test (no response frame)
		{
			if (payload.size() != 5)
			{
				build_error_response(out);
				break;
			}
			write_register_value(0x6302, payload[3]);
			write_register_value(0x6303, payload[4]);
			out.clear();
			break;
		}
		case 0x06: // Attention/Presence check
		{
			// RC-S620/S: returns 7F in Mode 0 and D5 01 27 in Mode 6 without overwriting m_last_error
			if (payload.size() != 2 || m_mode.load() != operating_mode::initiator)
			{
				build_error_response(out);
				break;
			}
			build_response(out, {res, static_cast<u8>(status::context_error)});
			break;
		}
		case 0x07: // Antenna Test
		{
			if (payload.size() != 3)
			{
				build_error_response(out);
				break;
			}
			write_register_value(0x610C, payload[2]);
			build_response(out, {res, 0x00});
			break;
		}
		default:
			build_error_response(out);
			break;
		}
		break;
	}
	case command_code::get_firmware_version:
	{
		// RC-S620/S §8.2.1 / PN533 UM0801-03 §8.2.2 GetFirmwareVersion (0x02) -> IC=0x33 v1.30 (Support: ISO14443A/B + ISO18092)
		// RC-S620/S: ignores extra payload bytes
		build_response(out, {res, 0x33, 0x01, 0x30, 0x07});
		break;
	}
	case command_code::get_general_status:
	{
		// RC-S620/S: ignores extra payload bytes
		const u8 last_err = m_last_error.exchange(0x00);
		const bool has_target = (m_initiator_state.load() != initiator_target_state::released);
		const u8 br = m_tg1_br.load();
		build_general_status_response(out, res, last_err, has_target, br, br, m_tg1_type.load());
		break;
	}
	case command_code::read_register:
	{
		// RC-S620/S: ReadRegister (0x06) allows 0..64 big-endian addresses -> VAL1..VALn (no Status byte, 65 -> 7F)
		if ((payload.size() - 1) % 2 != 0)
		{
			build_error_response(out);
			break;
		}

		const usz num_addrs = (payload.size() - 1) / 2;
		if (num_addrs > 64 || !has_valid_reg_addrs(payload.subspan(1), 2))
		{
			build_error_response(out);
			break;
		}

		out.clear();
		out.reserve(1 + num_addrs);
		out.push_back(res);
		for (usz i = 0; i < num_addrs; ++i)
		{
			const u16 addr = read_from_ptr<be_t<u16>>(payload, 1 + 2 * i);
			out.push_back(read_register_value(addr));
		}
		build_response(out, out);
		break;
	}
	case command_code::write_register:
	{
		// RC-S620/S: WriteRegister (0x08) accepts 0..64 (ADR_H, ADR_L, VAL) triplets.
		// Length errors (mod 3 != 0 or > 64) return 7F without overwriting m_last_error.
		if ((payload.size() - 1) % 3 != 0)
		{
			build_error_response(out);
			break;
		}

		const usz num_triplets = (payload.size() - 1) / 3;
		if (num_triplets > 64)
		{
			build_error_response(out);
			break;
		}

		// RC-S620/S: clears Mode 6 RF error after length check even on invalid address (7F),
		// while preserving Mode 0 timeout error (0x01 from 0x46/0x56).
		if (m_mode.load() == operating_mode::initiator)
		{
			m_last_error.release(static_cast<u8>(status::success));
		}
		if (!has_valid_reg_addrs(payload.subspan(1), 3))
		{
			build_error_response(out);
			break;
		}

		for (usz i = 0; i < num_triplets; ++i)
		{
			const u16 addr = read_from_ptr<be_t<u16>>(payload, 1 + 3 * i);
			const u8 val = payload[3 + 3 * i];
			write_register_value(addr, val);
		}
		// RC-S620/S: returns D5 09 followed by one 0x00 status byte per triplet (0 triplets -> D5 09)
		out.assign(1 + num_triplets, static_cast<u8>(status::success));
		out[0] = res;
		build_response(out, out);
		break;
	}
	case command_code::read_gpio:
	{
		// PN533 UM0801-03 §8.2.6 ReadGPIO (0x0C): returns P3 (P35..P30), P7 (P72..P71), I0/I1 (0x00)
		// RC-S620/S: ignores extra payload bytes
		build_response(out, {res, static_cast<u8>(m_gpio_p3 & 0x3F), static_cast<u8>(m_gpio_p7 & 0x06), 0x00});
		break;
	}
	case command_code::write_gpio:
	{
		// PN533 UM0801-03 §8.2.7 WriteGPIO (0x0E); P3=0x08 multiplexes vendor buzzer control (ignored without buzzer)
		// RC-S620/S: accepts any payload length and returns D5 0F
		if (payload.size() == 3)
		{
			const u8 p3_in = payload[1];
			const u8 p7_in = payload[2];
			if (p3_in != 0x08)
			{
				if (p3_in & 0x80)
				{
					write_register_value(0xFFB0, static_cast<u8>((m_gpio_p3 & ~0x34) | (p3_in & 0x34)));
				}
				if (p7_in & 0x80)
				{
					write_register_value(0xFFF7, p7_in & 0x06);
				}
			}
		}
		build_response(out, {res});
		break;
	}
	case command_code::set_serial_baud_rate:
	{
		// AN10682 §5.3 / PN532 UM0701-02 §7.2.8 SetSerialBaudRate (0x10): BR in 0x00..0x08 (software mock)
		if (payload.size() != 2 || payload[1] > 0x08)
		{
			build_error_response(out);
			break;
		}
		build_response(out, {res});
		break;
	}
	case command_code::set_parameters:
	{
		// RC-S620/S §8.2.2 / PN533 UM0801-03 §8.2.8 SetParameters (0x12): Mode 0 only.
		// Lock b3=1 and preserve host-specified b4 (fAutomaticRATS) and b2 (fAutomaticATR_RES);
		// b7, b6 (pre/postamble strip), b5, b1, b0 are fixed 0.
		if (payload.size() != 2 || m_mode.load() != operating_mode::idle)
		{
			build_error_response(out);
			break;
		}
		m_parameters_flags.release(static_cast<u8>((payload[1] & 0x14) | 0x08));
		build_response(out, {res});
		break;
	}
	case command_code::sam_configuration:
	{
		// AN10682 §12.3.7 / PN532 UM0701-02 §7.2.10 SAMConfiguration (0x14):
		// [0x14][Mode][Timeout?][IRQ?]; Timeout is mandatory in Virtual Card mode (0x02).
		const u8 mode_val = (payload.size() >= 2) ? payload[1] : u8{0};
		const auto mode = static_cast<sam_mode>(mode_val);
		const u8 irq = (payload.size() == 4) ? payload[3] : u8{0x01};
		if (payload.size() < 2 || payload.size() > 4 ||
			mode_val < static_cast<u8>(sam_mode::normal) || mode_val > static_cast<u8>(sam_mode::dual_card) ||
			(mode == sam_mode::virtual_card && payload.size() < 3) ||
			irq > 0x01)
		{
			build_error_response(out);
			break;
		}
		m_sam_mode.release(mode);
		build_response(out, {res});
		break;
	}
	case command_code::reset:
	{
		// RC-S620/S §8.2.5 Reset (0x18): defer Mode 0 / Standby transition until host sends ACK
		if (payload.size() != 2 || payload[1] != 0x01)
		{
			build_error_response(out);
			break;
		}
		out_pending_reset = true;
		build_response(out, {res});
		break;
	}
	case command_code::rf_configuration:
	{
		// RC-S620/S §8.2.4 & PN533 UM0801-03 §8.4.1 RFConfiguration (0x32)
		if (payload.size() < 2)
		{
			build_error_response(out);
			break;
		}

		const u8 cfg_item = payload[1];
		switch (cfg_item)
		{
		case 0x01: // Handled under m_exec_mutex in execute_command so Fake and PC/SC share RF/session logic
			return false;
		case 0x02:
		{
			if (payload.size() != 5 || payload[3] > 0x10 || payload[4] > 0x10)
			{
				build_error_response(out);
				break;
			}
			build_response(out, {res});
			break;
		}
		case 0x04:
		{
			if (payload.size() != 3)
			{
				build_error_response(out);
				break;
			}
			m_max_rty_com = payload[2];
			build_response(out, {res});
			break;
		}
		case 0x81:
		{
			if (payload.size() != 3)
			{
				build_error_response(out);
				break;
			}
			// RC-S620/S §8.2.4 CfgItem 0x81: RF-ON wait time
			build_response(out, {res});
			break;
		}
		case 0x05:
		{
			if (payload.size() != 5)
			{
				build_error_response(out);
				break;
			}
			m_max_passive_retries = payload[4];
			build_response(out, {res});
			break;
		}
		case 0x0A:
		case 0x0B:
		{
			const bool is_106k = (cfg_item == 0x0A);
			const usz count = is_106k ? 11 : 8;
			if (payload.size() != 2 + count)
			{
				build_error_response(out);
				break;
			}
			struct analog_ciu_entry
			{
				u16 reg;
				usz off;
			};
			static constexpr std::array<analog_ciu_entry, 7> common_analog_ciu = {{
				{0x6316, 0}, {0x6317, 1}, {0x6318, 2}, {0x6319, 3}, {0x6309, 4}, {0x6308, 5}, {0x6313, 7},
			}};
			for (const auto [reg, off] : common_analog_ciu)
			{
				write_register_value(reg, payload[2 + off]);
			}
			if (is_106k)
			{
				write_register_value(0x6314, payload[10]);
				write_register_value(0x630C, payload[11]);
				write_register_value(0x6315, payload[12]);
			}
			build_response(out, {res});
			break;
		}
		case 0x0C:
		{
			if (payload.size() != 5)
			{
				build_error_response(out);
				break;
			}
			write_register_value(0x6317, payload[2]);
			write_register_value(0x6319, payload[3]);
			write_register_value(0x6308, payload[4]);
			build_response(out, {res});
			break;
		}
		case 0x0D:
		{
			if (payload.size() != 11)
			{
				build_error_response(out);
				break;
			}
			std::copy_n(payload.begin() + 2, m_rf_analog_14443_4.size(), m_rf_analog_14443_4.begin());
			write_register_value(0x6308, payload[2]);
			write_register_value(0x6314, payload[3]);
			write_register_value(0x630C, payload[4]);
			build_response(out, {res});
			break;
		}
		case 0x82:
		{
			if (payload.size() != 5 || m_mode.load() != operating_mode::idle ||
				payload[2] > 0x0E || payload[3] < 0x01 || payload[3] > 0x3B || payload[4] > 0x0E)
			{
				build_error_response(out);
				break;
			}
			build_response(out, {res});
			break;
		}
		case 0x83:
		{
			// RC-S620/S: CfgItem 0x83 accepts a 2-byte config payload
			if (payload.size() != 4)
			{
				build_error_response(out);
				break;
			}
			build_response(out, {res});
			break;
		}
		default:
			build_error_response(out);
			break;
		}
		break;
	}
	case command_code::in_deselect:
	{
		// RC-S620/S: Mode 6 only, strictly 3B [0x44][0x01][Tg] -> 4B [D5][45][01][Status]
		if (m_mode.load() != operating_mode::initiator || payload.size() != 3 || payload[1] != 0x01)
		{
			build_error_response(out);
			break;
		}
		const auto init_state = m_initiator_state.load();
		if (payload[2] != 0x01 || init_state == initiator_target_state::released)
		{
			m_last_error.release(static_cast<u8>(status::context_error));
			build_response(out, {res, 0x01, static_cast<u8>(status::context_error)});
			break;
		}
		if (init_state != initiator_target_state::deselected)
		{
			m_initiator_state.release(initiator_target_state::deselected);
		}
		build_response(out, {res, 0x01, static_cast<u8>(status::success)});
		break;
	}
	case command_code::in_select:
	{
		// RC-S620/S: Mode 6 only (returns 7F in Mode 0); any Tg != 0x01 returns 0x27 (context_error)
		if (m_mode.load() != operating_mode::initiator || payload.size() != 2)
		{
			build_error_response(out);
			break;
		}
		const auto init_state = m_initiator_state.load();
		if (payload[1] != 0x01 || init_state == initiator_target_state::released)
		{
			build_status_response(out, res, status::context_error);
			break;
		}
		if (rf_off_now() || init_state == initiator_target_state::card_lost)
		{
			build_status_response(out, res, status::timeout);
			break;
		}
		m_initiator_state.release(initiator_target_state::selected);
		build_response(out, {res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::rf_regulation_test:
	{
		if (payload.size() != 2 || (payload[1] & 0x8D) != 0 || ((payload[1] >> 4) & 0x07) > 3)
		{
			build_error_response(out);
			break;
		}
		out.clear();
		break;
	}
	case command_code::tg_get_data:
	case command_code::tg_set_data:
	case command_code::tg_set_general_bytes:
	{
		// Mode 2/3/4 (ATR/DEP Target) is never active without an external RF Initiator
		build_error_response(out);
		break;
	}
	case command_code::tg_get_target_status:
	{
		// PN533-only command (returns 7F on RC-S620/S)
		if (payload.size() != 1)
		{
			build_error_response(out);
			break;
		}
		build_response(out, {res, 0x00, 0x00});
		break;
	}
	case command_code::tg_get_initiator_command:
	case command_code::tg_response_to_initiator:
	case command_code::tg_set_meta_data:
	case command_code::tg_set_data_secure:
	case command_code::tg_set_meta_data_secure:
	{
		// PN533-only commands (return 7F on RC-S620/S)
		const usz max_len = (command == command_code::tg_get_initiator_command) ? 1 : 263;
		if (payload.size() > max_len || m_mode.load() == operating_mode::initiator)
		{
			build_error_response(out);
			break;
		}
		build_status_response(out, res, status::invalid_state);
		break;
	}
	default:
		return false;
	}
	return true;
}

void nfc_reader::process_request(std::span<const u8> in, std::string_view device_name, std::vector<u8>& card, bool card_tapped)
{
	const std::string_view target_name = device_name.empty() ? pcsc_driver::fake_reader_name : device_name;
	const std::span<const u8> frame = extract_verified_frame(in);
	const bool has_wakeup_edges = is_wakeup_sequence(in);
	const bool wakeup_seq = frame.empty() && has_wakeup_edges;

	{
		std::lock_guard lock(m_buffer_mutex);
		if (m_power_down_awaiting_wakeup || m_pending_power_down_task_id != 0)
		{
			// RC-S620/S: a valid command frame wakes PowerDown and emits D5 17 00 (no ACK)
			if (!has_wakeup_edges || (m_power_down_wakeup_flags & 0x10) == 0)
			{
				// RC-S620/S §8.2.3: While in Soft PowerDown, ignore UART frames and disabled wakeup edges
				return;
			}
			const bool woke_by_frame = !frame.empty();
			if (m_power_down_awaiting_wakeup)
			{
				append_deferred_power_down_response_locked();
				clear_power_down_tracking_locked();
			}
			else
			{
				m_power_down_wakeup_seen = true;
			}
			if (woke_by_frame)
			{
				return;
			}
		}
	}

	if (frame.empty())
	{
		// RC-S620/S §1.1.1 / §8.2.3: Trigger initial PC/SC device open and/or release PowerDown sleep on UART wakeup (>= 5 rising edges)
		if (wakeup_seq)
		{
			if (target_name == pcsc_driver::fake_reader_name)
			{
				if (m_pcsc_mode.load())
				{
					switch_to_fake_mode();
				}
			}
			else
			{
				request_pcsc_device(target_name, true);
			}
		}
		return;
	}

	// In case NACK is received, the pending response should be retransmitted.
	// So only clear the pending response buffer when a new legitimate request or ACK is received.
	if (std::equal(nack_frame.begin(), nack_frame.end(), frame.begin()))
	{
		std::lock_guard lock(m_buffer_mutex);
		if (m_response_offset < m_tx_buffer.size())
		{
			m_tx_read_pos = m_response_offset; // Only retransmit the actual response; do not retransmit ACK
		}
		else
		{
			reset_tx_buffer_locked();
		}
		return;
	}

	// Host ACK confirms pending deferred Reset (0x18 per RC-S620/S §8.2.5) or aborts any in-flight command
	// (RC-S620/S §3.2.2 / PN533 UM0801-03 §7.1.2.1-§7.1.2.2)
	if (std::equal(ack_frame.begin(), ack_frame.end(), frame.begin()))
	{
		bool aborted_activation = false;
		bool response_was_pending = false;
		bool pending_reset = false;
		u64 ack_seq = 0;
		{
			std::lock_guard lock(m_buffer_mutex);
			response_was_pending = (m_response_offset != no_response_offset);
			const u64 current_seq = m_task_seq.observe();
			if (response_was_pending && (m_pending_ack_seq != 0) && (m_pending_ack_seq == current_seq))
			{
				pending_reset = m_pending_reset_ack;
			}
			clear_pending_ack_locked();

			if (!response_was_pending)
			{
				aborted_activation = mark_inflight_aborted_locked();
			}
			clear_power_down_tracking_locked();
			ack_seq = ++m_task_seq;
			reset_tx_buffer_locked();
		}

		const auto pcsc = aborted_activation ? get_pcsc() : nullptr;
		if (aborted_activation && pcsc)
		{
			pcsc->abort_active_wait();
		}

		if (pending_reset)
		{
			if (!m_pcsc_mode.load())
			{
				std::lock_guard exec_lock(m_exec_mutex);
				apply_reset_state();
			}
			else
			{
				bool handled_inline = false;
				{
					std::unique_lock exec_lock(m_exec_mutex, std::try_to_lock);
					if (exec_lock.owns_lock())
					{
						std::lock_guard task_lock(m_task_mutex);
						if (m_task_queue.empty())
						{
							handled_inline = true;
						}
					}
					if (handled_inline)
					{
						apply_reset_state();
					}
				}
				if (!handled_inline)
				{
					std::lock_guard lifecycle_lock(m_worker_lifecycle_mutex);
					ensure_worker_started_locked();
					std::lock_guard task_lock(m_task_mutex);
					m_task_queue.push_back({ack_seq, {}, worker_task_kind::apply_reset});
					m_task_cv.notify_one();
				}
			}
		}
		else if (!response_was_pending && m_pcsc_mode.load())
		{
			std::lock_guard task_lock(m_task_mutex);
			prune_superseded_tasks_locked();
		}
		return;
	}

	// RC-S620/S: LEN=1 (TFI-only) replays only GetFirmwareVersion (0x02) or GetGeneralStatus (0x04);
	// both ignore trailing bytes, so a fixed 1-byte command frame suffices.
	std::array<u8, sizeof(frame_header) + 1 + sizeof(frame_footer)> len1_replay_buf{};
	bool replayed_len1 = false;
	std::span<const u8> exec_frame = frame;
	{
		const auto hdr_info = parse_frame_header_info(frame);
		if (hdr_info.hdr_len == 1 && hdr_info.tfi == frame_identifier::to_device)
		{
			u8 replay_cmd = 0;
			{
				std::lock_guard lock(m_buffer_mutex);
				replay_cmd = m_last_replayable_cmd;
			}
			if (replay_cmd != 0)
			{
				constexpr u8 tfi = static_cast<u8>(frame_identifier::to_device);
				len1_replay_buf = {
					start_code[0], start_code[1], 0x02, 0xFE, tfi, replay_cmd,
					static_cast<u8>(0u - (tfi + replay_cmd))
				};
				exec_frame = len1_replay_buf;
				replayed_len1 = true;
			}
		}
	}

	if (!is_valid_host_command_frame(exec_frame))
	{
		bool aborted_activation = false;
		{
			std::lock_guard sw_lock(m_sw_state_mutex);
			build_error_response(m_sw_response);
			aborted_activation = commit_sync_response(m_sw_response);
		}
		if (aborted_activation)
		{
			if (const auto pcsc = get_pcsc())
			{
				pcsc->abort_active_wait();
			}
		}
		return;
	}

	const std::span<const u8> payload = extract_frame_payload(exec_frame);
	if (!replayed_len1)
	{
		// Other commands clear the replay slot so a subsequent LEN=1 frame returns 7F.
		const u8 next_replay = (!payload.empty() &&
			(payload[0] == static_cast<u8>(command_code::get_firmware_version) ||
			 payload[0] == static_cast<u8>(command_code::get_general_status)))
			? payload[0]
			: u8{0};
		std::lock_guard lock(m_buffer_mutex);
		m_last_replayable_cmd = next_replay;
	}

	if (target_name == pcsc_driver::fake_reader_name)
	{
		if (m_pcsc_mode.load())
		{
			switch_to_fake_mode();
		}

		std::lock_guard exec_lock(m_exec_mutex);

		const bool is_valid_power_down = is_valid_power_down_payload(payload);

		const bool pending_reset = execute_command(exec_frame, card, card_tapped);
		const std::optional<u8> power_down_wakeup =
			(is_valid_power_down && m_exec_response.empty()) ? std::optional<u8>(payload[1]) : std::nullopt;
		commit_sync_response(m_exec_response, pending_reset, power_down_wakeup);
		return;
	}

	request_pcsc_device(target_name, false);

	const bool sw_candidate = payload.empty() || payload.size() > max_host_payload_size || is_sw_fast_path_command(payload[0]);

	// Fast path: execute pure software/register/reset-arm/target-SW/idle InSelect commands under m_sw_state_mutex
	// without acquiring or stalling behind blocking PC/SC RF I/O (m_exec_mutex).
	if (sw_candidate && !(m_pcsc_active.load() && m_device_switch_pending.load()))
	{
		const auto pcsc = get_pcsc();
		const bool is_pcsc = pcsc && pcsc->is_open();

		std::lock_guard sw_lock(m_sw_state_mutex);
		bool pending_reset = false;
		if (try_execute_sw_command_locked(payload, is_pcsc, pcsc, m_sw_response, pending_reset, true))
		{
			if (commit_sync_response(m_sw_response, pending_reset) && pcsc)
			{
				pcsc->abort_active_wait();
			}
			if (m_device_switch_pending.load() &&
				m_worker_running.load())
			{
				std::lock_guard task_lock(m_task_mutex);
				m_task_cv.notify_one();
			}
			return;
		}
	}

	// Real hardware PC/SC reader queue path:
	// 1. Immediately acknowledge the verified frame to the host (host will read ACK first without delay)
	// 2. Asynchronously open/switch the configured PC/SC reader and execute the command on the worker thread
	const u8 cmd = payload.empty() ? 0 : payload[0];
	const bool is_valid_power_down = is_valid_power_down_payload(payload);
	// Allocate task_id while holding m_buffer_mutex so superseded checks cannot race with buffer reset
	bool aborted_activation = false;
	u64 task_id = 0;
	{
		std::lock_guard lock(m_buffer_mutex);
		clear_power_down_tracking_locked();
		aborted_activation = mark_inflight_aborted_locked();
		task_id = ++m_task_seq;
		clear_pending_ack_locked(); // Discard unacknowledged Reset if another command arrives first
		m_pending_worker_task_id = task_id;
		m_pending_activation_id = is_activation_command(cmd) ? task_id : 0;
		if (is_valid_power_down)
		{
			m_pending_power_down_task_id = task_id;
			m_power_down_wakeup_flags = payload[1];
		}
		reset_tx_buffer_locked();
		append_ack_to_tx();
	}
	if (aborted_activation)
	{
		if (const auto pcsc = get_pcsc())
		{
			pcsc->abort_active_wait();
		}
	}
	{
		std::lock_guard lifecycle_lock(m_worker_lifecycle_mutex);
		ensure_worker_started_locked();
		std::lock_guard lock(m_task_mutex);
		m_task_queue.push_back({task_id, alloc_task_frame_locked(exec_frame), worker_task_kind::command});
		prune_superseded_tasks_locked();
		m_task_cv.notify_one();
	}
}

bool nfc_reader::execute_command(std::span<const u8> frame, std::vector<u8>& card, bool card_tapped)
{
	m_exec_response.clear();

	const auto pcsc = get_pcsc();
	const bool is_pcsc = pcsc && pcsc->is_open();

	if (!m_pcsc_mode.load() && !is_pcsc)
	{
		if (card_tapped)
		{
			ensure_card_initialized(card);
		}
		else
		{
			reset_target_state();
		}
	}

	const std::span<const u8> payload = extract_frame_payload(frame);
	const bool check_rf_reg_sync = (payload.size() >= 4 &&
		static_cast<command_code>(payload[0]) == command_code::write_register &&
		has_write_reg_addr_in_range(payload, 0x6304, 0x6304));
	const bool check_rf_retry_sync = is_pcsc && (payload.size() == 3 &&
		static_cast<command_code>(payload[0]) == command_code::rf_configuration &&
		payload[1] == 0x04);

	u8 max_rty_com = 0;
	u8 max_passive_retries = 0xFF;
	bool sync_rf_off = false;
	bool sync_rf_on = false;
	std::optional<bool> sync_rf_retries;
	bool sw_handled = false;
	bool sw_pending_reset = false;
	{
		std::lock_guard sw_lock(m_sw_state_mutex);
		const u8 old_r04 = check_rf_reg_sync ? read_register_value(0x6304) : 0;
		const bool old_retries = check_rf_retry_sync ? (m_max_rty_com != 0) : false;
		sw_handled = try_execute_sw_command_locked(payload, is_pcsc, pcsc, m_exec_response, sw_pending_reset, false);
		if (sw_handled)
		{
			if (check_rf_reg_sync)
			{
				const u8 new_r04 = read_register_value(0x6304);
				sync_rf_off = ((old_r04 & 0x03) != 0) && ((new_r04 & 0x03) == 0);
				sync_rf_on = ((old_r04 & 0x03) == 0) && ((new_r04 & 0x03) != 0);
			}
			else if (check_rf_retry_sync)
			{
				const bool new_retries = (m_max_rty_com != 0);
				if (new_retries != old_retries)
				{
					sync_rf_retries = new_retries;
				}
			}
			else
			{
				return sw_pending_reset;
			}
		}
		else
		{
			max_rty_com = m_max_rty_com;
			max_passive_retries = m_max_passive_retries;
			// RC-S620/S §5.2.2: Any packet received while in Mode 1 cancels TgInitTarget and returns to Mode 0
			if (m_mode.load() == operating_mode::target_init)
			{
				m_mode.release(operating_mode::idle);
			}
		}
	}

	const auto activation_abort_token = [&]() noexcept -> pcsc_driver::abort_token
	{
		return is_pcsc ? pcsc_driver::abort_token{&m_aborted_activation_id, m_active_exec_task_id.load()}
		               : pcsc_driver::abort_token{};
	};
	const auto ensure_rf_active = [&]()
	{
		if ((m_ciu_txcontrol.load() & 0x03) != 0x03)
		{
			std::lock_guard sw_lock(m_sw_state_mutex);
			const u8 r04 = read_register_value(0x6304);
			if ((r04 & 0x03) != 0x03)
			{
				write_register_value(0x6304, static_cast<u8>(r04 | 0x03));
			}
		}
		if (is_pcsc && pcsc->is_rf_field_off())
		{
			// PN533 UM0801-03 §3.1.2.7: Activation commands automatically clear logical RF-OFF (and recover hardware RF-OFF if set)
			pcsc->set_rf_field(true);
		}
	};

	if (sw_handled)
	{
		if (sync_rf_off)
		{
			// RC-S620/S: clearing CIU_TxControl (0x6304) RF bits powers down RF/card while preserving operating Mode and NbTg
			clear_target_session();
			if (is_pcsc)
			{
				pcsc->unpower_card();
			}
		}
		else if (sync_rf_on)
		{
			ensure_rf_active();
		}
		else if (sync_rf_retries.has_value() && is_pcsc)
		{
			pcsc->set_rf_retries(*sync_rf_retries);
		}
		return sw_pending_reset;
	}

	const auto command = static_cast<command_code>(payload[0]);
	const u8 res = response_code(command);

	const auto is_rf_field_off = [&]() noexcept -> bool
	{
		return is_rf_field_off_state(is_pcsc, pcsc);
	};
	const auto is_active_pcsc_target_present = [&]() -> bool
	{
		return !m_exec_card_info.uid.empty()
			? pcsc->verify_active_target_uid(m_exec_card_info.uid)
			: pcsc->get_card_status(true).present;
	};
	const auto retry_exchange = [&](auto&& fn) -> bool
	{
		// PN533 UM0801-03 §8.4.1/§8.4.8/§8.4.9: MaxRtyCOM retries (capped at 3) for retryable RF errors while the same target remains present
		const u8 max_extra_retries = std::min<u8>(max_rty_com, 3);
		for (u8 attempt = 0; attempt <= max_extra_retries; ++attempt)
		{
			bool retryable = true;
			if (fn(retryable))
			{
				return true;
			}
			if (!retryable || attempt == max_extra_retries || !is_active_pcsc_target_present())
			{
				break;
			}
		}
		return false;
	};
	const auto send_passthru_response = [&](bool ok)
	{
		if (ok)
		{
			const std::array<u8, 2> prefix{res, static_cast<u8>(status::success)};
			// RC-S620/S: 0x42/0xA0 passthrough responses cap card payload at 255B (258B EXT body)
			const usz resp_len = (command == command_code::in_communicate_thru || command == command_code::communicate_thru_ex)
				? std::min<usz>(m_exec_response.size(), 255)
				: m_exec_response.size();
			build_prefixed_response(prefix, std::span<const u8>(m_exec_response.data(), resp_len));
		}
		else
		{
			build_status_response(res, status::timeout);
		}
	};
	const auto finish_part3_fail = [&]()
	{
		if (is_pcsc && (pcsc->consume_session_uid_changed() || !pcsc->get_card_status(false).present))
		{
			finish_target_timeout(res, pcsc);
		}
		else
		{
			reset_pcsc_session(pcsc);
			build_status_response(res, status::timeout);
		}
	};
	const auto send_part3_raw = [&](std::span<const u8> raw_out, bool allow_retries = true)
	{
		const bool ok = allow_retries
			? retry_exchange([&](bool& retryable) { return pcsc->part3_pass_thru(raw_out, m_exec_response, &retryable); })
			: pcsc->part3_pass_thru(raw_out, m_exec_response);
		if (ok)
		{
			send_passthru_response(true);
		}
		else
		{
			finish_part3_fail();
		}
	};
	const auto finish_felica_response = [&](bool ok)
	{
		if (ok)
		{
			send_passthru_response(true);
		}
		else if (is_pcsc && !pcsc->get_card_status(false).present)
		{
			finish_target_timeout(res, pcsc);
		}
		else
		{
			build_status_response(res, status::timeout);
		}
	};
	const auto send_felica_passthru = [&](std::span<const u8> raw_out)
	{
		finish_felica_response(retry_exchange([&](bool& retryable)
		{
			return pcsc->felica_pass_thru(raw_out, m_exec_response, &retryable);
		}));
	};
	const auto read_pcsc_mifare_to_resp = [&](u8 block) -> bool
	{
		m_exec_response.resize(2 + mifare_block_size);
		if (!pcsc->mifare_read_block(block, std::span<u8, mifare_block_size>(m_exec_response.data() + 2, mifare_block_size)))
		{
			return false;
		}
		m_exec_response[0] = res;
		m_exec_response[1] = static_cast<u8>(status::success);
		build_response(m_exec_response);
		return true;
	};
	const auto is_pcsc_target_lost = [&]() -> bool
	{
		return pcsc->consume_session_uid_changed() || !pcsc->get_card_status(false).present || !pcsc->is_card_present();
	};
	const auto exec_pcsc_mifare_write = [&](u8 block, std::span<const u8> write_bytes, bool is_ul, bool* out_reader_unsupported = nullptr, bool fallback_comp_write = false) -> bool
	{
		if (!is_ul && get_mifare_block_info(block).is_trailer)
		{
			m_cached_trailer_sector = -1;
		}
		bool unsupported = false;
		bool* unsupported_ptr = out_reader_unsupported ? out_reader_unsupported : (fallback_comp_write ? &unsupported : nullptr);
		bool ok = pcsc->mifare_write(block, write_bytes, unsupported_ptr);
		if (!ok && fallback_comp_write && is_ul && unsupported_ptr && *unsupported_ptr)
		{
			ok = pcsc->ultralight_comp_write(block, write_bytes);
		}
		if (!ok)
		{
			return false;
		}
		if (!is_ul && block == 0 &&
			(m_exec_card_info.uid.size() == 4 || m_exec_card_info.uid.size() == 7) &&
			write_bytes.size() >= m_exec_card_info.uid.size())
		{
			// Keep session UID in sync after writable Block 0 updates
			std::memcpy(m_exec_card_info.uid.data(), write_bytes.data(), m_exec_card_info.uid.size());
		}
		if (!is_ul && m_transfer_buffer_valid && block == m_transfer_src_block)
		{
			// Direct WRITE updated the card block without touching the PICC transfer buffer;
			// clear m_transfer_op so a following Transfer writes m_transfer_buffer instead of re-applying delta
			m_transfer_op = 0;
			m_transfer_operand = 0;
		}
		return true;
	};
	const auto prepare_raw_rf_exchange = [&](std::span<const u8> data_out, bool allow_retries) -> bool
	{
		// Empty DataOut while RF off leaves 6304=80; on non-FeliCa, 1st call returns 0x02 (0x01 on 0x42 when MaxRtyCOM > 0) and 2nd returns 0x01
		if (data_out.empty())
		{
			const bool emit_crc_err = is_rf_field_off() && std::exchange(m_rfoff_42_len1_pending, false);
			const status empty_st = emit_crc_err
				? map_retried_error(status::crc_error, allow_retries && max_rty_com != 0)
				: status::timeout;
			build_status_response(res, empty_st);
			return false;
		}
		m_rfoff_42_len1_pending = false;
		if (is_rf_field_off())
		{
			reset_card_session();
			// RC-S620/S auto-enables RF (6304: 80->83), times out (0x01) on the first call, and succeeds on the next.
			// Return 0x01 explicitly because PC/SC settles RF activation synchronously inside set_rf_field(true).
			ensure_rf_active();
			build_status_response(res, status::timeout);
			return false;
		}
		return true;
	};

	const auto exec_raw_rf_exchange = [&](std::span<const u8> data_out, bool allow_retries, bool timeout_zero)
	{
		const auto init_state = m_initiator_state.load();
		const u8 tg1_type = m_tg1_type.load();
		// RC-S620/S: FeliCa 0x42/0xA0 stay usable after InDeselect and InRelease (Mode=6, NbTg=0);
		// non-FeliCa targets (MIFARE Classic / Ultralight / NTAG) require an activated, selected target.
		if (tg1_type != 0x10 && (init_state == initiator_target_state::released ||
			                     init_state == initiator_target_state::card_lost ||
			                     init_state == initiator_target_state::deselected))
		{
			build_status_response(res, status::timeout);
			return;
		}

		if (is_pcsc)
		{
			const auto card_info = pcsc->get_card_status(false);
			if (!card_info.present)
			{
				build_status_response(res, status::timeout);
				return;
			}

			if (timeout_zero)
			{
				if (card_info.is_felica && tg1_type == 0x10)
				{
					// RC-S620/S §8.2.11: FeliCa Timeout == 0x0000 still transmits DataOut without awaiting reply and returns 0x01
					pcsc->felica_pass_thru(data_out, m_exec_response);
					finish_felica_response(false);
				}
				else
				{
					// RC-S620/S: non-FeliCa Timeout == 0x0000 returns 0x01 while preserving Crypto1 / card state
					build_status_response(res, status::timeout);
				}
				return;
			}

			const bool rty_enabled = allow_retries && (max_rty_com != 0);
			const bool is_ul = card_info.is_ultralight();
			if (is_ul && m_ul_pending_comp_write.has_value())
			{
				// RC-S620/S: Phase 2 of two-phase 0x42/0xA0 COMP_WRITE (0xA0 <pg> -> 0x02, then <16B> -> 0x02)
				const u8 cw_page = *std::exchange(m_ul_pending_comp_write, std::nullopt);
				if (m_ul_card_halted)
				{
					build_status_response(res, status::timeout);
				}
				else if (data_out.size() != 16)
				{
					fail_ul_halted(res, status::timeout);
				}
				else
				{
					if (!exec_pcsc_mifare_write(cw_page, data_out, true, nullptr, true))
					{
						fail_ul_halted(res, map_retried_error(status::crc_error, rty_enabled));
					}
					else
					{
						build_status_response(res, status::crc_error);
					}
				}
			}
			else if (is_ul && m_ul_card_halted)
			{
				build_status_response(res, status::timeout);
			}
			else if (is_ul && data_out[0] == static_cast<u8>(mifare_cmd::write_16_bytes))
			{
				bool p1_got_nak = false;
				const bool p1_ok = (data_out.size() == 2) && !rty_enabled && pcsc->ultralight_comp_write_check(data_out[1], &p1_got_nak);
				begin_ul_comp_write(res, data_out, rty_enabled, p1_ok, p1_got_nak);
			}
			else if (card_info.is_mifare && !is_ul &&
			         (is_mifare_classic_raw_2b_crc_cmd(data_out) ||
			          (data_out.size() == 2 && is_mifare_auth_op(data_out[0]))))
			{
				// RC-S620/S: MIFARE Classic 0x42/0xA0 2B frames (0xA0/0xA2/0xC2/0xB0/0x1A/0x99 -> 0x02;
				// 0x60/0x61 -> 0x03 parity_error if authenticated, 0x02 crc_error if unauthenticated; 0x42 times out to 0x01 when MaxRtyCOM > 0).
				const bool was_authed = (m_authenticated_sector >= 0);
				const bool is_auth_2b = is_mifare_auth_op(data_out[0]);
				reset_pcsc_session(pcsc);
				build_status_response(res, map_retried_error((is_auth_2b && was_authed) ? status::parity_error : status::crc_error, rty_enabled));
			}
			else if (card_info.is_mifare && !is_ul &&
					 (m_authenticated_sector < 0 || is_mifare_auth_op(data_out[0]) ||
					  data_out[0] == static_cast<u8>(mifare_cmd::write_4_bytes) ||
					  data_out[0] == static_cast<u8>(mifare_cmd::write_16_bytes) ||
					  is_mifare_value_op(data_out[0])))
			{
				const bool is_crc_err_2b_read = (data_out.size() == 2 && data_out[0] == static_cast<u8>(mifare_cmd::read_16_bytes));
				reset_pcsc_session(pcsc);
				// RC-S620/S: unauth 2B 0x30 returns 0x02 (0x01 on 0x42 when MaxRtyCOM > 0)
				build_status_response(res, map_retried_error(is_crc_err_2b_read ? status::crc_error : status::timeout, rty_enabled));
			}
			else if (card_info.is_felica)
			{
				// PN533 UM0801-03 §8.4.9: InCommunicateThru uses the baud rate and modulation initialized by a prior target activation
				if (tg1_type != 0x10)
				{
					build_status_response(res, status::timeout);
				}
				else if (allow_retries)
				{
					send_felica_passthru(data_out);
				}
				else
				{
					// RC-S620/S §8.2.11: CommunicateThruEX executes a single RF transaction (not governed by PN533 MaxRtyCOM)
					finish_felica_response(pcsc->felica_pass_thru(data_out, m_exec_response));
				}
			}
			else if (!pcsc->is_identiv() && card_info.is_iso14443_4)
			{
				send_passthru_response(pcsc->tcl_pass_thru(data_out, m_exec_response));
			}
			else if (card_info.is_mifare)
			{
				const u8 cmd = data_out[0];
				const bool can_read = (cmd == static_cast<u8>(mifare_cmd::read_16_bytes) && data_out.size() == 2);
				const bool can_write = (is_ul && cmd == static_cast<u8>(mifare_cmd::write_4_bytes) && data_out.size() == 6);
				if (!can_read && !can_write)
				{
					if (is_ul)
					{
						bool got_nak = false;
						const bool ok = allow_retries
							? retry_exchange([&](bool& retryable) { return pcsc->part3_pass_thru(data_out, m_exec_response, &retryable, &got_nak); })
							: pcsc->part3_pass_thru(data_out, m_exec_response, nullptr, &got_nak);
						if (ok)
						{
							send_passthru_response(true);
						}
						else if (is_pcsc_target_lost())
						{
							finish_target_timeout(res, pcsc);
						}
						else
						{
							// RC-S620/S: 4-bit NAK yields 0x02 (0x01 on 0x42 when MaxRtyCOM > 0) and halts card; silent timeout yields 0x01
							fail_ul_halted(res, map_retried_error(got_nak ? status::crc_error : status::timeout, rty_enabled));
						}
					}
					else
					{
						send_part3_raw(data_out, allow_retries);
					}
				}
				else if (!is_ul && get_mifare_block_info(data_out[1]).sector != m_authenticated_sector)
				{
					reset_pcsc_session(pcsc);
					// RC-S620/S: cross-sector 2B 0x30 read via 0x42/0xA0 returns 0x02 (0x01 on 0x42 when MaxRtyCOM > 0)
					build_status_response(res, map_retried_error(status::crc_error, rty_enabled));
				}
				else
				{
					bool rw_unsupported = false;
					const bool ok = can_read
						? read_pcsc_mifare_to_resp(data_out[1])
						: exec_pcsc_mifare_write(data_out[1], data_out.subspan(2), is_ul, &rw_unsupported);
					if (ok)
					{
						if (can_write)
						{
							// RC-S620/S: UL 0x42/0xA0 0xA2 success receives a 4-bit ACK (no CRC) -> 0x02 without retry even when MaxRtyCOM > 0
							build_status_response(res, status::crc_error);
						}
					}
					else if (is_ul && ((can_read && !pcsc->is_identiv()) || (can_write && rw_unsupported)) && pcsc->part3_pass_thru(data_out, m_exec_response))
					{
						if (can_write)
						{
							build_status_response(res, status::crc_error);
						}
						else
						{
							send_passthru_response(true);
						}
					}
					else if (is_ul)
					{
						if (is_pcsc_target_lost())
						{
							finish_target_timeout(res, pcsc);
						}
						else
						{
							// RC-S620/S: UL 0x42/0xA0 0x30 OOR and 0xA2 UID/locked/OOR return 0x02 (0x01 on 0x42 when MaxRtyCOM > 0) and halt card
							fail_ul_halted(res, map_retried_error(status::crc_error, rty_enabled));
						}
					}
					else
					{
						finish_part3_fail();
					}
				}
			}
			else
			{
				send_part3_raw(data_out, allow_retries);
			}
			return;
		}

		if (timeout_zero)
		{
			build_status_response(res, status::timeout);
			return;
		}

		const auto card_t = get_card_type(card);
		if (card_t == card_type::mifare_ultralight)
		{
			handle_ultralight_exchange(res, data_out, card, false, allow_retries && max_rty_com != 0);
		}
		else if (card_t == card_type::mifare_classic)
		{
			handle_fake_classic_exchange(res, data_out, true, card, allow_retries && max_rty_com != 0);
		}
		else
		{
			build_status_response(res, status::timeout);
		}
	};

	switch (command)
	{
	case command_code::diagnose:
	{
		if (payload.size() == 3 && payload[1] == 0x04)
		{
			// RC-S620/S: NumTst 0x04 polls 212k/424k FeliCa in Mode 0 (00=found, 80=not found) without updating m_last_error; Mode 6 returns 7F
			if (m_mode.load() != operating_mode::idle || (payload[2] != 0x01 && payload[2] != 0x02))
			{
				build_response();
			}
			else
			{
				// RC-S620/S: NumTst 0x04 enables RF (6304: 80->83) to poll 212k/424k FeliCa and leaves RF ON
				ensure_rf_active();
				const bool felica_present = is_pcsc && pcsc->get_card_status(false).is_felica;
				build_response({res, static_cast<u8>(felica_present ? 0x00 : 0x80)});
			}
			break;
		}
		// RC-S620/S: NumTst 0x06 returns 7F in Mode 0, D5 01 02 on active T=CL targets, and D5 01 27 otherwise (preserves m_last_error)
		if (m_mode.load() != operating_mode::initiator)
		{
			build_response();
		}
		else if (is_pcsc && m_initiator_state.load() != initiator_target_state::released &&
		         is_tcl_active(pcsc->get_card_status(false)))
		{
			build_response({res, static_cast<u8>(status::crc_error)});
		}
		else
		{
			build_response({res, static_cast<u8>(status::context_error)});
		}
		break;
	}
	case command_code::get_general_status:
	{
		// Only reachable here when PC/SC target is active/selected with RF ON (verifies live card + UID before snapshotting)
		const auto info = is_active_pcsc_target_present() ? pcsc->get_card_status(false) : pcsc_driver::card_status{};
		const u8 last_err = m_last_error.exchange(0x00);
		std::lock_guard sw_lock(m_sw_state_mutex);
		bool has_target = (m_initiator_state.load() != initiator_target_state::released);
		u8 br_rx = m_tg1_br.load();
		u8 br_tx = br_rx;
		u8 type = m_tg1_type.load();

		if (has_target && info.present)
		{
			const u8 card_type_code = info.is_felica ? 0x10 : 0x00;
			if (type != card_type_code)
			{
				type = card_type_code;
				br_rx = info.is_felica ? ((info.felica_speed == 2) ? 0x02 : 0x01) : 0x00;
				br_tx = br_rx;
				m_tg1_br.release(br_rx);
				m_tg1_type.release(type);
			}
		}
		else
		{
			has_target = false;
		}

		build_general_status_response(m_exec_response, res, last_err, has_target, br_rx, br_tx, type);
		break;
	}
	case command_code::power_down:
	{
		// RC-S620/S §8.2.3 PowerDown (0x16): soft power-down disables RF (SCARD_UNPOWER_CARD in PC/SC mode)
		// and defers D5 17 00 until an enabled WakeUpEnable trigger fires
		// RC-S620/S: WakeUpEnable accepts mask 0x1B (bits 4, 3, 1, 0)
		if (payload.size() != 2 || (payload[1] & ~0x1B) != 0)
		{
			build_response();
			break;
		}

		reset_card_session();
		{
			std::lock_guard sw_lock(m_sw_state_mutex);
			clear_rf_field_reg_locked();
		}
		if (is_pcsc)
		{
			pcsc->set_rf_field(false);
		}
		m_exec_response.clear();
		break;
	}
	case command_code::rf_configuration:
	{
		// CfgItem 0x01 falls through here in both Fake and PC/SC modes for shared RF/session handling
		// RC-S620/S: reserved bits in CfgItem 0x01 are accepted (only length == 3 is checked)
		if (payload.size() != 3 || payload[1] != 0x01)
		{
			build_response();
			break;
		}

		const u8 rf_field = payload[2];
		{
			std::lock_guard sw_lock(m_sw_state_mutex);
			apply_rf_field_registers_locked(rf_field);
		}

		if ((rf_field & 0x01) == 0)
		{
			// RC-S620/S: CfgItem 0x01 0x00 clears target state (NbTg=0) and powers down card/RF
			// while retaining operating Mode (0x06) and last RF protocol (m_tg1_type) for subsequent 0x42/0xA0.
			clear_target_session();
			m_rfoff_42_len1_pending = (m_tg1_type.load() != 0x10);
			release_target_preserving_type(pcsc, is_pcsc);
		}
		else
		{
			ensure_rf_active();
		}

		build_response({res});
		break;
	}
	case command_code::in_quartet_byte_exchange:
	{
		// PN533-only command (returns 7F on RC-S620/S)
		// PN533 UM0801-03 §8.4.10 InQuartetByteExchange (0x38): HW quartet/RFA exchange unimplemented -> timeout
		if (payload.size() < 3)
		{
			build_response();
			break;
		}

		const u8 qtype = payload[2];
		if (qtype != 0x01 && qtype != 0x02 && qtype != 0x04 &&
			qtype != 0x11 && qtype != 0x12 && qtype != 0x14)
		{
			build_response();
			break;
		}

		if (payload[1] != 0x01 || m_initiator_state.load() == initiator_target_state::released)
		{
			build_status_response(res, status::context_error);
			break;
		}

		build_status_response(res, status::timeout);
		break;
	}
	case command_code::in_data_exchange:
	{
		// RC-S620/S: returns 7F in Mode 0 (requires Mode 6)
		if (m_mode.load() != operating_mode::initiator || payload.size() < 2) // Max 264B (262B DataOut) is enforced at frame dispatch
		{
			build_response();
			break;
		}

		// RC-S620/S: validates Tg bits 7 and 5; MI bit 0x41 returns 7F (2B) or 0x13 (>2B) on MIFARE Classic,
		// and all FeliCa 0x40 requests (including 0x40 0x01 / 0x40 0x41) return 7F.
		const auto init_state = m_initiator_state.load();
		if ((payload[1] & 0xBF) != 0x01 || init_state == initiator_target_state::released)
		{
			build_status_response(res, status::context_error);
			break;
		}
		if (is_rf_field_off())
		{
			// RC-S620/S: InDataExchange (0x40) with RF off does not enable RF and returns 0x27 (context_error)
			reset_card_session();
			build_status_response(res, status::context_error);
			break;
		}
		if (m_tg1_type.load() == 0x10)
		{
			// RC-S620/S: InDataExchange (0x40) does not support FeliCa (all payloads return 7F; PN533 allows passthrough)
			build_response();
			break;
		}
		bool type_a_mi_replay_read = false;
		if ((payload[1] & 0x40) != 0)
		{
			const pcsc_driver::card_status mi_info = is_pcsc ? pcsc->get_card_status(false) : pcsc_driver::card_status{};
			const bool is_tcl_mi = is_pcsc && is_tcl_active(mi_info);
			const auto fake_type = is_pcsc ? card_type::unknown : get_card_type(card);
			const bool is_layer3_replay = is_pcsc
				? (mi_info.is_mifare && !is_tcl_mi)
				: (fake_type == card_type::mifare_ultralight || fake_type == card_type::mifare_classic);
			if (is_tcl_mi)
			{
				// RC-S620/S: on active T=CL targets, empty DataOut (0x40 0x41) returns 0x10 without dropping session;
				// non-empty 0x40 0x41 <apdu> forwards normally.
				if (payload.size() == 2)
				{
					build_status_response(res, status::sdd_length_exceeded);
					break;
				}
			}
			else if (is_layer3_replay)
			{
				// RC-S620/S: on Type A Layer 3 / MIFARE targets (Classic, UL, dual-interface with RATS=0), 0x40 0x41
				// returns 7F before any read, replays the last 0x30 read after a prior read, and forwards 0x40 0x41 <data>.
				if (payload.size() == 2)
				{
					if (!m_type_a_has_last_read)
					{
						build_response();
						break;
					}
					type_a_mi_replay_read = true;
				}
			}
			else
			{
				if (payload.size() == 2)
				{
					build_response();
				}
				else
				{
					build_status_response(res, status::format_error);
				}
				break;
			}
		}

		if (is_pcsc)
		{
			const std::span<const u8> data_out = payload.subspan(2);
			pcsc_driver::card_status card_info = pcsc->get_card_status(false);
			if (init_state == initiator_target_state::card_lost && !card_info.present &&
				m_exec_card_info.present && m_exec_card_info.is_mifare &&
				!m_exec_card_info.is_ultralight() && !m_exec_card_info.is_iso14443_4 &&
				validate_mifare_in_data_exchange(data_out) == mifare_frame_check::ok &&
				!is_mifare_auth_op(data_out[0]))
			{
				// After MIFARE Classic card_lost unpower, non-auth data commands stay timed out without cold-connecting a swapped card
				reset_card_session();
				build_status_response(res, status::timeout);
				break;
			}
			u8 tg1_type = (card_info.present && card_info.is_felica) ? m_tg1_type.load() : 0;
			if (!card_info.present ||
				(init_state == initiator_target_state::deselected && !in_data_exchange_verifies_rf_presence(card_info, tg1_type, data_out)))
			{
				// Verify UID matches active target before reconnecting or leaving deselected state to prevent cross-card tearing
				if (is_active_pcsc_target_present())
				{
					card_info = pcsc->get_card_status(false);
					tg1_type = (card_info.present && card_info.is_felica) ? m_tg1_type.load() : 0;
				}
				else
				{
					card_info = {};
				}
			}
			if (!card_info.present)
			{
				finish_target_timeout(res, pcsc);
				break;
			}

			m_initiator_state.release(initiator_target_state::selected);

			const bool tcl_active = is_tcl_active(card_info);
			if (data_out.empty() && !type_a_mi_replay_read)
			{
				if (tcl_active)
				{
					// RC-S620/S: empty DataOut on active T=CL returns 0x10 and preserves the active session
					build_status_response(res, status::sdd_length_exceeded);
				}
				else if (card_info.is_mifare || card_info.is_felica)
				{
					build_response(); // PN533 §8.4.8 (MIFARE) / RC-S620/S (FeliCa unsupported -> 7F)
				}
				else
				{
					// Empty DataOut cannot form a valid Type B RF command
					reset_card_session();
					build_status_response(res, status::timeout);
				}
				break;
			}

			if (card_info.is_felica)
			{
				// RC-S620/S: InDataExchange (0x40) does not support FeliCa (returns 7F; PN533 allows passthrough)
				build_response();
				break;
			}

			if (tcl_active)
			{
				// RC-S620/S: with fAutomaticRATS=1 on ISO 14443-4 / dual-interface cards, forward all payloads as T=CL APDUs
				send_passthru_response(pcsc->tcl_pass_thru(data_out, m_exec_response));
				break;
			}

			if (!card_info.is_mifare)
			{
				if (is_non_native_mifare_auth(data_out))
				{
					reset_card_session();
					build_status_response(res, (card_info.is_iso14443_4 || card_info.is_type_b) ? status::mifare_auth_error : status::timeout);
					break;
				}
				if (data_out.size() == 2 && data_out[0] == static_cast<u8>(mifare_cmd::read_16_bytes))
				{
					reset_card_session();
					build_status_response(res, status::timeout);
					break;
				}
				send_part3_raw(data_out);
				break;
			}

			const u8 cmd = type_a_mi_replay_read ? static_cast<u8>(mifare_cmd::read_16_bytes) : data_out[0];
			const bool is_ul = card_info.is_ultralight();

			const auto handle_pcsc_rw_fail = [&](status classic_err = status::mifare_auth_error, bool halt_target = false) -> bool
			{
				reset_card_session();
				// Skip redundant SCardGetStatusChange(0) when Block 0 UID check or WinSCard already marked card absent/swapped
				if (is_pcsc_target_lost())
				{
					finish_target_timeout(res, pcsc);
					return true;
				}
				if (halt_target)
				{
					if (is_ul)
					{
						m_ul_card_halted = true;
					}
					else
					{
						m_classic_card_halted = true;
					}
				}
				if (!is_ul && classic_err == status::mifare_auth_error)
				{
					clear_type_a_last_read();
				}
				build_status_response(res, is_ul ? status::timeout : classic_err);
				return false;
			};
			const auto is_classic_unauthenticated = [&](u8 block) -> bool
			{
				return !is_ul && card_info.sak_valid &&
				       (m_authenticated_sector != get_mifare_block_info(block).sector || m_authenticated_key == auth_key::none);
			};

			const auto mifare_check = type_a_mi_replay_read ? mifare_frame_check::ok : validate_mifare_in_data_exchange(data_out);
			const bool mifare_len_relaxed = !type_a_mi_replay_read &&
				(cmd == static_cast<u8>(mifare_cmd::read_16_bytes) || is_mifare_value_op(cmd));
			if (mifare_check == mifare_frame_check::invalid_length && !mifare_len_relaxed)
			{
				if (is_ul)
				{
					clear_type_a_last_read();
				}
				build_response(); // PN533 UM0801-03 §8.4.8: Syntax error on malformed MIFARE frame
				break;
			}
			if (mifare_check == mifare_frame_check::unsupported_cmd)
			{
				if (card_info.is_iso14443_4)
				{
					// Dual-interface card (MIFARE + ISO 14443-4 T=CL) receiving a non-MIFARE APDU
					send_passthru_response(pcsc->tcl_pass_thru(data_out, m_exec_response));
				}
				else
				{
					if (is_ul)
					{
						clear_type_a_last_read();
					}
					build_response(); // PN533 UM0801-03 §8.4.8: Unknown MIFARE Cmd -> Syntax error
				}
				break;
			}

			const bool is_auth_cmd = is_mifare_auth_op(cmd);

			if (is_ul && m_ul_card_halted && !is_auth_cmd)
			{
				// RC-S620/S: halted UL rejects non-auth ops with 0x01 (timeout); 12B 0x60/0x61 still clears the replay slot and returns 0x14 below
				build_status_response(res, status::timeout);
				break;
			}

			if (is_ul && (is_auth_cmd || is_mifare_value_op(cmd)))
			{
				// RC-S620/S: on Ultralight EV1, valid 12B Auth A/B (0x60/0x61) returns 0x14 (mifare_auth_error) and clears the 0x40 0x41 replay slot,
				// while value ops (0xC0/0xC1/0xC2/0xB0, any length) return 0x01 (timeout) and retain it; both halt the card.
				if (is_auth_cmd)
				{
					clear_type_a_last_read();
				}
				fail_ul_halted(res, is_auth_cmd ? status::mifare_auth_error : status::timeout);
				break;
			}

			if (!is_ul && m_classic_card_halted)
			{
				// RC-S620/S: halted card rejects auth with 0x14 (clearing the 0x40 0x41 replay slot) and other ops with 0x01 (timeout)
				if (is_auth_cmd)
				{
					clear_type_a_last_read();
				}
				build_status_response(res, is_auth_cmd ? status::mifare_auth_error : status::timeout);
				break;
			}

			if (is_auth_cmd)
			{
				// PN533 UM0801-03 §8.4.8 & MF1S50YYX §10.1.3 Table 16: Validate 4-byte Auth UID (CL1 UID0..UID3 or CL2 UID3..UID6)
				if (!pcsc->check_mifare_auth_uid(data_out.subspan(8)))
				{
					fail_classic_halted(res, status::mifare_auth_error);
					break;
				}

				const u8 block = data_out[1];
				const bool is_key_a = (cmd == static_cast<u8>(mifare_cmd::auth_key_a));
				const std::span<const u8, 6> key(data_out.data() + 2, 6);
				if (pcsc->mifare_authenticate(block, is_key_a, key))
				{
					m_authenticated_sector = get_mifare_block_info(block).sector;
					m_authenticated_key = is_key_a ? auth_key::key_a : auth_key::key_b;
					m_classic_card_halted = false;
					m_cached_trailer_sector = -1;
					build_response({res, static_cast<u8>(status::success)});
				}
				else
				{
					handle_pcsc_rw_fail(status::mifare_auth_error, true);
				}
				break;
			}
			else if (cmd == static_cast<u8>(mifare_cmd::read_16_bytes))
			{
				// RC-S620/S: on MIFARE Layer 3 targets, short 0x30 reuses last read block (or 0x00), trailing bytes are ignored
				const u8 block = resolve_type_a_read_block(data_out, type_a_mi_replay_read);
				if (is_classic_unauthenticated(block))
				{
					// RC-S620/S: unauth/cross-sector/OOR 0x30 read halts card and returns 0x13 (0x01 when MaxRtyCOM > 0)
					fail_classic_halted(res, map_retried_error(status::format_error, max_rty_com != 0));
					break;
				}
				if (read_pcsc_mifare_to_resp(block))
				{
					m_type_a_has_last_read = true;
					m_type_a_last_read_page = block;
				}
				else if (is_ul && !pcsc->is_identiv() && pcsc->part3_pass_thru(std::array<u8, 2>{0x30, block}, m_exec_response))
				{
					m_type_a_has_last_read = true;
					m_type_a_last_read_page = block;
					send_passthru_response(true);
				}
				else if (is_ul)
				{
					reset_card_session();
					if (is_pcsc_target_lost())
					{
						finish_target_timeout(res, pcsc);
					}
					else
					{
						// RC-S620/S: UL 0x30 OOR (>= total_pages) halts the card and returns 0x13 (0x01 when MaxRtyCOM > 0)
						m_ul_card_halted = true;
						build_status_response(res, map_retried_error(status::format_error, max_rty_com != 0));
					}
				}
				else
				{
					// RC-S620/S: access-denied Classic 0x30 read halts card and returns 0x13 (0x01 when MaxRtyCOM > 0)
					handle_pcsc_rw_fail(map_retried_error(status::format_error, max_rty_com != 0), true);
				}
				break;
			}
			else if (cmd == static_cast<u8>(mifare_cmd::write_16_bytes) || cmd == static_cast<u8>(mifare_cmd::write_4_bytes))
			{
				// MIFARE Classic does not support 4-byte WRITE (0xA2) -> timeout (0x01) and halts the card
				if (!is_ul && cmd == static_cast<u8>(mifare_cmd::write_4_bytes))
				{
					fail_classic_halted(res, status::timeout);
					break;
				}

				const u8 block = data_out[1];
				if (is_classic_unauthenticated(block))
				{
					// RC-S620/S: unauth 0xA0 write returns 0x01 (timeout) and halts the card
					fail_classic_halted(res, status::timeout);
					break;
				}
				const std::span<const u8> write_bytes = data_out.subspan(2);
				bool write_unsupported = false;
				const bool is_write_4b = (cmd == static_cast<u8>(mifare_cmd::write_4_bytes));
				bool ok = exec_pcsc_mifare_write(block, write_bytes, is_ul, &write_unsupported, !is_write_4b);
				if (!ok && is_ul && is_write_4b && write_unsupported)
				{
					ok = pcsc->part3_pass_thru(data_out, m_exec_response);
				}
				if (ok)
				{
					build_response({res, static_cast<u8>(status::success)});
				}
				else if (is_ul && is_write_4b && !is_pcsc_target_lost())
				{
					fail_ul_write_a2_reject(res);
				}
				else
				{
					// RC-S620/S: access-denied Classic 0xA0 write returns 0x01 (timeout) and halts the card
					handle_pcsc_rw_fail(status::timeout, true);
				}
				break;
			}
			else
			{
				if (mifare_check != mifare_frame_check::ok)
				{
					// RC-S620/S: malformed Classic value op lengths return D5 41 00 and halt card (next op 0x01)
					fail_classic_value_op(res);
					break;
				}
				const u8 block = data_out[1];
				const auto info = get_mifare_block_info(block);
				if (m_authenticated_sector != info.sector || m_authenticated_key == auth_key::none || block == 0 || info.is_trailer)
				{
					// RC-S620/S: invalid/unauth/Block0/Trailer value ops return D5 41 00 and halt card (next op 0x01)
					fail_classic_value_op(res);
					break;
				}

				const auto read_trailer_access = [&]() -> std::optional<u8>
				{
					if (m_cached_trailer_sector != static_cast<s32>(info.sector))
					{
						std::array<u8, mifare_block_size> trailer{};
						const bool ok = pcsc->mifare_read_block(info.trailer_block, trailer) &&
						                are_sector_access_bits_valid(trailer);
						if (ok)
						{
							std::memcpy(m_cached_trailer_access.data(), trailer.data() + 6, m_cached_trailer_access.size());
							m_cached_trailer_sector = static_cast<s32>(info.sector);
						}
						else
						{
							m_cached_trailer_sector = -1;
						}
						if (!ok)
						{
							return std::nullopt;
						}
					}
					return get_access_bits_bytes(m_cached_trailer_access, info.cond_index).code();
				};
				const auto is_trailer_value_allowed = [&](std::optional<u8> c) -> bool
				{
					return !c.has_value() || is_mifare_data_access_allowed(cmd, *c, m_authenticated_key);
				};

				if (cmd != static_cast<u8>(mifare_cmd::transfer))
				{
					if (!is_trailer_value_allowed(read_trailer_access()))
					{
						fail_classic_value_op(res);
						break;
					}

					std::array<u8, mifare_block_size> blk_data{};
					if (!pcsc->mifare_read_block(block, blk_data))
					{
						handle_pcsc_rw_fail();
						break;
					}

					const auto stage_res = stage_mifare_transfer_buffer(cmd, block, blk_data, data_out);
					finish_mifare_stage_response(res, stage_res, max_rty_com != 0);
					break;
				}

				if (!m_transfer_buffer_valid)
				{
					fail_classic_value_op(res);
					break;
				}
				const auto trailer_c = read_trailer_access();
				if (!is_trailer_value_allowed(trailer_c))
				{
					fail_classic_value_op(res);
					break;
				}

				bool committed = false;
				if (block == m_transfer_src_block &&
					is_mifare_value_op(m_transfer_op) &&
					m_transfer_op != static_cast<u8>(mifare_cmd::transfer))
				{
					// Prefer Inc(0) over Dec(0) for Restore when Increment is allowed, since hardware Dec(0) rejects INT32_MIN
					const bool can_inc = !trailer_c.has_value() || is_mifare_data_access_allowed(static_cast<u8>(mifare_cmd::increment), *trailer_c, m_authenticated_key);
					const bool is_inc = (m_transfer_op == static_cast<u8>(mifare_cmd::increment)) ||
					                    (m_transfer_op == static_cast<u8>(mifare_cmd::restore) && can_inc);
					const s32 op_val = (m_transfer_op == static_cast<u8>(mifare_cmd::restore)) ? 0 : m_transfer_operand;
					s32 cur_val = 0;
					u8 cur_addr = 0;
					if (m_transfer_op == static_cast<u8>(mifare_cmd::restore) && !is_inc &&
						get_value_from_block(m_transfer_buffer, cur_val, cur_addr) && cur_val == min_v<s32>)
					{
						// Restoring INT32_MIN back to its source block is a no-op; avoid reader Dec(0) rejection
						committed = true;
					}
					else
					{
						const auto vres = pcsc->mifare_value_op(is_inc, block, op_val);
						const bool can_sw_write = pcsc->is_identiv() || !trailer_c.has_value() ||
						                          is_mifare_data_access_allowed(static_cast<u8>(mifare_cmd::write_16_bytes), *trailer_c, m_authenticated_key);
						committed = (vres == pcsc_driver::mifare_value_result::success) ||
						            (vres == pcsc_driver::mifare_value_result::unsupported && can_sw_write && pcsc->mifare_write(block, m_transfer_buffer));
					}
				}
				else
				{
					if (!trailer_c.has_value() || is_mifare_data_access_allowed(static_cast<u8>(mifare_cmd::write_16_bytes), *trailer_c, m_authenticated_key))
					{
						committed = pcsc->mifare_write(block, m_transfer_buffer);
					}
					if (!committed)
					{
						// Fallback for e-purse blocks (C=001 or C=110 with Key A where Write=never):
						// skip futile FF D6 (which would HALT the card) and adjust via hardware Inc/Dec if adr matches
						std::array<u8, mifare_block_size> dst_buf{};
						s32 dst_val = 0;
						s32 target_val = 0;
						u8 dst_addr = 0;
						u8 target_addr = 0;
						if (pcsc->mifare_read_block(block, dst_buf) &&
							get_value_from_block(dst_buf, dst_val, dst_addr) &&
							get_value_from_block(m_transfer_buffer, target_val, target_addr) &&
							dst_addr == target_addr)
						{
							const s64 diff = static_cast<s64>(target_val) - static_cast<s64>(dst_val);
							if (diff >= -s64{max_v<s32>} && diff <= s64{max_v<s32>})
							{
								const bool is_inc = (diff > 0);
								const s32 delta = static_cast<s32>(is_inc ? diff : -diff);
								committed = (pcsc->mifare_value_op(is_inc, block, delta) == pcsc_driver::mifare_value_result::success);
							}
						}
					}
				}

				if (committed)
				{
					// Retain transfer buffer content after Transfer per MF1S50YYX §8.6.2.1
					m_transfer_op = static_cast<u8>(mifare_cmd::restore);
					m_transfer_src_block = block;
					m_transfer_operand = 0;
					build_response({res, static_cast<u8>(status::success)});
				}
				else
				{
					handle_pcsc_rw_fail();
				}
				break;
			}
		}

		if (m_initiator_state.load() == initiator_target_state::deselected)
		{
			// PN533 UM0801-03 §8.4.8: Automatically re-select deselected target before data exchange
			m_initiator_state.release(initiator_target_state::selected);
		}

		const auto card_t = get_card_type(card);
		const std::span<const u8> data_out = payload.subspan(2);

		if (card_t == card_type::mifare_ultralight)
		{
			handle_ultralight_exchange(res, data_out, card, type_a_mi_replay_read, max_rty_com != 0);
			break;
		}

		if (card_t != card_type::mifare_classic)
		{
			build_status_response(res, status::timeout);
			break;
		}

		handle_fake_classic_exchange(res, data_out, false, card, max_rty_com != 0, type_a_mi_replay_read);
		break;
	}
	case command_code::in_communicate_thru:
	{
		// RC-S620/S: Mode 6 only; max 256B payload (255B DataOut); 257..264B returns 7F (>264B silently dropped)
		if (m_mode.load() != operating_mode::initiator || payload.size() > 256)
		{
			build_response();
			break;
		}
		// PN533 UM0801-03 §8.4.9 InCommunicateThru (0x42): raw RF exchange (CRC handled automatically)
		const std::span<const u8> data_out = payload.subspan(1);
		if (!prepare_raw_rf_exchange(data_out, true))
		{
			break;
		}

		exec_raw_rf_exchange(data_out, true, false);
		break;
	}
	case command_code::in_deselect:
	{
		// Only reachable here for active PC/SC non-deselected targets with RF ON
		if (is_pcsc && m_tg1_type.load() != 0x10 && !is_rf_field_off())
		{
			if (!is_active_pcsc_target_present())
			{
				mark_target_lost(pcsc);
				m_last_error.release(static_cast<u8>(status::timeout));
				build_response({res, 0x01, static_cast<u8>(status::timeout)});
				break;
			}
			// Preserve PC/SC card handle and cached card info unless Crypto1 auth was active (PN533 UM0801-03 §8.4.11 HLTA drops auth)
			reset_pcsc_session(pcsc);
		}
		else
		{
			reset_card_session();
		}

		// RC-S620/S: InDeselect clears the 0x40 0x41 replay slot
		clear_type_a_last_read();
		m_initiator_state.release(initiator_target_state::deselected);
		// RC-S620/S: returns 4B [D5][45][01][Status]
		build_response({res, 0x01, static_cast<u8>(status::success)});
		break;
	}
	case command_code::in_jump_for_psl:
	case command_code::in_jump_for_dep:
	{
		// PN533 UM0801-03 §8.4.3/§8.4.4 InJumpForDEP (0x56) / InJumpForPSL (0x46): P2P DEP/PSL activation (HW P2P unimplemented -> timeout)
		if (payload.size() < 4)
		{
			build_response();
			break;
		}

		const u8 act_pass = payload[1];
		const u8 br = payload[2];
		const u8 next = payload[3];

		// RC-S620/S: ignores reserved upper bits of Next (only bits 2:0 affect length checks)
		if (act_pass > 0x01 || br > 0x02)
		{
			build_response();
			break;
		}

		// Passive 212/424 kbps requires PassiveInitiatorData (PN533 UM0801-03 §8.4.3/§8.4.4)
		if (act_pass == 0x00 && br > 0 && !(next & 0x01))
		{
			build_response();
			break;
		}

		usz expected_len = 4;
		if (next & 0x01)
		{
			expected_len += (br == 0) ? 4 : 5;

			if (br > 0)
			{
				if (payload.size() < expected_len)
				{
					build_response();
					break;
				}
				if (!is_valid_felica_tsn(payload[8])) // payload[4..8] is PassiveInitiatorData
				{
					build_response();
					break;
				}
			}
		}

		if (next & 0x02)
		{
			expected_len += 10; // NFCID3i
		}

		const usz max_len = expected_len + ((next & 0x04) ? 48 : 0);
		if (payload.size() < expected_len || payload.size() > max_len)
		{
			build_response();
			break;
		}

		ensure_rf_active();
		// RC-S620/S: preserve operating Mode; passive keeps 0x6304=0x83, active clears 0x6304=0x80
		finish_standby_timeout(res, pcsc, act_pass == 0x00);
		break;
	}
	case command_code::in_activate_deactivate_paypass:
	{
		// PN533-only command (returns 7F on RC-S620/S)
		// PN533 UM0801-03 §8.4.14 InActivateDeactivatePaypass (0x48): Item 0x01..0x04 (HW PayPass unimplemented -> Timeout PayPass Type 0x13)
		if (payload.size() != 2 || payload[1] < 0x01 || payload[1] > 0x04)
		{
			build_response();
			break;
		}

		if (payload[1] == 0x02 || payload[1] == 0x04)
		{
			reset_pcsc_session(pcsc);
			reset_target_state();
		}
		else
		{
			ensure_rf_active();
			reset_target_state();
			enter_standby_mode(pcsc);
		}

		m_last_error.release(static_cast<u8>(status::timeout));
		build_response({res, static_cast<u8>(status::timeout), 0x13});
		break;
	}
	case command_code::in_list_passive_target:
	{
		// RC-S620/S: accepts MaxTg 0x01 or 0x02 (single-target HW still returns NbTg <= 1)
		if (payload.size() < 3 || (payload[1] != 0x01 && payload[1] != 0x02) || payload[2] == 0x05 || payload[2] > 0x08)
		{
			build_response();
			break;
		}

		const u8 in_list_br_ty = payload[2];
		const bool is_felica_poll = (in_list_br_ty == 0x01 || in_list_br_ty == 0x02);
		// BrTy 0x06..0x08 (Type B 212/424/847 kbps) are PN533-only (rejected with 7F on RC-S620/S)
		const bool is_type_b_poll = (in_list_br_ty == 0x03 || (in_list_br_ty >= 0x06 && in_list_br_ty <= 0x08));

		if (in_list_br_ty == 0x00) // 106 kbps Type A: optional InitiatorData (UID/prefix, max 12B for CL3 incl. CT)
		{
			if (payload.size() > 15)
			{
				build_response(); // Syntax error: InitiatorData exceeds Cascade Level 3 max
				break;
			}
		}
		else if (is_felica_poll) // FeliCa 212/424 kbps: mandatory 5 bytes InitiatorData
		{
			if (payload.size() != 8)
			{
				build_response(); // Syntax error: missing or invalid InitiatorData
				break;
			}
			if (!is_valid_felica_tsn(payload[7])) // payload[3..7] is InitiatorData
			{
				build_response(); // Syntax error: bad TSN
				break;
			}
		}
		else if (is_type_b_poll) // ISO14443-3B (106/212/424/847 kbps): mandatory AFI (1B), optional Polling Method (1B)
		{
			if (payload.size() < 4 || payload.size() > 5)
			{
				build_response(); // Syntax error: AFI parameter missing or extra data
				break;
			}
		}
		else if (in_list_br_ty == 0x04) // Innovision Jewel: InitiatorData not used
		{
			if (payload.size() != 3)
			{
				build_response(); // Syntax error: unexpected InitiatorData
				break;
			}
		}

		const pcsc_driver::abort_token abort_tok = activation_abort_token();
		ensure_rf_active();
		if (in_list_br_ty == 0x04)
		{
			finish_no_target_found(res, pcsc);
			break;
		}

		if (is_pcsc)
		{
			if (abort_tok.triggered())
			{
				break;
			}

			enum class felica_poll_result : u8
			{
				matched,
				missed,
				aborted,
			};
			const auto try_felica_poll = [&]() -> felica_poll_result
			{
				const std::array<u8, 6> poll_cmd = {0x06, payload[3], payload[4], payload[5], payload[6], payload[7]};
				const bool poll_ok = !abort_tok.triggered() &&
					pcsc->felica_pass_thru(poll_cmd, m_exec_response) &&
					(m_exec_response.size() == 18 || m_exec_response.size() == 20) &&
					m_exec_response[1] == 0x01;
				if (abort_tok.triggered())
				{
					return felica_poll_result::aborted;
				}
				if (poll_ok)
				{
					if (m_exec_card_info.uid.size() != 8 || std::memcmp(m_exec_card_info.uid.data(), m_exec_response.data() + 2, 8) != 0)
					{
						m_exec_card_info.uid.assign(m_exec_response.begin() + 2, m_exec_response.begin() + 10);
					}
					m_exec_card_info.pmm.assign(m_exec_response.begin() + 10, m_exec_response.begin() + 18);
					if (m_exec_response.size() >= 20)
					{
						m_exec_card_info.system_code = read_from_ptr<be_t<u16>>(m_exec_response, 18);
					}
					reset_pcsc_session(pcsc);
					activate_target_state((in_list_br_ty == 0x02) ? 0x02 : 0x01, 0x10);
					const std::array<u8, 3> prefix{res, 0x01, 0x01};
					build_prefixed_response(prefix, m_exec_response);
					return felica_poll_result::matched;
				}
				return felica_poll_result::missed;
			};

			if (is_felica_poll && payload[3] == 0x00 && pcsc->has_definitive_felica_poll())
			{
				const auto cached = pcsc->get_cached_card_status();
				if (cached.present && cached.is_felica)
				{
					const auto poll_res = try_felica_poll();
					if (poll_res != felica_poll_result::missed)
					{
						break;
					}
					// If the cached handle remained valid, FF 40 genuinely saw SysCode mismatch or card timeout;
					// otherwise (card removed/swapped/unpowered) fall through to refresh card info.
					if (pcsc->get_cached_card_status().present)
					{
						finish_no_target_found(res, pcsc);
						break;
					}
				}
			}

			const bool was_target_active = (m_initiator_state.load() != initiator_target_state::released) ||
				(m_authenticated_sector >= 0) || pcsc->is_felica_lite_auth_locked();
			const bool auto_rats = (m_parameters_flags.observe() & (1 << 4)) != 0;
			const bool need_ats = is_type_b_poll || (in_list_br_ty == 0x00 && auto_rats);
			const pcsc_driver::card_tech_filter tech_filter =
				(in_list_br_ty == 0x00) ? pcsc_driver::card_tech_filter::type_a :
				is_felica_poll ? pcsc_driver::card_tech_filter::felica :
				pcsc_driver::card_tech_filter::type_b;

			if (!pcsc->get_card_info(m_exec_card_info, false, need_ats, max_passive_retries, tech_filter, abort_tok))
			{
				if (!abort_tok.triggered())
				{
					finish_no_target_found(res, pcsc);
				}
				break;
			}
			if (abort_tok.triggered())
			{
				break;
			}
			const auto& card_info = m_exec_card_info;

			if (in_list_br_ty == 0x00) // 106 kbps Type A
			{
				const bool protocol_mismatch = card_info.is_felica || card_info.is_type_b;
				if (protocol_mismatch || card_info.uid.size() < mifare_uid_size ||
					(payload.size() > 3 && !matches_type_a_uid_filter(payload.subspan(3), card_info.uid)))
				{
					// Preserve the warm PC/SC handle across orthogonal modulation mismatches (e.g. Type A poll before FeliCa poll)
					finish_no_target_found(res, pcsc, !was_target_active && protocol_mismatch);
					break;
				}

				finish_type_a_activation(res, card_info, auto_rats && card_info.is_iso14443_4, pcsc);
			}
			else if (is_felica_poll) // FeliCa 212 / 424 kbps
			{
				if (!card_info.is_felica)
				{
					finish_no_target_found(res, pcsc, !was_target_active);
					break;
				}
				if (payload[3] != 0x00)
				{
					finish_no_target_found(res, pcsc);
					break;
				}

				const auto poll_res = try_felica_poll();
				if (poll_res != felica_poll_result::missed)
				{
					break;
				}

				// Synthesize POL_RES only for readers without native FeliCa polling support.
				if (pcsc->has_definitive_felica_poll() || payload[6] > 0x01)
				{
					finish_no_target_found(res, pcsc);
					break;
				}

				const u8 sys_msb = payload[4];
				const u8 sys_lsb = payload[5];
				const u8 req_code = payload[6];
				const bool sys_match = (sys_msb == 0xFF && sys_lsb == 0xFF) ||
					(card_info.system_code != 0xFFFF &&
					 (sys_msb == 0xFF || sys_msb == static_cast<u8>(card_info.system_code >> 8)) &&
					 (sys_lsb == 0xFF || sys_lsb == static_cast<u8>(card_info.system_code & 0xFF)));
				if (!sys_match || card_info.uid.size() < 8)
				{
					finish_no_target_found(res, pcsc);
					break;
				}

				reset_pcsc_session(pcsc);
				activate_target_state((in_list_br_ty == 0x02) ? 0x02 : 0x01, 0x10);

				m_exec_response.assign({res, 0x01});
				const std::span<const u8> pmm = get_felica_pmm(card_info.pmm);
				const std::optional<u16> sys_code = (req_code != 0x00) ? std::optional<u16>(card_info.system_code) : std::nullopt;
				append_felica_pol_res(0x01, std::span<const u8>(card_info.uid.data(), 8), pmm, sys_code);

				build_response(m_exec_response);
			}
			else // ISO/IEC 14443-3B (106/212/424/847 kbps)
			{
				const u8 type_b_br = (in_list_br_ty == 0x03) ? 0x00 : static_cast<u8>(in_list_br_ty - 0x05);
				if (!card_info.is_type_b || !finish_type_b_activation(res, card_info, pcsc, type_b_br))
				{
					finish_no_target_found(res, pcsc, !was_target_active && !card_info.is_type_b);
				}
			}
			break;
		}

		if (card_tapped && in_list_br_ty == 0x00)
		{
			const auto card_t = get_card_type(card);
			std::array<u8, 7> uid_buf{};
			const auto uid_bytes = get_card_uid_bytes(card, uid_buf);
			if (uid_bytes.empty() || (payload.size() > 3 && !matches_type_a_uid_filter(payload.subspan(3), uid_bytes)))
			{
				finish_no_target_found(res, pcsc);
				break;
			}

			finish_fake_type_a_activation(res, card_t, card, uid_bytes);
		}
		else
		{
			finish_no_target_found(res, pcsc);
		}
		break;
	}
	case command_code::in_psl:
	{
		// RC-S620/S: Mode 6 only; rejects BR_R/BR_S > 0x02 (847 kbps -> 7F); any Tg != 0x01 returns 0x27
		if (m_mode.load() != operating_mode::initiator || payload.size() != 4 || payload[2] > 0x02 || payload[3] > 0x02)
		{
			build_response();
			break;
		}

		if (m_initiator_state.load() == initiator_target_state::released || payload[1] != 0x01)
		{
			build_status_response(res, status::context_error);
			break;
		}

		if (is_rf_field_off() || m_initiator_state.load() == initiator_target_state::card_lost)
		{
			build_status_response(res, status::timeout);
		}
		else if (is_pcsc)
		{
			const auto st = pcsc->get_card_status(false);
			if (!st.present)
			{
				build_status_response(res, status::timeout);
			}
			else if (st.is_type_b || st.is_felica || !is_tcl_active(st) ||
			         !ats_supports_br(m_exec_card_info.ats, payload[2], payload[3]))
			{
				// RC-S620/S: InPSL returns 0x27 (context_error) unless T=CL is active and ATS TA1 supports the requested rates
				build_status_response(res, status::context_error);
			}
			else
			{
				{
					std::lock_guard sw_lock(m_sw_state_mutex);
					if (payload[2] >= 0x01)
					{
						const usz base = static_cast<usz>(payload[2] - 1) * 3;
						write_register_value(0x6308, m_rf_analog_14443_4[base]);     // CIU_RxThreshold
						write_register_value(0x6314, m_rf_analog_14443_4[base + 1]); // CIU_ModWidth
						write_register_value(0x630C, m_rf_analog_14443_4[base + 2]); // CIU_MifNFC
					}
					m_tg1_br.release(payload[2]);
				}
				build_response({res, static_cast<u8>(status::success)});
			}
		}
		else
		{
			// RC-S620/S: InPSL returns 0x27 (context_error) on MIFARE Classic and Ultralight
			build_status_response(res, status::context_error);
		}
		break;
	}
	case command_code::in_atr:
	{
		// RC-S620/S: Mode 6 only; any Tg != 0x01 returns 0x27; ignores reserved upper bits of Next
		if (m_mode.load() != operating_mode::initiator || payload.size() < 3)
		{
			build_response();
			break;
		}

		const u8 atr_next = payload[2];
		const usz atr_min_len = usz{3} + ((atr_next & 0x01) ? 10u : 0u);
		const usz atr_max_len = atr_min_len + ((atr_next & 0x02) ? 48u : 0u);
		if (payload.size() < atr_min_len || payload.size() > atr_max_len)
		{
			build_response();
			break;
		}

		if (m_initiator_state.load() == initiator_target_state::released || payload[1] != 0x01)
		{
			build_status_response(res, status::context_error);
			break;
		}

		build_status_response(res, status::timeout);
		break;
	}
	case command_code::in_release:
	{
		// RC-S620/S: Mode 6 only, strictly 3B [0x52][0x01][Tg] -> 4B [D5][53][01][Status];
		// releasing Tg=0x01 clears NbTg to 0x00 while keeping Mode=0x06.
		if (m_mode.load() != operating_mode::initiator || payload.size() != 3 || payload[1] != 0x01)
		{
			build_response();
			break;
		}

		if (payload[2] != 0x01 || m_initiator_state.load() == initiator_target_state::released)
		{
			m_last_error.release(static_cast<u8>(status::context_error));
			build_response({res, 0x01, static_cast<u8>(status::context_error)});
			break;
		}

		clear_target_session();
		release_target_preserving_type(pcsc, is_pcsc);
		build_response({res, 0x01, static_cast<u8>(status::success)});
		break;
	}
	case command_code::in_select:
	{
		// Re-selects a deselected or timed-out PC/SC target with RF ON (verifies card presence & UID per PN533 §8.4.13)
		if (is_pcsc && !is_active_pcsc_target_present())
		{
			finish_target_timeout(res, pcsc);
			break;
		}

		m_initiator_state.release(initiator_target_state::selected);
		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::tg_init_as_target:
	{
		// RC-S620/S §8.2.7 TgInitTarget (0x8C):
		// [0x8C][Mode][MifareParams(6B)][212/424kParams(18B)][NFCID3t(10B)][Gt(0..47B)] (no LEN_Gt / LEN_Tk)
		// Rejected in Mode 6 (Initiator active).
		// RC-S620/S: does not validate Mode byte (payload[1]); all values enter Mode 1.
		if (m_mode.load() == operating_mode::initiator || payload.size() < 36 || payload.size() > 83)
		{
			build_response();
			break;
		}

		// RC-S620/S: checks SENS_RES[3] high nibble == 0, popcount(low nibble) == 1, and SEL_RES == 0x40;
		// does not reject SENS_RES b5, NFCID2t prefix, PAD, or RFU.
		const bool valid_sens_res = (payload[3] & 0xF0) == 0 &&
			std::popcount(static_cast<u8>(payload[3] & 0x0F)) == 1;
		if (!valid_sens_res || payload[7] != 0x40)
		{
			build_response();
			break;
		}

		if (m_initiator_state.load() != initiator_target_state::released)
		{
			reset_target_state();
		}
		// Unpower active card session
		if (is_pcsc)
		{
			pcsc->unpower_card();
		}
		{
			std::lock_guard sw_lock(m_sw_state_mutex);
			m_mode.release(operating_mode::target_init);
			clear_rf_field_reg_locked();
		}
		m_exec_response.clear();
		break;
	}
	case command_code::communicate_thru_ex:
	{
		// RC-S620/S §8.2.11: CommunicateThruEX (0xA0) supports both FeliCa and Type A (UL/NTAG/MIFARE Classic)
		// with parity to InCommunicateThru (0x42), plus 2B LE Timeout (0.5 ms/tick) and single RF transaction (ignores MaxRtyCOM).
		if (payload.size() < 3 || payload.size() > 258)
		{
			build_response();
			break;
		}

		// RC-S620/S §8.2.11: requires Mode 6 only; FeliCa remains usable after InDeselect/InRelease
		if (m_mode.load() != operating_mode::initiator)
		{
			build_response();
			break;
		}

		const u16 timeout = read_from_ptr<le_t<u16>>(payload, 1);
		const std::span<const u8> data_out = payload.subspan(3);

		if (!prepare_raw_rf_exchange(data_out, false))
		{
			break;
		}

		exec_raw_rf_exchange(data_out, false, timeout == 0x0000);
		break;
	}
	default:
	{
		nfc_log.error("NFC: Unhandled reader command: 0x%02X", static_cast<u8>(command));
		build_response();
		break;
	}
	}
	return false;
}
