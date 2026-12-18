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

	// PN533 UM0801-03 Table 16 accessible SFRs (sorted by 16-bit 0xFFxx address)
	constexpr auto pn533_sfr_table = std::to_array<reg_default_entry>({
		{0xFF87, 0x00}, // PCON
		{0xFF9A, 0x00}, // RWL
		{0xFF9B, 0x00}, // TWL
		{0xFF9C, 0x00}, // FIFOFS
		{0xFF9D, 0x00}, // FIFOFF
		{0xFF9E, 0x00}, // SFF
		{0xFF9F, 0x00}, // FIT
		{0xFFA1, 0x00}, // FITEN
		{0xFFA2, 0x00}, // FDATA
		{0xFFA3, 0x00}, // FSIZE
		{0xFFA8, 0x00}, // IEN0
		{0xFFAB, 0x00}, // HSU_STATUS
		{0xFFAC, 0x00}, // HSU_CONTROL
		{0xFFAD, 0x00}, // HSU_PRESCALER
		{0xFFAE, 0x00}, // HSU_COUNTER
		{0xFFB0, 0x3F}, // P3 (bits 5..0 per PN533 §8.2.6)
		{0xFFB8, 0x00}, // IP
		{0xFFD1, 0x00}, // CL_COMMAND
		{0xFFD7, 0xFF}, // P5
		{0xFFE8, 0x00}, // IEN1
		{0xFFF4, 0x00}, // P7CFGA
		{0xFFF5, 0x00}, // P7CFGB
		{0xFFF7, 0x06}, // P7 (bits 2..1 per PN533 §8.2.6)
		{0xFFF8, 0x00}, // IP1
		{0xFFFC, 0x00}, // P3CFGA
		{0xFFFD, 0x00}, // P3CFGB
	});

	static_assert(std::ranges::is_sorted(pn533_sfr_table, {}, &reg_default_entry::addr));

	// Pre-populated virtual External I2C EEPROM (0xA000..0xA0FF) ReadRegister initial values
	constexpr auto eeprom_defaults = std::to_array<reg_default_entry>({
		{0xA010, 0xDC}, {0xA011, 0xF4}, {0xA012, 0x3F}, {0xA013, 0x11}, {0xA014, 0x4D}, {0xA015, 0x85},
		{0xA016, 0x61}, {0xA017, 0xF1}, {0xA018, 0x26}, {0xA019, 0x6A}, {0xA01A, 0x87},
		{0xA01D, 0x3F}, {0xA01E, 0x0E},
		{0xA022, 0xF1},
		{0xA0CC, 0x3F}, {0xA0CD, 0x0E}, {0xA0CE, 0xF1},
	});

	static_assert(std::ranges::all_of(eeprom_defaults, [](const auto& e) { return e.addr >= 0xA000 && e.addr <= 0xA0FF; }));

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
	m_xram.fill(0x00);
	m_ciu_regs.fill(0x00);
	m_ciu_txcontrol.release(0x00);
	m_ciu_regs[0x6308 - ciu_reg_base] = 0x85; // CIU_RxThreshold default (PN533 §8.4.1 Tables 21-24)

	// External I2C EEPROM (0xA000..0xA0FF, PN533 UM0801-03 §6.1 / §8.2.4):
	// Fill unused free space with 0xFF and pre-write non-0xFF ReadRegister defaults.
	m_eeprom.fill(0xFF);
	for (const auto& [addr, val] : eeprom_defaults)
	{
		m_eeprom[addr - 0xA000] = val;
	}

	static_assert(pn533_sfr_table.size() == sfr_table_size);
	for (usz i = 0; i < sfr_table_size; ++i)
	{
		m_sfr_values[i] = pn533_sfr_table[i].val;
	}
	m_gpio_p3 = 0x3F;
	m_gpio_p7 = 0x06;

	m_rf_analog_14443_4 = rf_analog_14443_4_defaults;
}

nfc_reader::nfc_reader()
{
	m_tx_buffer.reserve(300);
	m_sw_response.reserve(300);
	m_exec_response.reserve(300);
	m_free_task_frames.reserve(max_pooled_task_frames);
	init_register_defaults();
}

nfc_reader::~nfc_reader()
{
	stop_worker();
	if (m_pcsc)
	{
		m_pcsc->close();
		m_pcsc.reset();
	}
	m_pcsc_active.release(false);
	reset_card_session();
	m_exec_card_info.clear();
	for (auto* buf : {&m_sw_response, &m_exec_response, &m_tx_buffer})
	{
		scrub_and_clear(*buf);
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
	const bool defer_close = old_pcsc && m_worker_running.load();
	{
		std::lock_guard task_lock(m_task_mutex);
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
		old_pcsc->close();
		old_pcsc.reset();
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
		if (init_data.size() >= 2 && init_data.size() <= 8 && init_data[0] == 0x88 && uid.size() >= 7)
		{
			req_len = init_data.size() - 1;
			std::memcpy(req_uid.data(), init_data.data() + 1, req_len);
		}
		else if (init_data.size() >= 6 && init_data.size() <= 12 && init_data[0] == 0x88 && init_data[4] == 0x88 && uid.size() >= 10)
		{
			std::memcpy(req_uid.data(), init_data.data() + 1, 3);
			req_len = 3 + (init_data.size() - 5);
			std::memcpy(req_uid.data() + 3, init_data.data() + 5, init_data.size() - 5);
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
		return payload.size() == 2 && payload[0] == 0x16 && (payload[1] & ~0x18) == 0;
	}

	constexpr std::array<u8, 6> default_iso14443_4_ats = {0x06, 0x75, 0x77, 0x81, 0x02, 0x80};
	constexpr std::array<u8, 8> default_felica_pmm = {0x03, 0x00, 0x4B, 0x02, 0x4F, 0x49, 0x8A, 0x8A};
	constexpr std::chrono::milliseconds device_open_retry_interval = 50ms;

	constexpr bool is_sw_fast_path_command(u8 cmd) noexcept
	{
		switch (cmd)
		{
		case 0x00: // diagnose
		case 0x02: // get_firmware_version
		case 0x04: // get_general_status
		case 0x06: // read_register
		case 0x08: // write_register
		case 0x0C: // read_gpio
		case 0x0E: // write_gpio
		case 0x12: // set_parameters
		case 0x18: // reset
		case 0x32: // rf_configuration
		case 0x44: // in_deselect
		case 0x54: // in_select
		case 0x58: // rf_regulation_test
		case 0x86: // tg_get_data
		case 0x88: // tg_get_initiator_command
		case 0x8A: // tg_get_target_status
		case 0x8E: // tg_set_data
		case 0x90: // tg_response_to_initiator
		case 0x92: // tg_set_general_bytes
		case 0x94: // tg_set_meta_data
		case 0x96: // tg_set_data_secure
		case 0x98: // tg_set_meta_data_secure
			return true;
		default:
			return false;
		}
	}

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

	// Validates whether an address is valid per PN533 UM0801-03 §8.2.4 & §8.2.5 (Fig 31-32 & Table 16).
	// Any SFR address (0xFFxx) not listed in Table 16 results in a Syntax Error frame.
	constexpr bool is_valid_register_address(u16 address) noexcept
	{
		if ((address & 0xFF00) == 0xFF00)
		{
			return find_sfr_index(address).has_value();
		}

		return true;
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
	if (address < xram_size)
	{
		return m_xram[address];
	}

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
		if (address == 0xFFB0)
		{
			return m_gpio_p3;
		}
		if (address == 0xFFF7)
		{
			return m_gpio_p7;
		}
		return m_sfr_values[*idx];
	}

	return 0x00;
}

void nfc_reader::write_register_value(u16 address, u8 value)
{
	if (address < xram_size)
	{
		m_xram[address] = value;
		return;
	}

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

bool nfc_reader::is_valid_host_command_frame(std::span<const u8> frame) noexcept
{
	const bool is_ext = is_extended_frame(frame);
	const usz hdr_len = is_ext ? static_cast<usz>(read_from_ptr<extended_frame_header>(frame).len)
	                           : static_cast<usz>(read_from_ptr<frame_header>(frame).len);
	const frame_identifier tfi = is_ext ? read_from_ptr<extended_frame_header>(frame).tfi
	                                    : read_from_ptr<frame_header>(frame).tfi;
	return hdr_len >= 2 && tfi == frame_identifier::to_device;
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
		scrub_and_clear(out);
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

bool nfc_reader::stage_mifare_transfer_buffer(u8 cmd, u8 block, std::span<const u8> block_data, std::span<const u8> data_out)
{
	s32 current_val = 0;
	u8 current_addr = 0;
	if (!get_value_from_block(block_data, current_val, current_addr))
	{
		return false;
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
			return false;
		}
		operand = static_cast<s32>(read_from_ptr<le_t<s32>>(data_out, 2));
		if (operand < 0)
		{
			return false;
		}
		const bool is_inc = (cmd == static_cast<u8>(mifare_cmd::increment));
		const s64 next_val = is_inc ? (static_cast<s64>(current_val) + static_cast<s64>(operand)) : (static_cast<s64>(current_val) - static_cast<s64>(operand));
		if (next_val < min_v<s32> || next_val > max_v<s32>)
		{
			return false;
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
	return true;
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
	m_cached_trailer_sector = -1;
	std::memset(m_cached_trailer_access.data(), 0, m_cached_trailer_access.size());
	m_ul_authenticated = false;
	m_transfer_buffer_valid = false;
	std::memset(m_transfer_buffer.data(), 0, m_transfer_buffer.size());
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

void nfc_reader::activate_target_state(u8 br, u8 type)
{
	std::lock_guard sw_lock(m_sw_state_mutex);
	m_mode.release(operating_mode::initiator);
	m_initiator_state.release(initiator_target_state::selected);
	m_tg1_br.release(br);
	m_tg1_type.release(type);
}

void nfc_reader::reset_sw_target_state_locked()
{
	m_tg1_br.release(0x00);
	m_tg1_type.release(0x00);
	m_initiator_state.release(initiator_target_state::released);
	if (m_mode.load() == operating_mode::initiator)
	{
		m_mode.release(operating_mode::idle);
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
	reset_sw_target_state_locked();
}

void nfc_reader::enter_sw_standby_locked()
{
	m_mode.release(operating_mode::idle);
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
	enter_sw_standby_locked();
}

void nfc_reader::apply_reset_state(const std::shared_ptr<pcsc_driver>& pcsc)
{
	reset_target_state();
	m_last_error.release(0x00);
	enter_standby_mode(pcsc);
}

void nfc_reader::apply_rf_field_registers_locked(u8 rf_field)
{
	const bool rf_on = (rf_field & 0x01) != 0;
	const u8 r04 = read_register_value(0x6304);
	write_register_value(0x6304, rf_on ? (r04 | 0x03) : (r04 & ~0x03));
	const u8 r05 = read_register_value(0x6305);
	write_register_value(0x6305, (rf_field & 0x02) ? (r05 | 0x0C) : (r05 & ~0x0C));
}

std::span<const u8> nfc_reader::extract_frame_payload(std::span<const u8> frame) noexcept
{
	const bool is_ext = is_extended_frame(frame);
	const usz data_offset = is_ext ? sizeof(extended_frame_header) : sizeof(frame_header);
	const usz hdr_len = is_ext ? static_cast<usz>(read_from_ptr<extended_frame_header>(frame).len)
	                           : static_cast<usz>(read_from_ptr<frame_header>(frame).len);
	if (hdr_len < 2 || frame.size() < data_offset + (hdr_len - 1))
	{
		return {};
	}
	return frame.subspan(data_offset, hdr_len - 1);
}

void nfc_reader::append_type_a_target_data(u8 tg, u16 atqa, u8 sak, std::span<const u8> uid, std::span<const u8> ats)
{
	const usz base = m_exec_response.size();
	m_exec_response.reserve(base + 5 + uid.size() + ats.size());
	m_exec_response.resize(base + 5);
	m_exec_response[base] = tg;
	write_to_ptr<le_t<u16>>(m_exec_response, base + 1, atqa); // SENS_RES bytes on RC-S620/S / PN533 bus = ATQA byte 0..1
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

void nfc_reader::finish_no_target_found(u8 res, const std::shared_ptr<pcsc_driver>& pcsc, bool skip_pcsc_unpower)
{
	reset_target_state();
	// PN533 UM0801-03 §3.1.2.7 & §8.4.5: return to Mode 0 Standby
	enter_standby_mode(skip_pcsc_unpower ? nullptr : pcsc);
	build_response({res, 0x00});
}

void nfc_reader::finish_standby_timeout(u8 res, const std::shared_ptr<pcsc_driver>& pcsc)
{
	// PN533 UM0801-03 §3.1.2.7: Activation command timeout clears target state and returns to Mode 0 Standby
	reset_target_state();
	enter_standby_mode(pcsc);
	build_status_response(res, status::timeout);
}

void nfc_reader::finish_target_timeout(u8 res, const std::shared_ptr<pcsc_driver>& pcsc)
{
	// PN533 UM0801-03 §8.4.8 / §8.4.11-§8.4.13: Preserve logical Tg identity until InRelease / Reset / RF off
	reset_card_session();
	m_ul_auth_fail_count = 0;
	if (pcsc && pcsc->is_open())
	{
		pcsc->unpower_card();
	}
	{
		std::lock_guard sw_lock(m_sw_state_mutex);
		m_initiator_state.release(initiator_target_state::card_lost);
	}
	build_status_response(res, status::timeout);
}

void nfc_reader::build_general_status_response(std::vector<u8>& out, u8 res, u8 last_err, bool has_target, u8 br_rx, u8 br_tx, u8 type) const
{
	if (has_target)
	{
		build_response(out, {res, last_err, 0x00, 0x01, 0x01, br_rx, br_tx, type, 0x00});
	}
	else
	{
		build_response(out, {res, last_err, 0x00, 0x00, 0x00});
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
	activate_target_state(0x00, 0x00);
	if (pcsc && card_info.is_mifare && !card_info.is_ultralight())
	{
		pcsc->preload_volatile_mifare_key();
	}

	m_exec_response.clear();
	m_exec_response.push_back(res);
	m_exec_response.push_back(0x01);
	append_type_a_target_data(0x01, card_info.atqa, card_info.sak, card_info.uid);
	if (auto_rats)
	{
		append_iso14443_4_ats(m_exec_response, card_info);
	}
	build_response(m_exec_response);
}

bool nfc_reader::finish_type_b_activation(u8 res, const pcsc_driver::card_info& card_info, const std::shared_ptr<pcsc_driver>& pcsc, u8 br)
{
	m_exec_response.clear();
	m_exec_response.push_back(res);
	m_exec_response.push_back(0x01);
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
	activate_target_state(0x00, 0x00);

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

void nfc_reader::handle_ultralight_exchange(u8 res, std::span<const u8> data_out, std::vector<u8>& card)
{
	const bool is_raw_thru = (res == response_code(command_code::in_communicate_thru));
	const auto fail_ul_timeout = [&]()
	{
		// MF0ULX1 §8.4.4/§8.4.5 & RC-S620/S / PN533 UM0801-03 §8.4.8: Unexpected frames drop ACTIVE/AUTHENTICATED state with no answer -> timeout (0x01)
		reset_card_session();
		build_status_response(res, status::timeout);
	};

	// PN533 UM0801-03 §8.4.8: InDataExchange only permits standard MIFARE command codes and exact lengths
	if (!is_raw_thru && validate_mifare_in_data_exchange(data_out) != mifare_frame_check::ok)
	{
		build_response();
		return;
	}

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

	const u8 cmd = data_out[0];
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
		if (data_out.size() != 2 || data_out[1] >= total_pages)
		{
			fail_ul_timeout();
			return;
		}
		const u8 page = data_out[1];

		u8 wrap_pages = total_pages;
		if (is_ev1 && prot && !m_ul_authenticated && auth0 < total_pages)
		{
			if (page >= auth0)
			{
				fail_ul_timeout();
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
		build_response(m_exec_response);
		return;
	}
	case 0x3A: // FAST_READ (MF0ULX1 §10.3)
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
			fail_ul_timeout();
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
	case 0x39: // READ_CNT (MF0ULX1 §10.8)
	{
		if (data_out.size() != 2 || !is_ev1 || data_out[1] >= 3)
		{
			fail_ul_timeout();
			return;
		}

		// Return zeroed counters when emulated from raw UL dump data
		build_response({res, static_cast<u8>(status::success), 0x00, 0x00, 0x00});
		return;
	}
	case 0x3C: // READ_SIG (MF0ULX1 §10.4)
	{
		if (data_out.size() != 2 || !is_ev1 || data_out[1] != 0x00)
		{
			fail_ul_timeout();
			return;
		}

		// Return 32-byte zeroed ECC signature in Fake mode
		m_exec_response.assign(34, 0x00);
		m_exec_response[0] = res;
		m_exec_response[1] = static_cast<u8>(status::success);
		build_response(m_exec_response);
		return;
	}
	case 0x3E: // CHECK_TEARING_EVENT (MF0ULX1 §10.10)
	{
		if (data_out.size() != 2 || !is_ev1 || data_out[1] >= 3)
		{
			fail_ul_timeout();
			return;
		}

		build_response({res, static_cast<u8>(status::success), 0xBD});
		return;
	}
	case static_cast<u8>(mifare_cmd::write_4_bytes):  // 0xA2 WRITE (4B)
	case static_cast<u8>(mifare_cmd::write_16_bytes): // 0xA0 COMPATIBILITY_WRITE (16B -> first 4B)
	{
		// MF0ULX1 §10.5: COMPATIBILITY_WRITE (0xA0) is a 2-phase InDataExchange protocol, not a single-frame InCommunicateThru exchange
		if (is_raw_thru && cmd == static_cast<u8>(mifare_cmd::write_16_bytes))
		{
			fail_ul_timeout();
			return;
		}
		const usz expected_len = (cmd == static_cast<u8>(mifare_cmd::write_4_bytes)) ? 6 : 18;
		if (data_out.size() != expected_len)
		{
			fail_ul_timeout();
			return;
		}

		const u8 page = data_out[1];
		if (page < 2 || page >= total_pages ||
			(is_ev1 && !m_ul_authenticated && page >= auth0) ||
			(is_ev1 && cfglck && (page == cfg0_page || page == cfg1_page)))
		{
			fail_ul_timeout();
			return;
		}

		// Static lock checks (Page 2 bytes 2..3)
		const u8 lock0 = card[10];
		const u8 lock1 = card[11];
		if ((page == 3 && (lock0 & 0x08)) ||
			(page >= 4 && page <= 7 && (lock0 & (1 << page))) ||
			(page >= 8 && page <= 15 && (lock1 & (1 << (page - 8)))))
		{
			fail_ul_timeout();
			return;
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
				fail_ul_timeout();
				return;
			}
		}

		const std::span<const u8> wdata = data_out.subspan(2, 4);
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

		build_response({res, static_cast<u8>(status::success)});
		return;
	}
	default:
		// MIFARE Classic Auth B (0x61), Value Block ops (0xC0/0xC1/0xC2/0xB0), and other unsupported opcodes
		break;
	}

	fail_ul_timeout();
}

void nfc_reader::handle_fake_classic_exchange(u8 res, std::span<const u8> data_out, bool is_raw_thru, std::vector<u8>& card)
{
	const auto fail_exchange = [&](status st, bool force_reset = false)
	{
		if (is_raw_thru || force_reset)
		{
			reset_card_session();
		}
		build_status_response(res, is_raw_thru ? status::timeout : st);
	};

	if (validate_mifare_in_data_exchange(data_out) != mifare_frame_check::ok)
	{
		if (is_raw_thru)
		{
			fail_exchange(status::timeout);
			return;
		}
		build_response(); // PN533 UM0801-03 §8.4.8: Syntax error on unknown MIFARE Cmd or invalid length
		return;
	}

	const u8 cmd = data_out[0];
	const u8 block = data_out[1];
	const usz total_blocks = is_4k_card(card) ? mifare_4k_blocks : mifare_1k_blocks;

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
			fail_exchange(status::mifare_auth_error, true);
			return;
		}

		const auto info = get_mifare_block_info(block);
		const auto trailer = get_block_span(card, info.trailer_block);

		// MF1S503x Section 8.6.2: Corrupt access bits lock the entire sector
		if (!are_sector_access_bits_valid(trailer))
		{
			fail_exchange(status::mifare_auth_error, true);
			return;
		}

		const auto card_uid = get_card_uid(card);
		if (!card_uid || !std::equal(card_uid->begin(), card_uid->end(), data_out.begin() + 8))
		{
			fail_exchange(status::mifare_auth_error, true);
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
			build_response({res, static_cast<u8>(status::success)});
			return;
		}
		fail_exchange(status::mifare_auth_error, true);
		return;
	}
	case static_cast<u8>(mifare_cmd::read_16_bytes):
	{
		const auto check = check_mifare_block_access(card, block, true, true);
		if (!check.ok())
		{
			fail_exchange(check.error, true);
			return;
		}

		if (!check.info.is_trailer)
		{
			if (!is_mifare_data_access_allowed(cmd, check.c, m_authenticated_key))
			{
				fail_exchange(status::mifare_auth_error, true);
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
		return;
	}
	case static_cast<u8>(mifare_cmd::write_16_bytes):
	{
		const auto check = check_mifare_block_access(card, block, true, false);
		if (!check.ok())
		{
			fail_exchange(check.error, true);
			return;
		}

		if (!check.info.is_trailer)
		{
			if (!is_mifare_data_access_allowed(cmd, check.c, m_authenticated_key))
			{
				fail_exchange(status::mifare_auth_error, true);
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
				fail_exchange(status::mifare_auth_error, true);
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
		// MIFARE Classic does not support 4-byte WRITE (0xA2) -> timeout (0x01) + reset session
		fail_exchange(status::timeout, true);
		return;
	}
	case static_cast<u8>(mifare_cmd::increment):
	case static_cast<u8>(mifare_cmd::decrement):
	case static_cast<u8>(mifare_cmd::restore):
	{
		const auto check = check_mifare_block_access(card, block, false, false);
		if (!check.ok())
		{
			fail_exchange(check.error, true);
			return;
		}

		if (!is_mifare_data_access_allowed(cmd, check.c, m_authenticated_key) ||
			!stage_mifare_transfer_buffer(cmd, block, std::span<const u8>(card.data() + check.offset, mifare_block_size), data_out))
		{
			fail_exchange(status::mifare_auth_error, true);
			return;
		}

		build_response({res, static_cast<u8>(status::success)});
		return;
	}
	case static_cast<u8>(mifare_cmd::transfer):
	{
		if (!m_transfer_buffer_valid)
		{
			fail_exchange(status::mifare_auth_error, true);
			return;
		}

		const auto check = check_mifare_block_access(card, block, false, false);
		if (!check.ok())
		{
			fail_exchange(check.error, true);
			return;
		}

		if (!is_mifare_data_access_allowed(cmd, check.c, m_authenticated_key))
		{
			fail_exchange(status::mifare_auth_error, true);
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

	// Check sector authentication before OOR bounds check to match hardware returning 0x14 on unauthenticated blocks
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
	if (m_worker_running.load())
	{
		return;
	}

	if (m_worker_thread.joinable())
	{
		m_worker_thread.join();
	}

	m_worker_stop.release(false);
	m_worker_running.release(true);
	m_worker_thread = std::thread([this]()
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
	scrub_and_clear(frame);
	if (frame.capacity() > 0 && frame.capacity() <= 4096 &&
		!m_worker_stop.load() &&
		m_free_task_frames.size() < max_pooled_task_frames)
	{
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

void nfc_reader::stop_worker()
{
	std::lock_guard lifecycle_lock(m_worker_lifecycle_mutex);
	if (!m_worker_running.load() && !m_worker_thread.joinable())
	{
		return;
	}

	std::vector<std::shared_ptr<pcsc_driver>> pending_close;
	std::shared_ptr<pcsc_driver> active_closing;
	{
		std::lock_guard lock(m_task_mutex);
		m_worker_stop.release(true);
		clear_task_queue_locked();
		while (!m_closing_pcsc_queue.empty())
		{
			pending_close.push_back(std::move(m_closing_pcsc_queue.front()));
			m_closing_pcsc_queue.pop_front();
		}
		active_closing = m_active_closing_pcsc;
		m_task_seq.release(0);
		m_task_cv.notify_all();
	}

	if (m_worker_thread.joinable())
	{
		std::shared_ptr<pcsc_driver> active_pcsc;
		std::shared_ptr<pcsc_driver> opening_pcsc;
		{
			std::lock_guard dev_lock(m_device_mutex);
			active_pcsc = m_pcsc;
			opening_pcsc = m_opening_pcsc;
		}
		for (const auto& pc : {active_pcsc, opening_pcsc, active_closing})
		{
			if (pc)
			{
				pc->cancel_io();
			}
		}
		for (const auto& pc : pending_close)
		{
			if (pc)
			{
				pc->cancel_io();
			}
		}
		m_worker_thread.join();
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

bool nfc_reader::pop_next_worker_action(worker_task& recycled_task, std::shared_ptr<pcsc_driver>& out_close_pcsc, bool& out_need_device_open)
{
	out_close_pcsc.reset();
	out_need_device_open = false;

	std::unique_lock lock(m_task_mutex);
	m_worker_task_busy = false;
	if (recycled_task.frame.capacity() > 0)
	{
		recycle_task_frame_locked(recycled_task.frame);
	}
	recycled_task = {};

	while (true)
	{
		if (!m_closing_pcsc_queue.empty())
		{
			out_close_pcsc = std::move(m_closing_pcsc_queue.front());
			m_closing_pcsc_queue.pop_front();
			m_active_closing_pcsc = out_close_pcsc;
			return true;
		}
		if (m_worker_stop.load() && m_task_queue.empty())
		{
			return false;
		}
		if (!m_task_queue.empty())
		{
			prune_superseded_tasks_locked();
			recycled_task = std::move(m_task_queue.front());
			m_task_queue.pop_front();
			m_worker_task_busy = true;
			return true;
		}
		if (m_device_switch_pending.load())
		{
			out_need_device_open = true;
			return true;
		}
		m_task_cv.wait(lock);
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

	bool is_valid_reset = false;
	if (!already_aborted_activation && !already_aborted_exchange)
	{
		m_active_exec_task_id.store(task.id);
		is_valid_reset = execute_command(task.frame, dummy_card, false);
		m_active_exec_task_id.release(0);
	}
	scrub_and_clear(task.frame);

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
			m_pending_reset_seq = is_valid_reset ? task.id : 0;
		}
		else if (task_is_current && task.id == m_pending_power_down_task_id)
		{
			// RC-S620/S §8.2.3: PowerDown enters soft power-down after ACK and defers D5 17 00 until WakeUpEnable triggers
			if (task.id == m_pending_worker_task_id)
			{
				m_pending_worker_task_id = 0;
			}
			m_pending_reset_seq = 0;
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
		scrub_and_clear(m_exec_response);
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

void nfc_reader::process_worker_task(worker_task& task, std::vector<u8>& dummy_card)
{
	if (task.kind == worker_task_kind::command)
	{
		dummy_card.clear();
	}
	ensure_worker_pcsc_ready();

	std::lock_guard exec_lock(m_exec_mutex);
	if (!m_pcsc_mode.load() ||
		task.id <= m_min_worker_task_id.load())
	{
		scrub_and_clear(task.frame);
	}
	else if (task.kind == worker_task_kind::apply_reset)
	{
		apply_reset_state(get_pcsc());
	}
	else
	{
		execute_worker_command_locked(task, dummy_card);
	}
}

void nfc_reader::worker_loop()
{
	std::vector<u8> dummy_card;
	worker_task task;
	std::shared_ptr<pcsc_driver> close_pcsc;
	bool need_device_open = false;

	while (pop_next_worker_action(task, close_pcsc, need_device_open))
	{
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

		process_worker_task(task, dummy_card);
	}
}

bool nfc_reader::commit_sync_response(std::vector<u8>& response_buf, bool is_valid_reset, std::optional<u8> power_down_wakeup)
{
	std::lock_guard lock(m_buffer_mutex);
	clear_power_down_tracking_locked();
	const bool aborted_activation = mark_inflight_aborted_locked();
	const u64 seq = ++m_task_seq;
	m_pending_reset_seq = is_valid_reset ? seq : 0;
	reset_tx_buffer_locked();
	append_ack_to_tx();
	if (!response_buf.empty())
	{
		m_response_offset = m_tx_buffer.size();
		m_tx_buffer.insert(m_tx_buffer.end(), response_buf.begin(), response_buf.end());
		scrub_and_clear(response_buf);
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
		scrub_and_clear(m_tx_buffer);
		m_tx_buffer.swap(response_buf);
		m_tx_read_pos = 0;
		m_response_offset = 0;
	}
	else
	{
		m_response_offset = m_tx_buffer.size();
		m_tx_buffer.insert(m_tx_buffer.end(), response_buf.begin(), response_buf.end());
		scrub_and_clear(response_buf);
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
	std::vector<u8>& out, bool& out_is_valid_reset, bool prune_queue_if_inline)
{
	out_is_valid_reset = false;
	const auto rf_off_now = [&]() -> bool
	{
		return is_rf_field_off_state(is_pcsc, pcsc);
	};

	const bool oversized = payload.empty() || payload.size() > 264;
	const auto command = oversized ? command_code::diagnose : static_cast<command_code>(payload[0]);
	bool can_handle_inline = oversized;
	bool queue_independent = oversized;
	if (!oversized)
	{
		const auto init_state = m_initiator_state.load();
		switch (command)
		{
		case command_code::diagnose:
			can_handle_inline = payload.size() != 2 || payload[1] != 0x06 || !is_pcsc ||
			                    rf_off_now() || init_state == initiator_target_state::released;
			queue_independent = (payload.size() < 2 || payload[1] != 0x06);
			break;
		case command_code::get_general_status:
			can_handle_inline = payload.size() != 1 || !is_pcsc ||
			                    rf_off_now() || init_state != initiator_target_state::selected;
			break;
		case command_code::power_down:
			// Routed through execute_command under m_exec_mutex so Fake and PC/SC share card-session reset & deferred wakeup handling
			can_handle_inline = false;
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
			can_handle_inline = (!is_cfg_01 || !is_pcsc_active_mode) && (!prune_queue_if_inline || !is_pcsc_cfg_04_toggle);
			queue_independent = (payload.size() < 2) || (!is_cfg_01 && !is_pcsc_cfg_04_toggle && payload[1] != 0x82);
			break;
		}
		case command_code::in_deselect:
			// Already-deselected, released, RF-off, and non-PC/SC InDeselect require no RF/handle teardown (PN533 UM0801-03 §8.4.11)
			can_handle_inline = (payload.size() != 2 && payload.size() != 3) || payload[1] > 0x02 ||
			                    payload[1] == 0x02 || rf_off_now() || !is_pcsc ||
			                    init_state == initiator_target_state::released ||
			                    init_state == initiator_target_state::deselected;
			break;
		case command_code::in_select:
			// Re-selecting a deselected or timed-out PC/SC target with RF ON requires worker presence/UID probing
			can_handle_inline = payload.size() != 2 || payload[1] != 0x01 ||
			                    rf_off_now() || !is_pcsc ||
			                    (init_state != initiator_target_state::deselected &&
			                     init_state != initiator_target_state::card_lost);
			break;
		case command_code::write_register:
			// Writes touching CIU_TxControl (0x6304) in PC/SC mode sync RF / Standby state inside execute_command;
			// CIU-register writes remain ordered behind any queued Reset or aborted activation cleanup.
			can_handle_inline = !prune_queue_if_inline || !((m_pcsc_mode.load() || is_pcsc) && has_write_reg_addr_in_range(payload, 0x6304, 0x6304));
			queue_independent = !has_write_reg_addr_in_range(payload, 0x6100, 0x63FF);
			break;
		case command_code::get_firmware_version:
		case command_code::read_register:
		case command_code::read_gpio:
		case command_code::write_gpio:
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
		build_response(out, std::span<const u8>{});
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
			build_response(out, std::span<const u8>{});
			break;
		}

		const u8 num_tst = payload[1];
		switch (num_tst)
		{
		case 0x00: // Communication Line Test
		{
			const std::array<u8, 1> prefix{res};
			build_prefixed_response(out, prefix, payload.subspan(1));
			break;
		}
		case 0x01: // ROM Test: 0x00 = OK
		case 0x02: // RAM Test: 0x00 = OK
		{
			if (payload.size() != 2)
			{
				build_response(out, std::span<const u8>{});
				break;
			}
			build_response(out, {res, 0x00});
			break;
		}
		case 0x04: // Polling Test to Target (0x01 = 212k, 0x02 = 424k)
		{
			if (payload.size() != 3 || (payload[2] != 0x01 && payload[2] != 0x02))
			{
				build_response(out, std::span<const u8>{});
				break;
			}
			build_response(out, {res, 0x00});
			break;
		}
		case 0x05: // Echo Back Test (no response frame)
		{
			if (payload.size() != 5)
			{
				build_response(out, std::span<const u8>{});
				break;
			}
			write_register_value(0x6302, payload[3]);
			write_register_value(0x6303, payload[4]);
			out.clear();
			break;
		}
		case 0x06: // Attention/Presence check when !is_pcsc, RF off, or released
		{
			if (payload.size() != 2)
			{
				build_response(out, std::span<const u8>{});
				break;
			}
			const auto init_state = m_initiator_state.load();
			const bool target_active = !rf_off_now() &&
				(init_state != initiator_target_state::released && init_state != initiator_target_state::card_lost);
			build_status_response(out, res, target_active ? status::success : status::timeout);
			break;
		}
		case 0x07: // Antenna Test
		{
			if (payload.size() != 3)
			{
				build_response(out, std::span<const u8>{});
				break;
			}
			write_register_value(0x610C, payload[2]);
			build_response(out, {res, 0x00});
			break;
		}
		default:
			build_response(out, std::span<const u8>{});
			break;
		}
		break;
	}
	case command_code::get_firmware_version:
	{
		// RC-S620/S §8.2.1 / PN533 UM0801-03 §8.2.2 GetFirmwareVersion (0x02) -> IC=0x33 v1.48 (Support: ISO14443A/B + ISO18092)
		if (payload.size() != 1)
		{
			build_response(out, std::span<const u8>{});
			break;
		}
		build_response(out, {res, 0x33, 0x01, 0x30, 0x07});
		break;
	}
	case command_code::get_general_status:
	{
		if (payload.size() != 1)
		{
			build_response(out, std::span<const u8>{});
			break;
		}
		const u8 last_err = m_last_error.exchange(0x00);
		const bool has_target = (m_initiator_state.load() != initiator_target_state::released);
		const u8 br = m_tg1_br.load();
		build_general_status_response(out, res, last_err, has_target, br, br, m_tg1_type.load());
		break;
	}
	case command_code::read_register:
	{
		// RC-S620/S ReadRegister (0x06): 1..131 big-endian addresses -> VAL1..VALn (no Status byte, unlike PN533 §8.2.4)
		if (payload.size() < 3 || ((payload.size() - 1) % 2 != 0))
		{
			build_response(out, std::span<const u8>{});
			break;
		}

		const usz num_addrs = (payload.size() - 1) / 2;
		if (!has_valid_reg_addrs(payload.subspan(1), 2))
		{
			build_response(out, std::span<const u8>{});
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
		// RC-S620/S §8.2.1 / PN533 UM0801-03 §8.2.5 WriteRegister (0x08): 1..87 (ADR_H, ADR_L, VAL) triplets
		if (payload.size() < 4 || ((payload.size() - 1) % 3 != 0))
		{
			build_response(out, std::span<const u8>{});
			break;
		}

		const usz num_triplets = (payload.size() - 1) / 3;
		if (!has_valid_reg_addrs(payload.subspan(1), 3))
		{
			build_response(out, std::span<const u8>{});
			break;
		}

		for (usz i = 0; i < num_triplets; ++i)
		{
			const u16 addr = read_from_ptr<be_t<u16>>(payload, 1 + 3 * i);
			const u8 val = payload[3 + 3 * i];
			write_register_value(addr, val);
		}
		build_response(out, {res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::read_gpio:
	{
		// PN533 UM0801-03 §8.2.6 ReadGPIO (0x0C): returns P3 (P35..P30), P7 (P72..P71), I0/I1 (0x00)
		if (payload.size() != 1)
		{
			build_response(out, std::span<const u8>{});
			break;
		}
		build_response(out, {res, static_cast<u8>(m_gpio_p3 & 0x3F), static_cast<u8>(m_gpio_p7 & 0x06), 0x00});
		break;
	}
	case command_code::write_gpio:
	{
		// PN533 UM0801-03 §8.2.7 WriteGPIO (0x0E); P3=0x08 multiplexes vendor buzzer control (ignored without buzzer)
		if (payload.size() != 3)
		{
			build_response(out, std::span<const u8>{});
			break;
		}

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
			build_response(out, std::span<const u8>{});
			break;
		}
		m_parameters_flags.release(static_cast<u8>((payload[1] & 0x14) | 0x08));
		build_response(out, {res});
		break;
	}
	case command_code::reset:
	{
		// RC-S620/S §8.2.5 Reset (0x18): defer Mode 0 / Standby transition until host sends ACK
		if (payload.size() != 2 || payload[1] != 0x01)
		{
			build_response(out, std::span<const u8>{});
			break;
		}
		out_is_valid_reset = true;
		build_response(out, {res});
		break;
	}
	case command_code::rf_configuration:
	{
		// RC-S620/S §8.2.4 & PN533 UM0801-03 §8.4.1 RFConfiguration (0x32)
		if (payload.size() < 2)
		{
			build_response(out, std::span<const u8>{});
			break;
		}

		const u8 cfg_item = payload[1];
		switch (cfg_item)
		{
		case 0x01: // Fake-mode RF field on/off & AutoRFCA
		{
			if (payload.size() != 3 || (payload[2] & ~0x03) != 0)
			{
				build_response(out, std::span<const u8>{});
				break;
			}
			const u8 rf_field = payload[2];
			apply_rf_field_registers_locked(rf_field);
			if ((rf_field & 0x01) == 0)
			{
				// RC-S620/S §8.2.4: Clear captured target info and return to Mode 0
				reset_sw_target_state_locked();
			}
			build_response(out, {res});
			break;
		}
		case 0x02:
		{
			if (payload.size() != 5 || payload[3] > 0x10 || payload[4] > 0x10)
			{
				build_response(out, std::span<const u8>{});
				break;
			}
			build_response(out, {res});
			break;
		}
		case 0x04:
		{
			if (payload.size() != 3)
			{
				build_response(out, std::span<const u8>{});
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
				build_response(out, std::span<const u8>{});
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
				build_response(out, std::span<const u8>{});
				break;
			}
			std::copy_n(payload.begin() + 2, m_max_retries.size(), m_max_retries.begin());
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
				build_response(out, std::span<const u8>{});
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
				build_response(out, std::span<const u8>{});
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
				build_response(out, std::span<const u8>{});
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
				build_response(out, std::span<const u8>{});
				break;
			}
			build_response(out, {res});
			break;
		}
		default:
			build_response(out, std::span<const u8>{});
			break;
		}
		break;
	}
	case command_code::in_deselect:
	{
		if ((payload.size() != 2 && payload.size() != 3) || payload[1] > 0x02)
		{
			build_response(out, std::span<const u8>{});
			break;
		}
		const auto init_state = m_initiator_state.load();
		if (payload[1] == 0x02 || init_state == initiator_target_state::released)
		{
			build_status_response(out, res, status::context_error);
			break;
		}
		if (init_state != initiator_target_state::deselected)
		{
			m_initiator_state.release(initiator_target_state::deselected);
		}
		build_response(out, {res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::in_select:
	{
		if (payload.size() != 2 || payload[1] < 0x01 || payload[1] > 0x02)
		{
			build_response(out, std::span<const u8>{});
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
			build_response(out, std::span<const u8>{});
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
		build_response(out, std::span<const u8>{});
		break;
	}
	case command_code::tg_get_target_status:
	{
		if (payload.size() != 1)
		{
			build_response(out, std::span<const u8>{});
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
		const usz max_len = (command == command_code::tg_get_initiator_command) ? 1 : 263;
		if (payload.size() > max_len || m_mode.load() == operating_mode::initiator)
		{
			build_response(out, std::span<const u8>{});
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
	const bool wakeup_seq = frame.empty() && is_wakeup_sequence(in);

	{
		std::lock_guard lock(m_buffer_mutex);
		if (m_power_down_awaiting_wakeup || m_pending_power_down_task_id != 0)
		{
			if (!wakeup_seq || (m_power_down_wakeup_flags & 0x10) == 0)
			{
				// RC-S620/S §8.2.3: While in Soft PowerDown, ignore UART frames and disabled wakeup edges
				return;
			}
			if (m_power_down_awaiting_wakeup)
			{
				append_deferred_power_down_response_locked();
				clear_power_down_tracking_locked();
			}
			else
			{
				m_power_down_wakeup_seen = true;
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

	// Host ACK confirms completed commands (including Reset 0x18 execution per RC-S620/S §8.2.5)
	// or aborts any in-flight command (RC-S620/S §3.2.2 / PN533 UM0801-03 §7.1.2.1-§7.1.2.2)
	if (std::equal(ack_frame.begin(), ack_frame.end(), frame.begin()))
	{
		bool aborted_activation = false;
		bool response_was_pending = false;
		bool commit_pending_reset = false;
		u64 ack_seq = 0;
		{
			std::lock_guard lock(m_buffer_mutex);
			response_was_pending = (m_response_offset != no_response_offset);
			const u64 current_seq = m_task_seq.observe();
			commit_pending_reset = response_was_pending && (m_pending_reset_seq != 0) && (m_pending_reset_seq == current_seq);
			m_pending_reset_seq = 0;

			if (!response_was_pending)
			{
				aborted_activation = mark_inflight_aborted_locked();
			}
			clear_power_down_tracking_locked();
			ack_seq = ++m_task_seq;
			reset_tx_buffer_locked();
		}

		const auto pcsc = (aborted_activation || commit_pending_reset) ? get_pcsc() : nullptr;
		if (aborted_activation && pcsc)
		{
			pcsc->abort_active_wait();
		}

		if (commit_pending_reset)
		{
			if (!m_pcsc_mode.load())
			{
				std::lock_guard exec_lock(m_exec_mutex);
				apply_reset_state(nullptr);
			}
			else
			{
				bool handled_inline = false;
				{
					std::unique_lock exec_lock(m_exec_mutex, std::try_to_lock);
					if (exec_lock.owns_lock() &&
						(!pcsc || !pcsc->is_open() || !pcsc->has_card_handle() || !pcsc->has_dirty_session()) &&
						m_initiator_state.load() == initiator_target_state::released)
					{
						std::lock_guard task_lock(m_task_mutex);
						if (m_task_queue.empty())
						{
							handled_inline = true;
						}
					}
					if (handled_inline)
					{
						apply_reset_state(pcsc);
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

	if (!is_valid_host_command_frame(frame))
	{
		bool aborted_activation = false;
		{
			std::lock_guard sw_lock(m_sw_state_mutex);
			build_response(m_sw_response, std::span<const u8>{});
			aborted_activation = commit_sync_response(m_sw_response, false);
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

	if (target_name == pcsc_driver::fake_reader_name)
	{
		if (m_pcsc_mode.load())
		{
			switch_to_fake_mode();
		}

		std::lock_guard exec_lock(m_exec_mutex);

		const std::span<const u8> payload = extract_frame_payload(frame);
		const bool is_valid_power_down = is_valid_power_down_payload(payload);

		const bool is_valid_reset = execute_command(frame, card, card_tapped);
		const std::optional<u8> power_down_wakeup =
			(is_valid_power_down && m_exec_response.empty()) ? std::optional<u8>(payload[1]) : std::nullopt;
		commit_sync_response(m_exec_response, is_valid_reset, power_down_wakeup);
		return;
	}

	request_pcsc_device(target_name, false);

	const std::span<const u8> payload = extract_frame_payload(frame);
	const bool sw_candidate = payload.empty() || payload.size() > 264 || is_sw_fast_path_command(payload[0]);

	// Fast path: execute pure software/register/reset-arm/target-SW/idle InSelect commands under m_sw_state_mutex
	// without acquiring or stalling behind blocking PC/SC RF I/O (m_exec_mutex).
	if (sw_candidate && !(m_pcsc_active.load() && m_device_switch_pending.load()))
	{
		const auto pcsc = get_pcsc();
		const bool is_pcsc = pcsc && pcsc->is_open();

		std::lock_guard sw_lock(m_sw_state_mutex);
		bool is_valid_reset = false;
		if (try_execute_sw_command_locked(payload, is_pcsc, pcsc, m_sw_response, is_valid_reset, true))
		{
			if (commit_sync_response(m_sw_response, is_valid_reset) && pcsc)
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
		m_pending_reset_seq = 0; // RC-S620/S §8.2.5: discard unacknowledged Reset if another command arrives first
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
		m_task_queue.push_back({task_id, alloc_task_frame_locked(frame), worker_task_kind::command});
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
	const bool check_rf_retry_sync = (payload.size() == 3 &&
		static_cast<command_code>(payload[0]) == command_code::rf_configuration &&
		payload[1] == 0x04);

	u8 max_rty_com = 0;
	u8 max_passive_retries = 0xFF;
	bool sync_rf_off = false;
	bool sync_rf_on = false;
	std::optional<bool> sync_rf_retries;
	bool sw_handled = false;
	bool sw_is_valid_reset = false;
	{
		std::lock_guard sw_lock(m_sw_state_mutex);
		const u8 old_r04 = check_rf_reg_sync ? read_register_value(0x6304) : 0;
		const bool old_retries = check_rf_retry_sync ? (m_max_rty_com != 0) : false;
		sw_handled = try_execute_sw_command_locked(payload, is_pcsc, pcsc, m_exec_response, sw_is_valid_reset, false);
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
				return sw_is_valid_reset;
			}
		}
		else
		{
			max_rty_com = m_max_rty_com;
			max_passive_retries = m_max_retries[2];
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
	const auto ensure_rf_active = [&](pcsc_driver::abort_token abort = {})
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
			// PN533 UM0801-03 §3.1.2.7: Activation commands automatically switch physical RF ON via Identiv Escape 0x96 01
			pcsc->set_rf_field(true, abort);
		}
	};

	if (sw_handled)
	{
		if (sync_rf_off)
		{
			reset_target_state();
			enter_standby_mode(pcsc);
		}
		else if (sync_rf_on)
		{
			ensure_rf_active();
		}
		else if (sync_rf_retries.has_value() && is_pcsc)
		{
			pcsc->set_rf_retries(*sync_rf_retries);
		}
		return sw_is_valid_reset;
	}

	const auto command = static_cast<command_code>(payload[0]);
	const u8 res = response_code(command);

	const auto get_tg1_type = [&]() noexcept -> u8
	{
		return m_tg1_type.load();
	};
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
			build_prefixed_response(prefix, m_exec_response);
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
	const auto send_part3_passthru = [&](std::span<const u8> raw_out)
	{
		const bool ok = retry_exchange([&](bool& retryable)
		{
			return pcsc->part3_pass_thru(raw_out, m_exec_response, &retryable);
		});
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
	const auto exec_pcsc_mifare_write = [&](u8 block, std::span<const u8> write_bytes, bool is_ul, bool* out_reader_unsupported = nullptr) -> bool
	{
		if (!is_ul && get_mifare_block_info(block).is_trailer)
		{
			m_cached_trailer_sector = -1;
		}
		if (!pcsc->mifare_write(block, write_bytes, out_reader_unsupported))
		{
			return false;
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

	switch (command)
	{
	case command_code::diagnose:
	{
		// Only reachable here for NumTst 0x06 when PC/SC target is active with RF ON
		const bool target_active = !is_rf_field_off() &&
			(m_initiator_state.load() != initiator_target_state::released) &&
			is_active_pcsc_target_present();
		build_status_response(res, target_active ? status::success : status::timeout);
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
		// RC-S620/S §8.2.3 PowerDown (0x16): soft power-down disables RF (Escape 0x96 00 in PC/SC mode)
		// and defers D5 17 00 until an enabled WakeUpEnable trigger fires
		if (payload.size() != 2 || (payload[1] & ~0x18) != 0)
		{
			build_response();
			break;
		}

		reset_card_session();
		{
			std::lock_guard sw_lock(m_sw_state_mutex);
			write_register_value(0x6304, static_cast<u8>(read_register_value(0x6304) & ~0x03));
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
		// Only CfgItem 0x01 in PC/SC mode falls through here after SW handling
		if (payload.size() != 3 || payload[1] != 0x01 || (payload[2] & ~0x03) != 0)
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
			// RC-S620/S §8.2.4: Clear target state and enter Mode 0 Standby
			reset_target_state();
			enter_standby_mode(pcsc);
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
		// PN533 UM0801-03 §8.4.8 InDataExchange (0x40): MIFARE Classic/UL, ISO14443-4 T=CL, FeliCa exchange
		if (payload.size() < 2) // Max 264B (262B DataOut) is enforced at frame dispatch
		{
			build_response();
			break;
		}

		// Validate Tg (bits 4..0) and Secure flag (bit 5) per PN533 UM0801-03 §8.4.8
		const u8 tg = payload[1] & 0x1F;
		const bool is_secure = (payload[1] & 0x20) != 0;
		const auto init_state = m_initiator_state.load();
		if (tg != 0x01 || init_state == initiator_target_state::released)
		{
			build_status_response(res, status::context_error);
			break;
		}

		if (is_secure)
		{
			if (is_pcsc && !is_rf_field_off() && !pcsc->get_card_status(init_state != initiator_target_state::selected).present)
			{
				finish_target_timeout(res, pcsc);
			}
			else
			{
				// RC-S620/S locks fSecure=0: NFC Secure mode unsupported (0x18)
				build_status_response(res, status::nfc_secure_unsupported);
			}
			break;
		}

		if (is_rf_field_off())
		{
			reset_card_session();
			build_status_response(res, status::timeout);
			break;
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
			u8 tg1_type = (card_info.present && card_info.is_felica) ? get_tg1_type() : 0;
			if (!card_info.present ||
				(init_state == initiator_target_state::deselected && !in_data_exchange_verifies_rf_presence(card_info, tg1_type, data_out)))
			{
				// Verify UID matches active target before reconnecting or leaving deselected state to prevent cross-card tearing
				if (is_active_pcsc_target_present())
				{
					card_info = pcsc->get_card_status(false);
					tg1_type = (card_info.present && card_info.is_felica) ? get_tg1_type() : 0;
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

			if (data_out.empty())
			{
				if (card_info.is_mifare)
				{
					build_response(); // PN533 UM0801-03 §8.4.8: MIFARE InDataExchange requires at least Cmd + Addr
				}
				else
				{
					// Empty DataOut cannot form a valid FeliCa / T=CL APDU / Type B RF command
					if (!card_info.is_felica)
					{
						reset_card_session();
					}
					build_status_response(res, status::timeout);
				}
				break;
			}

			if (card_info.is_felica)
			{
				if (tg1_type != 0x10)
				{
					build_status_response(res, status::timeout);
				}
				else
				{
					send_felica_passthru(data_out);
				}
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
				if (card_info.is_iso14443_4)
				{
					send_passthru_response(pcsc->tcl_pass_thru(data_out, m_exec_response));
					break;
				}
				send_part3_passthru(data_out);
				break;
			}

			const u8 cmd = data_out[0];
			const bool is_ul = card_info.is_ultralight();

			const auto handle_pcsc_rw_fail = [&]()
			{
				reset_card_session();
				// Skip redundant SCardGetStatusChange(0) when Block 0 UID check or WinSCard already marked card absent/swapped
				if (pcsc->consume_session_uid_changed() || !pcsc->get_card_status(false).present || !pcsc->is_card_present())
				{
					finish_target_timeout(res, pcsc);
				}
				else
				{
					build_status_response(res, is_ul ? status::timeout : status::mifare_auth_error);
				}
			};
			const auto fail_classic_auth = [&]()
			{
				reset_card_session();
				build_status_response(res, status::mifare_auth_error);
			};
			const auto is_classic_unauthenticated = [&](u8 block) -> bool
			{
				return !is_ul && card_info.sak_valid &&
				       (m_authenticated_sector != get_mifare_block_info(block).sector || m_authenticated_key == auth_key::none);
			};

			const auto mifare_check = validate_mifare_in_data_exchange(data_out);
			if (mifare_check == mifare_frame_check::invalid_length)
			{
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
					build_response(); // PN533 UM0801-03 §8.4.8: Unknown MIFARE Cmd -> Syntax error
				}
				break;
			}

			const bool is_auth_cmd = is_mifare_auth_op(cmd);

			// PN533 UM0801-03 §8.4.8 & MF0ULX1 §8.4.4/§8.4.5:
			// Ultralight (SAK=0x00) ignores Classic Auth (0x60/0x61 with args) and value ops with silence and drops to IDLE/HALT -> timeout (0x01)
			if (is_ul && (is_auth_cmd || is_mifare_value_op(cmd)))
			{
				reset_card_session();
				build_status_response(res, status::timeout);
				break;
			}

			if (is_auth_cmd)
			{
				// PN533 UM0801-03 §8.4.8 & MF1S50YYX §10.1.3 Table 16: Validate 4-byte Auth UID (CL1 UID0..UID3 or CL2 UID3..UID6)
				if (!pcsc->check_mifare_auth_uid(data_out.subspan(8)))
				{
					fail_classic_auth();
					break;
				}

				const u8 block = data_out[1];
				const bool is_key_a = (cmd == static_cast<u8>(mifare_cmd::auth_key_a));
				const std::span<const u8, 6> key(data_out.data() + 2, 6);
				if (pcsc->mifare_authenticate(block, is_key_a, key))
				{
					m_authenticated_sector = get_mifare_block_info(block).sector;
					m_authenticated_key = is_key_a ? auth_key::key_a : auth_key::key_b;
					m_cached_trailer_sector = -1;
					build_response({res, static_cast<u8>(status::success)});
				}
				else
				{
					handle_pcsc_rw_fail();
				}
				break;
			}
			else if (cmd == static_cast<u8>(mifare_cmd::read_16_bytes))
			{
				const u8 block = data_out[1];
				if (is_classic_unauthenticated(block))
				{
					fail_classic_auth();
					break;
				}
				if (!read_pcsc_mifare_to_resp(block))
				{
					if (is_ul && !pcsc->is_identiv() && pcsc->part3_pass_thru(data_out, m_exec_response))
					{
						send_passthru_response(true);
					}
					else
					{
						handle_pcsc_rw_fail();
					}
				}
				break;
			}
			else if (cmd == static_cast<u8>(mifare_cmd::write_16_bytes) || cmd == static_cast<u8>(mifare_cmd::write_4_bytes))
			{
				// MIFARE Classic does not support 4-byte WRITE (0xA2) -> timeout (0x01)
				if (!is_ul && cmd == static_cast<u8>(mifare_cmd::write_4_bytes))
				{
					reset_card_session();
					build_status_response(res, status::timeout);
					break;
				}

				const u8 block = data_out[1];
				if (is_classic_unauthenticated(block))
				{
					fail_classic_auth();
					break;
				}
				const std::span<const u8> write_bytes = data_out.subspan(2);
				bool write_unsupported = false;
				bool ok = exec_pcsc_mifare_write(block, write_bytes, is_ul, &write_unsupported);
				if (!ok && is_ul && write_unsupported)
				{
					ok = (cmd == static_cast<u8>(mifare_cmd::write_4_bytes)) ? pcsc->part3_pass_thru(data_out, m_exec_response) : pcsc->ultralight_comp_write(block, write_bytes);
				}
				if (ok)
				{
					build_response({res, static_cast<u8>(status::success)});
				}
				else
				{
					handle_pcsc_rw_fail();
				}
				break;
			}
			else
			{
				const u8 block = data_out[1];
				const auto info = get_mifare_block_info(block);
				if (m_authenticated_sector != info.sector || m_authenticated_key == auth_key::none || block == 0 || info.is_trailer)
				{
					fail_classic_auth();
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
						std::memset(trailer.data(), 0, trailer.size());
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
						fail_classic_auth();
						break;
					}

					std::array<u8, mifare_block_size> blk_data{};
					if (!pcsc->mifare_read_block(block, blk_data))
					{
						std::memset(blk_data.data(), 0, blk_data.size());
						handle_pcsc_rw_fail();
						break;
					}

					const bool staged = stage_mifare_transfer_buffer(cmd, block, blk_data, data_out);
					std::memset(blk_data.data(), 0, blk_data.size());
					if (!staged)
					{
						fail_classic_auth();
						break;
					}

					build_response({res, static_cast<u8>(status::success)});
					break;
				}

				if (!m_transfer_buffer_valid)
				{
					fail_classic_auth();
					break;
				}
				const auto trailer_c = read_trailer_access();
				if (!is_trailer_value_allowed(trailer_c))
				{
					fail_classic_auth();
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
					const auto vres = pcsc->mifare_value_op(is_inc, block, op_val);
					const bool can_sw_write = pcsc->is_identiv() || !trailer_c.has_value() ||
					                          is_mifare_data_access_allowed(static_cast<u8>(mifare_cmd::write_16_bytes), *trailer_c, m_authenticated_key);
					committed = (vres == pcsc_driver::mifare_value_result::success) ||
					            (vres == pcsc_driver::mifare_value_result::unsupported && can_sw_write && pcsc->mifare_write(block, m_transfer_buffer));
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
						std::memset(dst_buf.data(), 0, dst_buf.size());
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
			handle_ultralight_exchange(res, data_out, card);
			break;
		}

		if (card_t != card_type::mifare_classic)
		{
			build_status_response(res, status::timeout);
			break;
		}

		handle_fake_classic_exchange(res, data_out, false, card);
		break;
	}
	case command_code::in_communicate_thru:
	{
		// PN533 UM0801-03 §8.4.9 InCommunicateThru (0x42): raw RF exchange (CRC handled automatically)
		if (is_rf_field_off())
		{
			reset_card_session();
			build_status_response(res, status::timeout);
			break;
		}

		const auto init_state = m_initiator_state.load();
		const u8 tg1_type = get_tg1_type();
		// PN533 UM0801-03 §8.4.9 & §8.4.11: InCommunicateThru requires an activated target (deselected non-FeliCa targets are halted)
		if (payload.size() < 2 || init_state == initiator_target_state::released ||
			init_state == initiator_target_state::card_lost ||
			(init_state == initiator_target_state::deselected && tg1_type != 0x10))
		{
			build_status_response(res, status::timeout);
			break;
		}

		const std::span<const u8> data_out = payload.subspan(1);
		if (is_pcsc)
		{
			const auto card_info = pcsc->get_card_status(false);
			if (!card_info.present)
			{
				build_status_response(res, status::timeout);
				break;
			}

			const bool is_ul = card_info.is_ultralight();
			// COMP_WRITE (0xA0) is a 2-phase protocol incompatible with single-frame InCommunicateThru;
			// also block Classic-only frames on Ultralight and Classic Auth (0x60/0x61) / 4B Write (0xA2) on Classic.
			if (is_ul &&
					(data_out[0] == static_cast<u8>(mifare_cmd::write_16_bytes) ||
					 is_non_native_mifare_auth(data_out) ||
					 is_mifare_value_op(data_out[0])))
			{
				reset_card_session();
				build_status_response(res, status::timeout);
			}
			else if (card_info.is_mifare && !is_ul &&
					 (m_authenticated_sector < 0 || is_mifare_auth_op(data_out[0]) ||
					  data_out[0] == static_cast<u8>(mifare_cmd::write_4_bytes) ||
					  data_out[0] == static_cast<u8>(mifare_cmd::write_16_bytes) ||
					  is_mifare_value_op(data_out[0])))
			{
				reset_pcsc_session(pcsc);
				build_status_response(res, status::timeout);
			}
			else if (card_info.is_felica)
			{
				// PN533 UM0801-03 §8.4.9: InCommunicateThru uses the baud rate and modulation initialized by a prior target activation
				if (tg1_type != 0x10)
				{
					build_status_response(res, status::timeout);
				}
				else
				{
					send_felica_passthru(data_out);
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
					send_part3_passthru(data_out);
				}
				else if (!is_ul && get_mifare_block_info(data_out[1]).sector != m_authenticated_sector)
				{
					reset_pcsc_session(pcsc);
					build_status_response(res, status::timeout);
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
							build_response({res, static_cast<u8>(status::success)});
						}
					}
					else if (is_ul && ((can_read && !pcsc->is_identiv()) || (can_write && rw_unsupported)) && pcsc->part3_pass_thru(data_out, m_exec_response))
					{
						send_passthru_response(true);
					}
					else
					{
						finish_part3_fail();
					}
				}
			}
			else
			{
				send_part3_passthru(data_out);
			}
			break;
		}

		const auto card_t = get_card_type(card);
		if (card_t == card_type::mifare_ultralight)
		{
			handle_ultralight_exchange(res, data_out, card);
		}
		else if (card_t == card_type::mifare_classic)
		{
			handle_fake_classic_exchange(res, data_out, true, card);
		}
		else
		{
			build_status_response(res, status::timeout);
		}
		break;
	}
	case command_code::in_deselect:
	{
		// Only reachable here for active PC/SC non-deselected targets with RF ON
		if (is_pcsc && get_tg1_type() != 0x10 && !is_rf_field_off())
		{
			if (!is_active_pcsc_target_present())
			{
				finish_target_timeout(res, pcsc);
				break;
			}
			// Preserve PC/SC card handle and cached card info unless Crypto1 auth was active (PN533 UM0801-03 §8.4.11 HLTA drops auth)
			reset_pcsc_session(pcsc);
		}
		else
		{
			reset_card_session();
		}

		m_initiator_state.release(initiator_target_state::deselected);
		build_response({res, static_cast<u8>(status::success)});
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

		if (act_pass > 0x01 || br > 0x02 || (next & 0xF8) != 0)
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

		ensure_rf_active(activation_abort_token());
		// PN533 UM0801-03 §3.1.2.7 & §8.4.3/§8.4.4: Return to Mode 0 Standby
		finish_standby_timeout(res, pcsc);
		break;
	}
	case command_code::in_activate_deactivate_paypass:
	{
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
			ensure_rf_active(activation_abort_token());
			reset_target_state();
			enter_standby_mode(pcsc);
		}

		m_last_error.release(static_cast<u8>(status::timeout));
		build_response({res, static_cast<u8>(status::timeout), 0x13});
		break;
	}
	case command_code::in_list_passive_target:
	{
		// RC-S620/S §8.2.6 / PN533 UM0801-03 §8.4.5 InListPassiveTarget (0x4A): MaxTg == 1
		if (payload.size() < 3 || payload[1] != 0x01 || payload[2] == 0x05 || payload[2] > 0x08)
		{
			build_response();
			break;
		}

		const u8 in_list_br_ty = payload[2];
		const bool is_felica_poll = (in_list_br_ty == 0x01 || in_list_br_ty == 0x02);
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
		ensure_rf_active(abort_tok);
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

				m_exec_response.clear();
				m_exec_response.push_back(res);
				m_exec_response.push_back(0x01);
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
		// PN533 UM0801-03 §8.4.7 InPSL (0x4E): change bit rates for active target (up to 847 kbps)
		if (payload.size() != 4 || payload[1] < 0x01 || payload[1] > 0x02 || payload[2] > 0x03 || payload[3] > 0x03)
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
			else if (st.is_type_b)
			{
				build_status_response(res, status::context_error);
			}
			else if (!st.is_iso14443_4 || st.is_felica)
			{
				build_status_response(res, status::not_allowed);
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
			build_status_response(res, status::not_allowed);
		}
		break;
	}
	case command_code::in_atr:
	{
		// PN533 UM0801-03 §8.4.6 InATR (0x50): DEP ATR activation (HW P2P unimplemented -> timeout)
		if (payload.size() < 3 || payload[1] < 0x01 || payload[1] > 0x02 || (payload[2] & 0xFC) != 0)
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
		// PN533 UM0801-03 §8.4.12 InRelease (0x52); accepts optional 3rd byte for RC-S620/S
		if ((payload.size() != 2 && payload.size() != 3) || payload[1] > 0x02)
		{
			build_response();
			break;
		}

		const bool was_active = (m_initiator_state.load() != initiator_target_state::released);
		if (payload[1] == 0x00 || payload[1] == 0x01)
		{
			reset_target_state();
		}
		// PN533 UM0801-03 §8.4.12: Enter Mode 0 Standby when no targets remain (idempotent if already idle)
		if (m_initiator_state.load() == initiator_target_state::released)
		{
			const bool rf_tx_enabled = (m_ciu_txcontrol.load() & 0x03) != 0;
			enter_standby_mode((was_active || rf_tx_enabled) ? pcsc : nullptr);
		}
		build_response({res, static_cast<u8>(status::success)});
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
		// [0x8C][Mode=0x02][MifareParams(6B)][212/424kParams(18B)][NFCID3t(10B)][Gt(0..47B)] (no LEN_Gt / LEN_Tk)
		// Rejected in Mode 6 (Initiator active).
		if (m_mode.load() == operating_mode::initiator || payload.size() < 36 || payload.size() > 83 || payload[1] != 0x02)
		{
			build_response();
			break;
		}

		// RC-S620/S §8.2.7: SENS_RES [2..3], SEL_RES [7] = 0x40
		const bool valid_sens_res = (payload[3] & 0xF0) == 0 && (payload[2] & 0x20) == 0 &&
			std::popcount(static_cast<u8>(payload[3] & 0x0F)) == 1;
		if (!valid_sens_res || payload[7] != 0x40)
		{
			build_response();
			break;
		}

		// RC-S620/S §8.2.7: 212/424kParams -> NFCID2t[0..1] = 0x01 0xFE, PAD = all 0xFF, RFU = 0xFF 0xFF
		const bool valid_felica_id = (payload[8] == 0x01 && payload[9] == 0xFE);
		const bool valid_pad = std::all_of(payload.begin() + 16, payload.begin() + 24, [](u8 b) { return b == 0xFF; });
		const bool valid_rfu = (payload[24] == 0xFF && payload[25] == 0xFF);
		if (!valid_felica_id || !valid_pad || !valid_rfu)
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
			write_register_value(0x6304, static_cast<u8>(read_register_value(0x6304) & ~0x03));
		}
		m_exec_response.clear();
		break;
	}
	case command_code::communicate_thru_ex:
	{
		// RC-S620/S §8.2.11 CommunicateThruEX (0xA0): FeliCa 212/424 kbps pass-through ([0xA0][2B Timeout][DataOut])
		if (payload.size() < 3 || payload.size() > 258)
		{
			build_response();
			break;
		}

		const operating_mode cur_mode = m_mode.load();
		const initiator_target_state cur_init = m_initiator_state.load();
		const u8 tg1_type = m_tg1_type.load();

		// RC-S620/S §8.2.11: CommunicateThruEX requires Mode 6 (target initialized via InListPassiveTarget)
		if (cur_mode != operating_mode::initiator || cur_init == initiator_target_state::released)
		{
			build_response();
			break;
		}
		if (cur_init != initiator_target_state::selected)
		{
			build_status_response(res, status::timeout);
			break;
		}

		const u16 timeout = read_from_ptr<le_t<u16>>(payload, 1);
		const std::span<const u8> data_out = payload.subspan(3);

		// RC-S620/S §8.2.11: Empty DataOut skips RF transmit and times out waiting for a passive FeliCa response.
		if (data_out.empty())
		{
			build_status_response(res, status::timeout);
			break;
		}

		// RC-S620/S §8.2.11 Page 61: Auto-enable RF field if turned off after InListPassiveTarget
		ensure_rf_active();

		// RC-S620/S §8.2.11: Timeout == 0x0000 transmits DataOut without awaiting an RF reply and returns Status 0x01.
		if (is_pcsc)
		{
			const auto card_info = pcsc->get_card_status(false);
			if (!card_info.present || !card_info.is_felica || tg1_type != 0x10)
			{
				build_status_response(res, status::timeout);
				break;
			}

			if (timeout == 0x0000)
			{
				pcsc->felica_pass_thru(data_out, m_exec_response);
				finish_felica_response(false);
				break;
			}

			// RC-S620/S §8.2.11: CommunicateThruEX executes a single RF transaction (not governed by PN533 MaxRtyCOM)
			finish_felica_response(pcsc->felica_pass_thru(data_out, m_exec_response));
			break;
		}

		// CommunicateThruEX is dedicated to 212/424 kbps FeliCa (ISO/IEC 18092 / JIS X 6319-4) communication.
		// Fake mode only emulates MIFARE Classic / Ultralight cards, so RF FeliCa polling/exchange times out.
		build_status_response(res, status::timeout);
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
