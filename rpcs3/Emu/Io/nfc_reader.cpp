#include "stdafx.h"
#include "nfc_reader.h"
#include "buzzer_player.h"

LOG_CHANNEL(nfc_log, "NFC");

namespace
{
	struct reg_default_entry
	{
		u16 addr;
		u8 val;
	};

	// Sorted PN532 POR register table (XRAM/CIU/RF tables + 80C51 SFRs, incl. initial GPIO P3=0xFF / P7=0xFE)
	constexpr auto default_register_table = std::to_array<reg_default_entry>({
		{0x02FC, 0x00}, // bCPUPowerMode (UM0701-02 §3.1.3.2 Table 6: 0x00=Normal, 0x02=Power Down)
		{0x6103, 0x00}, {0x6104, 0x00}, {0x6105, 0x00}, {0x6106, 0x41}, {0x6107, 0x00}, {0x6109, 0x04},
		{0x610A, 0x00}, {0x610C, 0x00}, {0x610E, 0x00},
		{0x6200, 0x02}, {0x6201, 0x0E}, {0x6202, 0x40}, {0x6203, 0xC0}, {0x6204, 0x00}, {0x6205, 0x00},
		{0x6301, 0x3B}, {0x6302, 0x00}, {0x6303, 0x00}, {0x6304, 0x80}, {0x6305, 0x00}, {0x6306, 0x10},
		{0x6307, 0x84}, {0x6308, 0x84}, {0x6309, 0x4D}, {0x630A, 0x00}, {0x630B, 0x00}, {0x630C, 0x62},
		{0x630D, 0x00}, {0x630E, 0x00},
		{0x6311, 0xFF}, {0x6312, 0xFF}, {0x6313, 0x88}, {0x6314, 0x26}, {0x6315, 0x87}, {0x6316, 0x48},
		{0x6317, 0x88}, {0x6318, 0x20}, {0x6319, 0x20}, {0x631A, 0x00}, {0x631B, 0x00}, {0x631C, 0x00},
		{0x631D, 0x00}, {0x631E, 0x00}, {0x631F, 0x00},
		{0x6321, 0x00}, {0x6322, 0x00}, {0x6323, 0x00}, {0x6324, 0x00}, {0x6325, 0x00}, {0x6326, 0x40},
		{0x6327, 0x80}, {0x6328, 0x00}, {0x6329, 0x00}, {0x632A, 0x00}, {0x632B, 0x00}, {0x632F, 0x00},
		{0x6330, 0x00},
		{0x6331, 0x20}, {0x6332, 0x00}, {0x6333, 0x00}, {0x6334, 0x14}, {0x6335, 0x00}, {0x6336, 0x00},
		{0x6337, 0x21}, {0x6338, 0x00}, {0x6339, 0x00}, {0x633A, 0x00}, {0x633B, 0x08}, {0x633C, 0x00},
		{0x633D, 0x00}, {0x633E, 0xA0},
		{0xA010, 0xDC}, {0xA011, 0xF4}, {0xA012, 0x3F}, {0xA013, 0x11}, {0xA014, 0x4D}, {0xA015, 0x85},
		{0xA016, 0x61}, {0xA017, 0xF1}, {0xA018, 0x26}, {0xA019, 0x6A}, {0xA01A, 0x87},
		{0xA01B, 0x69}, {0xA01C, 0xFF}, {0xA01D, 0x3F}, {0xA01E, 0x0E}, {0xA01F, 0x41}, {0xA020, 0x85},
		{0xA021, 0x61}, {0xA022, 0xF1},
		{0xA0CB, 0xFF}, {0xA0CC, 0x3F}, {0xA0CD, 0x0E}, {0xA0CE, 0xF1},
		{0xFF87, 0x00}, {0xFF9A, 0x10}, {0xFF9B, 0x10}, {0xFF9C, 0x00}, {0xFF9D, 0x00}, {0xFF9E, 0x29},
		{0xFF9F, 0x00}, {0xFFA1, 0x00}, {0xFFA2, 0x00}, {0xFFA3, 0x00}, {0xFFA8, 0x00}, {0xFFA9, 0x00},
		{0xFFAA, 0x00}, {0xFFAB, 0x00}, {0xFFAC, 0x01}, {0xFFAD, 0x18}, {0xFFAE, 0x70}, {0xFFB0, 0xFF},
		{0xFFB8, 0x00}, {0xFFD8, 0x00}, {0xFFD9, 0xF8}, {0xFFDA, 0x00}, {0xFFDB, 0x00}, {0xFFE8, 0x00},
		{0xFFF4, 0xFF}, {0xFFF5, 0x00}, {0xFFF7, 0xFE}, {0xFFF8, 0x00}, {0xFFFC, 0xFF}, {0xFFFD, 0x00},
	});

	static_assert(std::ranges::is_sorted(default_register_table, {}, &reg_default_entry::addr));

	std::optional<usz> find_default_reg_index(u16 canonical_addr)
	{
		const auto it = std::ranges::lower_bound(default_register_table, canonical_addr, {}, &reg_default_entry::addr);
		if (it != default_register_table.end() && it->addr == canonical_addr)
		{
			return static_cast<usz>(it - default_register_table.begin());
		}
		return std::nullopt;
	}
}

nfc_reader::nfc_reader()
	: m_buzzer(std::make_unique<buzzer_player>())
{
	m_tx_buffer.reserve(300);
	m_exec_response.reserve(300);
	static_assert(default_register_table.size() == reg_table_size);
	for (usz i = 0; i < reg_table_size; ++i)
	{
		m_reg_values[i] = default_register_table[i].val;
	}
}

nfc_reader::~nfc_reader()
{
	stop_worker();
	if (m_pcsc)
	{
		m_pcsc->close();
		m_pcsc.reset();
	}
	m_pcsc_active.store(false, std::memory_order_release);
	if (m_buzzer)
	{
		m_buzzer->stop();
	}
	reset_card_session();
	m_exec_card_info.clear();
	if (!m_exec_response.empty())
	{
		std::memset(m_exec_response.data(), 0, m_exec_response.size());
		m_exec_response.clear();
	}
	if (!m_tx_buffer.empty())
	{
		std::memset(m_tx_buffer.data(), 0, m_tx_buffer.size());
		m_tx_buffer.clear();
	}
}

void nfc_reader::reset_device_session_locked(std::string_view active_name)
{
	m_worker_device_name = active_name;
	m_fake_rf_off = false;
	m_worker_hint_preload_key = false;
	m_worker_hint_prefetch_sector_block.reset();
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
		m_min_worker_task_id.store(cutoff_seq, std::memory_order_release);
		m_pending_activation_id = 0;
		m_aborted_activation_id.store(0, std::memory_order_release);
		reset_tx_buffer_locked();
	}
	{
		std::lock_guard dev_lock(m_device_mutex);
		m_device_switch_pending.store(false, std::memory_order_release);
		m_device_name = pcsc_driver::fake_reader_name;
		m_pcsc_active.store(false, std::memory_order_release);
		m_pcsc_mode.store(false, std::memory_order_release);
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
	const bool defer_close = old_pcsc && m_worker_running.load(std::memory_order_acquire);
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

void nfc_reader::apply_requested_device_locked()
{
	std::string target_name;
	std::shared_ptr<pcsc_driver> old_pcsc;
	{
		std::lock_guard dev_lock(m_device_mutex);
		m_device_switch_pending.store(false, std::memory_order_release);
		target_name = m_device_name;
		if (target_name == m_worker_device_name)
		{
			return;
		}
		m_pcsc_active.store(false, std::memory_order_release);
		old_pcsc = std::move(m_pcsc);
	}

	if (old_pcsc)
	{
		old_pcsc->close();
		old_pcsc.reset();
	}

	reset_device_session_locked(target_name);
	if (target_name == pcsc_driver::fake_reader_name)
	{
		return;
	}

	auto new_pcsc = std::make_shared<pcsc_driver>();
	{
		std::lock_guard dev_lock(m_device_mutex);
		if (m_device_name != target_name)
		{
			return;
		}
		m_opening_pcsc = new_pcsc;
	}

	m_last_device_open_attempt = std::chrono::steady_clock::now();
	const bool opened = new_pcsc->open(target_name);
	if (!opened)
	{
		// Allow automatic retry once an external claim releases or reader recovers without needing a switch to Fake
		m_worker_device_name = pcsc_driver::fake_reader_name;
	}
	std::shared_ptr<pcsc_driver> stale_pcsc;
	{
		std::lock_guard dev_lock(m_device_mutex);
		m_opening_pcsc.reset();
		if (opened && m_device_name == target_name)
		{
			m_pcsc = std::move(new_pcsc);
			m_pcsc_active.store(true, std::memory_order_release);
		}
		else if (opened)
		{
			stale_pcsc = std::move(new_pcsc);
		}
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
	// Parses PN532 InListPassiveTarget InitiatorData UID (stripping Cascade Tag 0x88 per UM0701-02 §7.3.5)
	// and checks whether the target UID matches it as a prefix.
	bool matches_type_a_uid_filter(std::span<const u8> init_data, std::span<const u8> uid)
	{
		if (init_data.empty())
		{
			return true;
		}

		// Strip ISO/IEC 14443-3 Cascade Tag (0x88) prefixes from UM0701-02 §7.3.5 InitiatorData
		std::array<u8, 10> req_uid{};
		usz req_len = 0;
		if (init_data.size() >= 2 && init_data.size() <= 8 && init_data[0] == 0x88 && uid.size() >= 7)
		{
			req_len = init_data.size() - 1;
			std::memcpy(req_uid.data(), init_data.data() + 1, req_len);
		}
		else if (init_data.size() == 12 && init_data[0] == 0x88 && init_data[4] == 0x88 && uid.size() >= 10)
		{
			std::memcpy(req_uid.data(), init_data.data() + 1, 3);
			std::memcpy(req_uid.data() + 3, init_data.data() + 5, 7);
			req_len = 10;
		}
		else
		{
			req_len = std::min(init_data.size(), req_uid.size());
			std::memcpy(req_uid.data(), init_data.data(), req_len);
		}

		if (uid.size() < req_len)
		{
			return false;
		}
		return std::memcmp(uid.data(), req_uid.data(), req_len) == 0;
	}

	constexpr std::array<u8, 6> default_iso14443_4_ats = {0x06, 0x75, 0x77, 0x81, 0x02, 0x80};
	constexpr std::array<u8, 8> default_felica_pmm = {0x03, 0x00, 0x4B, 0x02, 0x4F, 0x49, 0x8A, 0x8A};
	constexpr std::chrono::milliseconds prefetch_yield_delay{2};
	constexpr std::chrono::milliseconds device_open_retry_interval{50};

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
			// PN532 UM0701-02 §7.3.8 & PN532/C1 §8.6.20.13: Cmd + Addr + 6B Key + 4B UID = 12 bytes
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

	// Appends ISO/IEC 14443-4 Type A ATS bytes ([TL] [T0] ...) to a PN532 TargetData buffer.
	void append_iso14443_4_ats(std::vector<u8>& resp, const pcsc_card_info& card_info)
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
			resp.push_back(static_cast<u8>(2 + hist_len));
			resp.push_back(0x08);
			resp.insert(resp.end(), card_info.historical_bytes.begin(), card_info.historical_bytes.begin() + hist_len);
			return;
		}

		resp.insert(resp.end(), default_iso14443_4_ats.begin(), default_iso14443_4_ats.end());
	}

	// Appends ISO/IEC 14443-3B TargetData ([Tg] [ATQB(12B)] [ATTRIB_RES len] [ATTRIB_RES]) per UM0701-02 §7.3.5.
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

	// Canonicalizes dual-mapped CIU Page 0 SFRs (0xFFD1..0xFFEF) to XRAM addresses (0x6331..0x633E).
	constexpr u16 canonicalize_register_address(u16 address)
	{
		// SFR D1h..D6h (CIU_Command .. CIU_Error) <-> XRAM 6331h..6336h
		if (address >= 0xFFD1 && address <= 0xFFD6)
		{
			return 0x6330 + (address - 0xFFD0);
		}

		// SFR DFh (CIU_Status1) <-> XRAM 6337h
		if (address == 0xFFDF)
		{
			return 0x6337;
		}

		// SFR E9h..EFh (CIU_Status2 .. CIU_Coll) <-> XRAM 6338h..633Eh
		if (address >= 0xFFE9 && address <= 0xFFEF)
		{
			return 0x6330 + (address - 0xFFE1);
		}

		return address;
	}

	// Validates whether an address (either XRAM or accessible SFR per UM0701-02 Table 14 / PN532/C1 Table 289) is valid.
	// Unrecognized SFR addresses result in a Syntax Error frame according to UM0701-02 §7.2.4 & §7.2.5.
	constexpr bool is_valid_register_address(u16 address)
	{
		if ((address & 0xFF00) != 0xFF00)
		{
			return true;
		}

		switch (static_cast<u8>(address & 0xFF))
		{
		// UM0701-02 Table 14 accessible SFRs
		case 0x87: // PCON
		case 0x9A: // RWL
		case 0x9B: // TWL
		case 0x9C: // FIFOFS
		case 0x9D: // FIFOFF
		case 0x9E: // SFF
		case 0x9F: // FIT
		case 0xA1: // FITEN
		case 0xA2: // FDATA
		case 0xA3: // FSIZE
		case 0xA8: // IE0
		case 0xA9: // SPIcontrol
		case 0xAA: // SPIstatus
		case 0xAB: // HSU_STA
		case 0xAC: // HSU_CTR
		case 0xAD: // HSU_PRE
		case 0xAE: // HSU_CNT
		case 0xB0: // P3
		case 0xB8: // IP0
		case 0xE8: // IEN1 / IE1
		case 0xF4: // P7CFGA
		case 0xF5: // P7CFGB
		case 0xF7: // P7
		case 0xF8: // IP1
		case 0xFC: // P3CFGA
		case 0xFD: // P3CFGB
		// Dual-mapped CIU Page 0 SFRs (PN532/C1 Table 289: D1..D6, DF, E9..EF)
		case 0xD1: // CIU_Command
		case 0xD2: // CIU_CommIEn
		case 0xD3: // CIU_DivIEn
		case 0xD4: // CIU_CommIrq
		case 0xD5: // CIU_DivIrq
		case 0xD6: // CIU_Error
		case 0xDF: // CIU_Status1
		case 0xE9: // CIU_Status2
		case 0xEA: // CIU_FIFOData
		case 0xEB: // CIU_FIFOLevel
		case 0xEC: // CIU_WaterLevel
		case 0xED: // CIU_Control
		case 0xEE: // CIU_BitFraming
		case 0xEF: // CIU_Coll
		// I2C peripheral SFRs (PN532/C1 Table 289: D8..DB)
		case 0xD8: // I2CCON
		case 0xD9: // I2CSTA
		case 0xDA: // I2CDAT
		case 0xDB: // I2CADR
			return true;
		default:
			return false;
		}
	}

	constexpr bool has_valid_reg_addrs(std::span<const u8> args, usz stride)
	{
		for (usz i = 0; i + 1 < args.size(); i += stride)
		{
			const u16 addr = (static_cast<u16>(args[i]) << 8) | args[i + 1];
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
	const u16 canonical_addr = canonicalize_register_address(address);

	u8 val = 0x00;
	if (const auto idx = find_default_reg_index(canonical_addr))
	{
		val = m_reg_values[*idx];
	}
	else
	{
		const auto it = std::ranges::find(m_extra_registers, canonical_addr, &std::pair<u16, u8>::first);
		if (it == m_extra_registers.end())
		{
			return 0x00;
		}
		val = it->second;
	}

	switch (canonical_addr)
	{
	case 0x6103:
		// Bits 5 (pad_I1) and 3 (pad_I0) reflect fixed 0 hardware interface pins
		val &= ~0x28;
		break;
	case 0x6304:
	case 0x6305:
		// Bit 2: CheckRF / InitialRFOn is write-only, always reads 0 (PN532/C1 Tables 210, 212)
		val &= ~0x04;
		break;
	case 0x6334:
	case 0x6335:
	case 0x633A:
	case 0x633D:
	case 0xFF9F:
		// Bit 7: Set1 / Set2 / FlushBuffer / StartSend / Reset is write-only (PN532/C1 Tables 184, 186, 196, 202, 289)
		val &= 0x7F;
		break;
	case 0x633C:
		// Bits 7 (TStopNow) and 6 (TStartNow) are write-only, always read 0 (PN532/C1 Table 200)
		val &= 0x3F;
		break;
	default:
		break;
	}
	return val;
}

void nfc_reader::write_register_value(u16 address, u8 value)
{
	const u16 canonical_addr = canonicalize_register_address(address);

	// Discard write attempts to read-only hardware registers (PN532/C1 Table 288 & 289)
	switch (canonical_addr)
	{
	case 0x6105: // Data_rng
	case 0x6204: // PCR Status
	case 0x6311: // CIU_CRCResultMSB
	case 0x6312: // CIU_CRCResultLSB
	case 0x631E: // CIU_TCounterVal_hi
	case 0x631F: // CIU_TCounterVal_lo
	case 0x6325: // CIU_TestBus
	case 0x6327: // CIU_Version
	case 0x632B: // CIU_TestADC
	case 0x6336: // CIU_Error / SFR D6h
	case 0x6337: // CIU_Status1 / SFR DFh
	case 0xFF9C: // FIFOFS
	case 0xFF9D: // FIFOFF
	case 0xFFAA: // SPIstatus
	case 0xFFD9: // I2CSTA
		return;
	default:
		break;
	}

	const auto idx = find_default_reg_index(canonical_addr);
	const u8 current = idx ? m_reg_values[*idx] : 0x00;

	// Write-mask and field protection for partially writable registers
	switch (canonical_addr)
	{
	case 0x6103: value &= 0x87; break;
	case 0x6104: value &= 0x01; break;
	case 0x6106: value = (current & ~0x56) | (value & 0x56); break;
	case 0x6109: value = (current & ~0x1F) | (value & 0x1F); break;
	case 0x610A: value &= 0x07; break;
	case 0x610C: value = (current & ~0x3F) | (value & 0x3F); break;
	case 0x610E: value = (current & ~0x03) | (value & 0x03); break;
	case 0x6200: value &= 0x03; break;
	case 0x6201: value = (current & ~0x08) | (value & 0x08); break;
	case 0x6202: value = ((value & 0x40) ? (current & 0x40) : 0x00) | (value & 0x17); break;
	case 0x6203: value = 0xC0 | (value & 0x03); break;
	case 0x6205: value &= 0xFB; break;
	case 0x6308:
	case 0x633D: value &= 0xF7; break;
	case 0x630D:
	case 0x6332: value &= 0x7F; break;
	case 0x630E: value &= 0xDF; break;
	case 0x6318:
	case 0x6319:
	case 0x6329:
	case 0x632A:
	case 0x6331:
	case 0x633B:
	case 0xFFFD: value &= 0x3F; break;
	case 0x6326: value = (current & ~0x0F) | (value & 0x0F); break;
	case 0x632F: value &= 0x10; break;
	case 0x6330: value &= 0x8F; break;
	case 0x6333: value &= 0x1F; break;
	case 0x6334: value = (value & 0x80) ? (current | (value & 0x7F)) : (current & ~(value & 0x7F)); break;
	case 0x6335: value = (value & 0x80) ? (current | (value & 0x1F)) : (current & ~(value & 0x1F)); break;
	case 0x6338:
	case 0x633E: value = (current & 0x7F) | (value & 0x80); break;
	case 0x633A:
		if (value & 0x80)
		{
			value = 0x00;
		}
		else
		{
			return;
		}
		break;
	case 0x633C: value = (current & 0x07) | (value & 0xF0); break;
	case 0xFF9E: value = (current & 0x7F) | (value & 0x80); break;
	case 0xFF9F: value = (value & 0x80) ? 0x00 : (value & 0x3F); break;
	case 0xFFAB: value = (value & 0x80) ? (current | (value & 0x7F)) : (current & ~(value & 0x7F)); break;
	case 0xFFB0:
		m_gpio_p3 = value & 0x3F;
		value = 0xC0 | m_gpio_p3;
		break;
	case 0xFFF7:
		m_gpio_p7 = value & 0x06;
		value = 0xF8 | (current & 0x01) | (value & 0x06);
		break;
	case 0xFFF4: value = 0xF8 | (value & 0x07); break;
	case 0xFFF5: value &= 0x07; break;
	case 0xFFFC: value = 0xC0 | (value & 0x3F); break;
	default:
		break;
	}

	if (idx)
	{
		m_reg_values[*idx] = value;
		return;
	}

	for (auto& [addr, extra_val] : m_extra_registers)
	{
		if (addr == canonical_addr)
		{
			extra_val = value;
			return;
		}
	}
	m_extra_registers.emplace_back(canonical_addr, value);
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

bool nfc_reader::verify_request(std::span<const u8> in)
{
	if (in.size() < ack_frame.size())
	{
		return false;
	}

	if (!std::equal(start_code.begin(), start_code.end(), in.begin()))
	{
		return false;
	}

	if (std::equal(ack_frame.begin(), ack_frame.end(), in.begin()) ||
		std::equal(nack_frame.begin(), nack_frame.end(), in.begin())) // Further checks are not applicable for ACK and NACK, so simply return true
	{
		return true;
	}

	if (in.size() < sizeof(frame_header))
	{
		return false;
	}

	usz tfi_offset = 0; // TFI is the last byte of either header
	usz len = 0;
	u8 len_checksum = 0;
	frame_identifier tfi{};

	if (is_extended_frame(in)) // Extended Information Frame
	{
		if (in.size() < sizeof(extended_frame_header))
		{
			return false;
		}

		const auto header = read_from_ptr<extended_frame_header>(in);
		tfi_offset = offsetof(extended_frame_header, tfi);
		len = header.len;
		len_checksum = static_cast<u8>((len >> 8) + (len & 0xFF) + header.lcs);
		tfi = header.tfi;
	}
	else // Normal Information Frame
	{
		const auto header = read_from_ptr<frame_header>(in);
		tfi_offset = offsetof(frame_header, tfi);
		len = header.len;
		len_checksum = static_cast<u8>(header.len + header.lcs);
		tfi = header.tfi;
	}

	// len covers TFI + data, followed by DCS
	if (len < 2 || len_checksum != 0x00 || tfi != frame_identifier::to_device || in.size() < tfi_offset + len + sizeof(frame_footer::dcs))
	{
		return false;
	}

	// TFI + data + DCS
	u8 data_checksum = 0;
	for (usz i = tfi_offset; i < tfi_offset + len + 1; ++i)
	{
		data_checksum += in[i];
	}

	return data_checksum == 0x00;
}

void nfc_reader::build_prefixed_response(std::span<const u8> prefix, std::span<const u8> in)
{
	auto& out = m_exec_response;
	const bool strip_ambles = remove_pre_and_postamble();
	const usz prefix_size = prefix.size();
	const usz in_size = in.size();
	const usz payload_size = prefix_size + in_size;
	const bool in_place = !in.empty() && in.data() == out.data() && in_size == out.size();

	if (!in_place && !out.empty())
	{
		std::memset(out.data(), 0, out.size());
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
		header.len = static_cast<u16>(total_len);
		header.lcs = static_cast<u8>(0x00 - ((total_len >> 8) + (total_len & 0xFF)));
		const auto bytes = to_bytes(header);
		std::memcpy(out.data() + hdr_offset, bytes.data(), bytes.size());
	}
	else // Normal Information Frame
	{
		frame_header header{};
		header.len = static_cast<u8>(total_len);
		header.lcs = static_cast<u8>(0x00 - total_len);
		const auto bytes = to_bytes(header);
		std::memcpy(out.data() + hdr_offset, bytes.data(), bytes.size());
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

	// Extensible classification point for future simulated card types (FeliCa, ISO14443-4, Type B, Jewel, DEP)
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
	else if (card_t == card_type::mifare_classic && is_7byte_classic_uid(card))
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
		if (next_val < INT32_MIN || next_val > INT32_MAX)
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

void nfc_reader::build_status_response(u8 res, status err)
{
	if (err != status::success)
	{
		m_last_error = static_cast<u8>(err);
	}
	build_response({res, static_cast<u8>(err)});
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
	m_initiator_state = initiator_target_state::selected;
	m_tg1_br = br;
	m_tg1_type = type;
}

void nfc_reader::reset_target_state()
{
	reset_card_session();
	m_exec_card_info.clear();
	m_ul_auth_fail_count = 0;
	m_target_state = 0x00;
	m_tg1_br = 0x00;
	m_tg1_type = 0x00;
	m_initiator_state = initiator_target_state::released;
	// Preserve m_card_info_cached across logical resets and protocol-mismatch polls;
	// PC/SC event counters, ATR checks, and RF-off disconnects handle physical swaps/removals.
}

void nfc_reader::enter_standby_mode(const std::shared_ptr<pcsc_driver>& pcsc)
{
	// PN532 UM0701-02 §3.1.3.2 Standby mode (Fig 3 / Table 6):
	// Only issue physical 3700F RF-off escape (0x96 00) when bCPUPowerMode @0x02FC is Power Down (0x02).
	// RF status register (CIU_TxControl 0x6304) is only directly modified by RFConfiguration.
	if (pcsc && pcsc->is_open() && read_register_value(0x02FC) == 0x02)
	{
		m_worker_hint_preload_key = false;
		pcsc->set_rf_field(false);
	}
}

u8 nfc_reader::extract_cmd_byte(std::span<const u8> frame)
{
	const usz hdr_off = is_extended_frame(frame) ? sizeof(extended_frame_header) : sizeof(frame_header);
	return (frame.size() > hdr_off) ? frame[hdr_off] : 0xFF;
}

void nfc_reader::append_type_a_target_data(u8 tg, u16 atqa_wire, u8 sak, std::span<const u8> uid, std::span<const u8> ats)
{
	m_exec_response.reserve(m_exec_response.size() + 5 + uid.size() + ats.size());
	m_exec_response.push_back(tg);
	m_exec_response.push_back(static_cast<u8>(atqa_wire >> 8));   // SENS_RES MSB on PN532 bus = ATQA byte 0
	m_exec_response.push_back(static_cast<u8>(atqa_wire & 0xFF)); // SENS_RES LSB on PN532 bus = ATQA byte 1
	m_exec_response.push_back(sak);
	m_exec_response.push_back(static_cast<u8>(uid.size()));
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
		m_exec_response.push_back(static_cast<u8>(*sys_code >> 8));
		m_exec_response.push_back(static_cast<u8>(*sys_code & 0xFF));
	}
}

void nfc_reader::begin_target_response(u8 res, std::optional<u8> autopoll_type)
{
	if (autopoll_type)
	{
		m_exec_response.assign({res, 0x01, *autopoll_type, 0x00});
	}
	else
	{
		m_exec_response.assign({res, 0x01});
	}
}

void nfc_reader::finalize_target_response(std::optional<u8> autopoll_type)
{
	if (autopoll_type)
	{
		m_exec_response[3] = static_cast<u8>(m_exec_response.size() - 4);
	}
	build_response(m_exec_response);
}

void nfc_reader::finish_no_target_found(u8 res, const std::shared_ptr<pcsc_driver>& pcsc)
{
	reset_pcsc_session(pcsc);
	reset_target_state();
	// PN532 UM0701-02 §3.1.3.2 & §3.1.3.10: Return to Standby; physical RF off only if bCPUPowerMode == Power Down (0x02)
	enter_standby_mode(pcsc);
	build_response({res, 0x00});
}

void nfc_reader::finish_type_a_activation(u8 res, const pcsc_card_info& card_info, bool append_ats, const std::shared_ptr<pcsc_driver>& pcsc, std::optional<u8> autopoll_type)
{
	reset_pcsc_session(pcsc);
	activate_target_state(0x00, 0x00);

	begin_target_response(res, autopoll_type);
	const u16 atqa_wire = static_cast<u16>(((card_info.atqa & 0xFF) << 8) | (card_info.atqa >> 8));
	append_type_a_target_data(0x01, atqa_wire, card_info.sak, card_info.uid);
	if (append_ats)
	{
		append_iso14443_4_ats(m_exec_response, card_info);
	}
	finalize_target_response(autopoll_type);
}

bool nfc_reader::finish_type_b_activation(u8 res, const pcsc_card_info& card_info, const std::shared_ptr<pcsc_driver>& pcsc, std::optional<u8> autopoll_type)
{
	begin_target_response(res, autopoll_type);
	if (!append_type_b_target(m_exec_response, 0x01, card_info.uid, card_info.historical_bytes))
	{
		return false;
	}

	reset_pcsc_session(pcsc);
	activate_target_state(0x00, 0x00);
	finalize_target_response(autopoll_type);
	return true;
}

void nfc_reader::finish_fake_type_a_activation(u8 res, card_type card_t, std::span<const u8> card, std::span<const u8> uid_bytes, std::optional<u8> autopoll_type)
{
	reset_card_session(); // Reset Crypto1/auth state for new card activation
	activate_target_state(0x00, 0x00);

	u16 atqa_wire = 0x4400;
	u8 sak = 0x00;
	if (card_t != card_type::mifare_ultralight)
	{
		const bool is_4k = is_4k_card(card);
		const bool is_7b = (uid_bytes.size() == 7);
		sak = is_4k ? 0x18 : ((!is_7b && card.size() >= 8 && card[5] != 0) ? card[5] : 0x08);
		atqa_wire = is_4k ? 0x0200 : 0x0400;
		if (!is_7b && card.size() >= 8 && (card[6] != 0 || card[7] != 0))
		{
			atqa_wire = static_cast<u16>((card[6] << 8) | card[7]);
		}
		else if (is_7b)
		{
			atqa_wire |= 0x4000; // MF1S50YYX Table 11: 0x4400 (1K 7B), 0x4200 (4K 7B)
		}
	}

	begin_target_response(res, autopoll_type);
	append_type_a_target_data(0x01, atqa_wire, sak, uid_bytes);
	finalize_target_response(autopoll_type);
}

bool nfc_reader::handle_ultralight_exchange(u8 res, std::span<const u8> data_out, std::vector<u8>& card)
{
	const bool is_raw_thru = (res == response_code(command_code::in_communicate_thru));
	const auto fail_ul_timeout = [&]() -> bool
	{
		// MF0ULX1 §8.4.4/§8.4.5 & PN532/C1 §8.6.20.13: Unexpected frames drop ACTIVE/AUTHENTICATED state with no answer -> timeout (0x01)
		reset_card_session();
		build_status_response(res, status::timeout);
		return true;
	};

	// UM0701-02 §7.3.8: InDataExchange only permits standard MIFARE command codes and exact lengths
	if (!is_raw_thru && validate_mifare_in_data_exchange(data_out) != mifare_frame_check::ok)
	{
		build_response();
		return true;
	}
	if (data_out.empty())
	{
		return fail_ul_timeout();
	}

	const u8 total_pages = static_cast<u8>(card.size() / 4);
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
			return true;
		}
		break;
	}
	case 0x1B: // PWD_AUTH (MF0ULX1 §10.7)
	{
		if (data_out.size() != 5)
		{
			return fail_ul_timeout();
		}
		if (!is_ev1 || (authlim != 0 && m_ul_auth_fail_count >= authlim))
		{
			return fail_ul_timeout();
		}

		const usz pwd_off = static_cast<usz>(pwd_page) * 4;
		if (std::memcmp(data_out.data() + 1, card.data() + pwd_off, 4) == 0)
		{
			m_ul_authenticated = true;
			m_ul_auth_fail_count = 0;
			const usz pack_off = static_cast<usz>(pack_page) * 4;
			build_response({res, static_cast<u8>(status::success), card[pack_off], card[pack_off + 1]});
			return true;
		}
		if (authlim != 0)
		{
			++m_ul_auth_fail_count;
		}
		return fail_ul_timeout();
	}
	case static_cast<u8>(mifare_cmd::read_16_bytes): // 0x30 READ (4 pages with roll-over)
	{
		if (data_out.size() != 2)
		{
			return fail_ul_timeout();
		}
		const u8 page = data_out[1];
		if (page >= total_pages)
		{
			return fail_ul_timeout();
		}

		u8 wrap_pages = total_pages;
		if (is_ev1 && prot && !m_ul_authenticated && auth0 < total_pages)
		{
			if (page >= auth0)
			{
				return fail_ul_timeout();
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
		return true;
	}
	case 0x3A: // FAST_READ (MF0ULX1 §10.3)
	{
		if (data_out.size() != 3)
		{
			return fail_ul_timeout();
		}
		const u8 start_page = data_out[1];
		const u8 end_page = data_out[2];
		if (!is_ev1 || start_page > end_page || end_page >= total_pages ||
			(prot && !m_ul_authenticated && end_page >= auth0))
		{
			return fail_ul_timeout();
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
		return true;
	}
	case 0x39: // READ_CNT (MF0ULX1 §10.8)
	{
		if (data_out.size() != 2 || !is_ev1 || data_out[1] >= 3)
		{
			return fail_ul_timeout();
		}

		// Fake UL dumps do not store the 3 hardware 24-bit monotonic counters separately
		build_response({res, static_cast<u8>(status::success), 0x00, 0x00, 0x00});
		return true;
	}
	case 0x3C: // READ_SIG (MF0ULX1 §10.4)
	{
		if (data_out.size() != 2 || !is_ev1 || data_out[1] != 0x00)
		{
			return fail_ul_timeout();
		}

		// Return 32-byte placeholder ECC signature (not stored in raw 80B/164B UL dumps)
		m_exec_response.assign(34, 0x00);
		m_exec_response[0] = res;
		m_exec_response[1] = static_cast<u8>(status::success);
		build_response(m_exec_response);
		return true;
	}
	case 0x3E: // CHECK_TEARING_EVENT (MF0ULX1 §10.10)
	{
		if (data_out.size() != 2 || !is_ev1 || data_out[1] >= 3)
		{
			return fail_ul_timeout();
		}

		build_response({res, static_cast<u8>(status::success), 0xBD});
		return true;
	}
	case static_cast<u8>(mifare_cmd::write_4_bytes):  // 0xA2 WRITE (4B)
	case static_cast<u8>(mifare_cmd::write_16_bytes): // 0xA0 COMPATIBILITY_WRITE (16B -> first 4B)
	{
		// MF0ULX1 §10.5: COMPATIBILITY_WRITE (0xA0) is a 2-phase InDataExchange protocol, not a single-frame InCommunicateThru exchange
		if (is_raw_thru && cmd == static_cast<u8>(mifare_cmd::write_16_bytes))
		{
			return fail_ul_timeout();
		}
		const usz expected_len = (cmd == static_cast<u8>(mifare_cmd::write_4_bytes)) ? 6 : 18;
		if (data_out.size() != expected_len)
		{
			return fail_ul_timeout();
		}

		const u8 page = data_out[1];
		if (page < 2 || page >= total_pages ||
			(is_ev1 && !m_ul_authenticated && page >= auth0) ||
			(is_ev1 && cfglck && (page == cfg0_page || page == cfg1_page)))
		{
			return fail_ul_timeout();
		}

		// Static lock checks (Page 2 bytes 2..3)
		const u8 lock0 = card[10];
		const u8 lock1 = card[11];
		if ((page == 3 && (lock0 & 0x08)) ||
			(page >= 4 && page <= 7 && (lock0 & (1 << page))) ||
			(page >= 8 && page <= 15 && (lock1 & (1 << (page - 8)))))
		{
			return fail_ul_timeout();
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
				return fail_ul_timeout();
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
		return true;
	}
	default:
		// MIFARE Classic Auth B (0x61), Value Block ops (0xC0/0xC1/0xC2/0xB0), and other unsupported opcodes
		break;
	}

	return fail_ul_timeout();
}

bool nfc_reader::handle_fake_classic_exchange(u8 res, std::span<const u8> data_out, bool is_raw_thru, std::vector<u8>& card)
{
	const auto fail_exchange = [&](status st, bool force_reset = false) -> bool
	{
		if (is_raw_thru || force_reset)
		{
			reset_card_session();
		}
		build_status_response(res, is_raw_thru ? status::timeout : st);
		return true;
	};

	if (validate_mifare_in_data_exchange(data_out) != mifare_frame_check::ok)
	{
		if (is_raw_thru)
		{
			return fail_exchange(status::timeout);
		}
		build_response(); // UM0701-02 §7.3.8: Syntax error on unknown MIFARE Cmd or invalid length
		return true;
	}

	const u8 cmd = data_out[0];
	const u8 block = data_out[1];
	const usz total_blocks = is_4k_card(card) ? mifare_4k_blocks : mifare_1k_blocks;

	// UM0701-02 §7.3.9: InCommunicateThru sends single raw frames without 2-phase MIFARE write/value protocol handling
	if (is_raw_thru && (cmd == static_cast<u8>(mifare_cmd::write_16_bytes) || is_mifare_value_op(cmd)))
	{
		return fail_exchange(status::timeout);
	}

	switch (cmd)
	{
	case static_cast<u8>(mifare_cmd::auth_key_a):
	case static_cast<u8>(mifare_cmd::auth_key_b):
	{
		// UM0701-02 §7.3.9: InCommunicateThru does not perform Crypto1 authentication
		if (is_raw_thru)
		{
			return fail_exchange(status::timeout);
		}

		if (block >= total_blocks)
		{
			return fail_exchange(status::mifare_auth_error, true);
		}

		const auto info = get_mifare_block_info(block);
		const auto trailer = get_block_span(card, info.trailer_block);

		// MF1S503x Section 8.6.2: Corrupt access bits lock the entire sector
		if (!are_sector_access_bits_valid(trailer))
		{
			return fail_exchange(status::mifare_auth_error, true);
		}

		const auto card_uid = get_card_uid(card);
		if (!card_uid || !std::equal(card_uid->begin(), card_uid->end(), data_out.begin() + 8))
		{
			return fail_exchange(status::mifare_auth_error, true);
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
			return true;
		}
		return fail_exchange(status::mifare_auth_error, true);
	}
	case static_cast<u8>(mifare_cmd::read_16_bytes):
	{
		const auto check = check_mifare_block_access(card, block, true, true);
		if (!check.ok())
		{
			return fail_exchange(check.error, true);
		}

		if (!check.info.is_trailer)
		{
			if (!is_mifare_data_access_allowed(cmd, check.c, m_authenticated_key))
			{
				return fail_exchange(status::mifare_auth_error, true);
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
		return true;
	}
	case static_cast<u8>(mifare_cmd::write_16_bytes):
	{
		const auto check = check_mifare_block_access(card, block, true, false);
		if (!check.ok())
		{
			return fail_exchange(check.error, true);
		}

		if (!check.info.is_trailer)
		{
			if (!is_mifare_data_access_allowed(cmd, check.c, m_authenticated_key))
			{
				return fail_exchange(status::mifare_auth_error, true);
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
				return fail_exchange(status::mifare_auth_error, true);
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
		return true;
	}
	case static_cast<u8>(mifare_cmd::write_4_bytes):
	{
		// MIFARE Classic does not support 4-byte WRITE (0xA2) -> timeout (0x01) + reset session
		return fail_exchange(status::timeout, true);
	}
	case static_cast<u8>(mifare_cmd::increment):
	case static_cast<u8>(mifare_cmd::decrement):
	case static_cast<u8>(mifare_cmd::restore):
	{
		const auto check = check_mifare_block_access(card, block, false, false);
		if (!check.ok())
		{
			return fail_exchange(check.error);
		}

		if (!is_mifare_data_access_allowed(cmd, check.c, m_authenticated_key) ||
			!stage_mifare_transfer_buffer(cmd, block, std::span<const u8>(card.data() + check.offset, mifare_block_size), data_out))
		{
			return fail_exchange(status::mifare_auth_error);
		}

		build_response({res, static_cast<u8>(status::success)});
		return true;
	}
	case static_cast<u8>(mifare_cmd::transfer):
	{
		if (!m_transfer_buffer_valid)
		{
			return fail_exchange(status::mifare_auth_error);
		}

		const auto check = check_mifare_block_access(card, block, false, false);
		if (!check.ok())
		{
			return fail_exchange(check.error);
		}

		if (!is_mifare_data_access_allowed(cmd, check.c, m_authenticated_key))
		{
			return fail_exchange(status::mifare_auth_error);
		}

		std::memcpy(card.data() + check.offset, m_transfer_buffer.data(), mifare_block_size);

		// In MIFARE Classic hardware (MF1S503x §8.6.2.1), the transfer buffer retains its content
		// until overwritten by another Increment, Decrement or Restore command.
		build_response({res, static_cast<u8>(status::success)});
		return true;
	}
	default:
		build_response();
		return true;
	}
}

nfc_reader::mifare_check_result nfc_reader::check_mifare_block_access(std::span<const u8> card, u8 block, bool allow_trailer, bool allow_block_0) const
{
	const auto info = get_mifare_block_info(block);

	// Must be authenticated to the target block's sector before accessing card memory
	// (matches physical PN532 / Identiv 3700F returning 0x14 for OOR blocks in unauthenticated sectors)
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
	if (m_worker_running.load(std::memory_order_acquire))
	{
		return;
	}

	if (m_worker_thread.joinable())
	{
		m_worker_thread.join();
	}

	m_worker_hint_preload_key = false;
	m_worker_hint_prefetch_sector_block.reset();

	m_worker_stop.store(false, std::memory_order_release);
	m_worker_running.store(true, std::memory_order_release);
	m_worker_thread = std::thread([this]()
	{
		worker_loop();
	});
}

void nfc_reader::clear_task_queue_locked()
{
	for (auto& queued : m_task_queue)
	{
		if (!queued.frame.empty())
		{
			std::memset(queued.frame.data(), 0, queued.frame.size());
		}
	}
	m_task_queue.clear();
}

void nfc_reader::stop_worker()
{
	std::lock_guard lifecycle_lock(m_worker_lifecycle_mutex);
	if (!m_worker_running.load(std::memory_order_acquire) && !m_worker_thread.joinable())
	{
		return;
	}

	std::vector<std::shared_ptr<pcsc_driver>> pending_close;
	std::shared_ptr<pcsc_driver> active_closing;
	{
		std::lock_guard lock(m_task_mutex);
		m_worker_stop.store(true, std::memory_order_release);
		clear_task_queue_locked();
		while (!m_closing_pcsc_queue.empty())
		{
			pending_close.push_back(std::move(m_closing_pcsc_queue.front()));
			m_closing_pcsc_queue.pop_front();
		}
		active_closing = m_active_closing_pcsc;
		m_task_seq.store(0, std::memory_order_release);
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

	for (const auto& pc : pending_close)
	{
		if (pc)
		{
			pc->close();
		}
	}

	m_worker_hint_preload_key = false;
	m_worker_hint_prefetch_sector_block.reset();
	m_worker_running.store(false, std::memory_order_release);
}

void nfc_reader::worker_loop()
{
	std::vector<u8> dummy_card;
	while (true)
	{
		std::shared_ptr<pcsc_driver> close_pcsc;
		worker_task task;
		{
			std::unique_lock lock(m_task_mutex);
			m_task_cv.wait(lock, [this]()
			{
				return m_worker_stop.load(std::memory_order_acquire) || !m_closing_pcsc_queue.empty() || !m_task_queue.empty();
			});
			if (!m_closing_pcsc_queue.empty())
			{
				close_pcsc = std::move(m_closing_pcsc_queue.front());
				m_closing_pcsc_queue.pop_front();
				m_active_closing_pcsc = close_pcsc;
			}
			else
			{
				if (m_worker_stop.load(std::memory_order_acquire) && m_task_queue.empty())
				{
					break;
				}

				// Only skip obsolete non-mutating polling/status requests when newer commands arrived
				// Never skip an ACK-aborted activation command without running its RF-off cleanup below
				const u64 current_seq = m_task_seq.load(std::memory_order_acquire);
				const u64 aborted_id = m_aborted_activation_id.load(std::memory_order_acquire);
				while (m_task_queue.size() > 1 && m_task_queue.front().id < current_seq && m_task_queue.front().id > aborted_id)
				{
					const u8 front_cmd = extract_cmd_byte(m_task_queue.front().frame);
					const u8 next_cmd = extract_cmd_byte(m_task_queue[1].frame);
					const bool poll_superseded_by_poll =
						(front_cmd == static_cast<u8>(command_code::in_list_passive_target) || front_cmd == static_cast<u8>(command_code::in_auto_poll)) &&
						is_activation_command(next_cmd);
					if (front_cmd != static_cast<u8>(command_code::get_general_status) && !poll_superseded_by_poll)
					{
						break;
					}
					if (!m_task_queue.front().frame.empty())
					{
						std::memset(m_task_queue.front().frame.data(), 0, m_task_queue.front().frame.size());
					}
					m_task_queue.pop_front();
				}

				task = std::move(m_task_queue.front());
				m_task_queue.pop_front();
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

		{
			dummy_card.clear();
			std::lock_guard exec_lock(m_exec_mutex);
			if (m_device_switch_pending.load(std::memory_order_acquire) ||
				(m_pcsc_mode.load(std::memory_order_acquire) && !m_pcsc_active.load(std::memory_order_acquire) &&
				 std::chrono::steady_clock::now() - m_last_device_open_attempt >= device_open_retry_interval))
			{
				apply_requested_device_locked();
			}
			if (!m_pcsc_mode.load(std::memory_order_acquire) ||
				task.id <= m_min_worker_task_id.load(std::memory_order_acquire))
			{
				if (!task.frame.empty())
				{
					std::memset(task.frame.data(), 0, task.frame.size());
					task.frame.clear();
				}
				continue;
			}
			const bool task_is_activation = is_activation_command(extract_cmd_byte(task.frame));

			bool already_aborted = false;
			if (task_is_activation)
			{
				std::lock_guard buffer_lock(m_buffer_mutex);
				already_aborted = (task.id <= m_aborted_activation_id.load(std::memory_order_acquire));
			}

			m_worker_hint_prefetch_sector_block.reset();

			if (!already_aborted)
			{
				execute_command(task.frame, dummy_card, false);
			}
			if (!task.frame.empty())
			{
				std::memset(task.frame.data(), 0, task.frame.size());
				task.frame.clear();
			}

			bool cleanup_aborted_activation = false;
			bool response_committed = false;
			{
				std::lock_guard buffer_lock(m_buffer_mutex);
				const u64 latest_aborted = m_aborted_activation_id.load(std::memory_order_acquire);
				// Check m_task_seq while holding m_buffer_mutex so process_request cannot clear/increment between check and write
				if (!already_aborted && task.id == m_task_seq.load(std::memory_order_acquire) && !m_exec_response.empty())
				{
					if (m_response_offset == no_response_offset && m_tx_read_pos == m_tx_buffer.size())
					{
						// Host already consumed ACK; hand off response buffer without copying or losing capacity
						if (!m_tx_buffer.empty())
						{
							std::memset(m_tx_buffer.data(), 0, m_tx_buffer.size());
							m_tx_buffer.clear();
						}
						m_tx_buffer.swap(m_exec_response);
						m_tx_read_pos = 0;
						m_response_offset = 0;
					}
					else
					{
						m_response_offset = m_tx_buffer.size();
						m_tx_buffer.insert(m_tx_buffer.end(), m_exec_response.begin(), m_exec_response.end());
					}
					if (task.id == m_pending_activation_id)
					{
						m_pending_activation_id = 0;
					}
					response_committed = true;
				}
				else if (task_is_activation && task.id <= latest_aborted)
				{
					// Host ACK aborted this activation command before its response was committed (PN532 UM0701-02 §3.1.3.10)
					cleanup_aborted_activation = true;
					if (latest_aborted == task.id)
					{
						m_aborted_activation_id.store(0, std::memory_order_release);
					}
				}
				if (!m_exec_response.empty())
				{
					std::memset(m_exec_response.data(), 0, m_exec_response.size());
					m_exec_response.clear();
				}
			}

			if (cleanup_aborted_activation)
			{
				m_worker_hint_preload_key = false;
				const auto pcsc = m_pcsc_active.load(std::memory_order_acquire) ? get_pcsc() : nullptr;
				if (pcsc && pcsc->is_open())
				{
					pcsc->release_target(m_authenticated_sector >= 0);
				}
				reset_target_state();
				enter_standby_mode(pcsc);
			}
			else if (!m_worker_stop.load(std::memory_order_acquire) && m_pcsc_mode.load(std::memory_order_acquire))
			{
				// Keep preloading the proven key across aborted polling/cleanup until the queue drains
				const bool run_preload = m_worker_hint_preload_key;
				const bool run_prefetch = response_committed && m_worker_hint_prefetch_sector_block.has_value();
				if (run_preload || run_prefetch)
				{
					bool queue_empty = false;
					{
						std::unique_lock lock(m_task_mutex);
						if (!run_preload && run_prefetch && m_task_queue.empty() &&
							!m_worker_stop.load(std::memory_order_acquire) && m_pcsc_mode.load(std::memory_order_acquire))
						{
							// Yield briefly so back-to-back host commands can arrive before starting a speculative sector prefetch
							m_task_cv.wait_for(lock, prefetch_yield_delay, [this]()
							{
								return m_worker_stop.load(std::memory_order_acquire) ||
									!m_pcsc_mode.load(std::memory_order_acquire) ||
									!m_task_queue.empty();
							});
						}
						queue_empty = m_task_queue.empty();
					}
					if (queue_empty && m_pcsc_mode.load(std::memory_order_acquire))
					{
						const auto pcsc = m_pcsc_active.load(std::memory_order_acquire) ? get_pcsc() : nullptr;
						if (run_preload)
						{
							if (pcsc)
							{
								pcsc->preload_proven_mifare_key();
							}
							m_worker_hint_preload_key = false;
						}
						if (run_prefetch && pcsc)
						{
							pcsc->prefetch_proven_mifare_sector(*m_worker_hint_prefetch_sector_block);
						}
					}
				}
			}

			m_worker_hint_prefetch_sector_block.reset();
		}
	}
}

void nfc_reader::process_request(const std::vector<u8>& in, std::string_view device_name, std::vector<u8>& card, bool card_tapped)
{
	if (m_buzzer)
	{
		m_buzzer->check_device();
	}

	const auto start_it = std::search(in.begin(), in.end(), start_code.begin(), start_code.end());
	const std::span<const u8> frame{start_it, in.end()};

	if (!verify_request(frame))
	{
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

	// Host ACK confirms completed commands or aborts any in-flight command (PN532 UM0701-02 §6.2.1.4)
	if (std::equal(ack_frame.begin(), ack_frame.end(), frame.begin()))
	{
		std::lock_guard lock(m_buffer_mutex);
		// Store m_aborted_activation_id before ++m_task_seq so worker release-acquire sees the abort whenever it observes the new seq
		if (m_response_offset == no_response_offset && m_pending_activation_id != 0)
		{
			m_aborted_activation_id.store(m_pending_activation_id, std::memory_order_release);
			m_pending_activation_id = 0;
		}
		++m_task_seq;
		reset_tx_buffer_locked();
		return;
	}

	const std::string_view target_name = device_name.empty() ? pcsc_driver::fake_reader_name : device_name;
	if (target_name == pcsc_driver::fake_reader_name)
	{
		if (m_pcsc_mode.load(std::memory_order_acquire))
		{
			switch_to_fake_mode();
		}

		std::lock_guard exec_lock(m_exec_mutex);

		// Pure software emulation (Fake mode) is instantaneous (< 1 microsecond)
		execute_command(frame, card, card_tapped);
		std::lock_guard lock(m_buffer_mutex);
		++m_task_seq;
		reset_tx_buffer_locked();
		append_ack_to_tx();
		if (!m_exec_response.empty())
		{
			m_response_offset = m_tx_buffer.size();
			m_tx_buffer.insert(m_tx_buffer.end(), m_exec_response.begin(), m_exec_response.end());
			std::memset(m_exec_response.data(), 0, m_exec_response.size());
			m_exec_response.clear();
		}
		return;
	}

	{
		std::lock_guard dev_lock(m_device_mutex);
		if (m_device_name != target_name)
		{
			m_device_name = target_name;
			m_device_switch_pending.store(true, std::memory_order_release);
		}
		m_pcsc_mode.store(true, std::memory_order_release);
	}

	// Real hardware PC/SC reader mode:
	// 1. Immediately acknowledge the verified frame to the host (host will read ACK first without delay)
	// 2. Asynchronously open/switch the configured PC/SC reader and execute the command on the worker thread
	const u8 cmd = extract_cmd_byte(frame);
	// Allocate task_id while holding m_buffer_mutex so superseded checks cannot race with buffer reset
	u64 task_id = 0;
	{
		std::lock_guard lock(m_buffer_mutex);
		task_id = ++m_task_seq;
		m_pending_activation_id = is_activation_command(cmd) ? task_id : 0;
		reset_tx_buffer_locked();
		append_ack_to_tx();
	}
	{
		std::lock_guard lifecycle_lock(m_worker_lifecycle_mutex);
		ensure_worker_started_locked();
		std::lock_guard lock(m_task_mutex);
		m_task_queue.push_back({task_id, std::vector<u8>(frame.begin(), frame.end())});
		m_task_cv.notify_one();
	}
}

void nfc_reader::execute_command(std::span<const u8> frame, std::vector<u8>& card, bool card_tapped)
{
	m_exec_response.clear();

	const auto pcsc = get_pcsc();
	const bool is_pcsc = pcsc && pcsc->is_open();

	if (!is_pcsc)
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

	const bool is_extended = is_extended_frame(frame);
	const usz data_offset = is_extended ? sizeof(extended_frame_header) : sizeof(frame_header);
	const usz data_len = (is_extended ? static_cast<usz>(read_from_ptr<extended_frame_header>(frame).len) : static_cast<usz>(read_from_ptr<frame_header>(frame).len)) - 1; // Excluding TFI
	const std::span<const u8> payload = frame.subspan(data_offset, data_len); // data_offset + data_len boundary check is done in verify_request()

	// UM0701-02 §6.2.1.2 / §6.2.2.2-c: Maximum packet data excluding TFI is 264 bytes (265 bytes with TFI included)
	if (payload.empty() || payload.size() > 264)
	{
		build_response();
		return;
	}

	const auto command = static_cast<command_code>(payload[0]);
	const u8 res = response_code(command);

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
	const auto send_part3_passthru = [&](std::span<const u8> raw_out)
	{
		const bool ok = pcsc->part3_pass_thru(raw_out, m_exec_response);
		if (!ok)
		{
			reset_card_session();
		}
		send_passthru_response(ok);
	};
	const auto reset_active_pcsc = [&]()
	{
		reset_pcsc_session(pcsc);
	};
	const auto ensure_rf_active = [&]()
	{
		if (is_pcsc && pcsc->is_rf_field_off())
		{
			pcsc->set_rf_field(true);
		}
		m_fake_rf_off = false;
	};
	const auto is_rf_field_off = [&]() -> bool
	{
		return is_pcsc ? pcsc->is_rf_field_off() : m_fake_rf_off;
	};

	switch (command)
	{
	case command_code::diagnose:
	{
		// UM0701-02 §7.2.1 Diagnose (0x00)
		if (payload.size() < 2)
		{
			build_response();
			break;
		}

		const u8 num_tst = payload[1];
		switch (num_tst)
		{
		case 0x00: // Communication Line Test: Echo back NumTst + InParam (<= 262B InParam enforced by 264B dispatch limit)
		{
			const std::array<u8, 1> prefix{res};
			build_prefixed_response(prefix, payload.subspan(1));
			break;
		}
		case 0x01: // ROM Test: 0x00 = OK
		case 0x02: // RAM Test: 0x00 = OK
		{
			if (payload.size() != 2)
			{
				build_response();
				break;
			}
			build_response({res, 0x00});
			break;
		}
		case 0x04: // Polling Test to Target (0x01 = 212k, 0x02 = 424k)
		{
			if (payload.size() != 3 || (payload[2] != 0x01 && payload[2] != 0x02))
			{
				build_response();
				break;
			}

			build_response({res, 0x00});
			break;
		}
		case 0x05: // Echo Back Test (requires ReplyDelay, CIU_TxMode, CIU_RxMode)
		{
			if (payload.size() != 5)
			{
				build_response();
				break;
			}

			write_register_value(0x6302, payload[3]);
			write_register_value(0x6303, payload[4]);
			// Runs until next host command; no response frame is sent
			m_exec_response.clear();
			break;
		}
		case 0x06:
		{
			// UM0701-02 Section 7.2.1: Tests if a previously activated target is still present.
			if (payload.size() != 2)
			{
				build_response();
				break;
			}
			// For DEP targets: sends ATN (Attention Request) and expects the same response.
			// For ISO/IEC 14443-4 cards: sends R(NACK) and checks for a valid reply.
			// Returns 0x00 if the target is present; otherwise, returns an error code.
			const bool target_active = !is_rf_field_off() &&
				(m_initiator_state != initiator_target_state::released) &&
				(!is_pcsc || pcsc->get_card_status().present);
			build_status_response(res, target_active ? status::success : status::timeout);
			break;
		}
		case 0x07: // Antenna Test: 0x00 = Antenna OK
		{
			// UM0701-02 Section 7.2.1: Threshold used for antenna detection applied in Andet_Control (@610C)
			if (payload.size() != 3)
			{
				build_response(); // Syntax error: requires exactly 1 threshold parameter
				break;
			}

			write_register_value(0x610C, payload[2]);
			build_response({res, 0x00});
			break;
		}
		default:
		{
			build_response(); // Unknown test number -> syntax error
			break;
		}
		}
		break;
	}
	case command_code::get_firmware_version:
	{
		// UM0701-02 §7.2.2 GetFirmwareVersion (0x02) -> RC-S620/S IC=0x33 v1.48 (Support: ISO14443A/B + ISO18092)
		if (payload.size() != 1)
		{
			build_response();
			break;
		}

		build_response({res, 0x33, 0x01, 0x30, 0x07});
		break;
	}
	case command_code::get_general_status:
	{
		// UM0701-02 §7.2.3 GetGeneralStatus (0x04)
		if (payload.size() != 1)
		{
			build_response();
			break;
		}

		const u8 last_err = m_last_error;
		m_last_error = 0x00; // Cleared after reading per UM0701-02 §7.2.3

		bool has_target = (m_initiator_state != initiator_target_state::released);
		u8 br_rx = m_tg1_br;
		u8 br_tx = m_tg1_br;
		u8 type = m_tg1_type;

		if (has_target && is_pcsc && !pcsc->is_rf_field_off())
		{
			const auto info = pcsc->get_card_status();
			if (info.present)
			{
				const u8 card_type_code = info.is_felica ? 0x10 : 0x00;
				if (type != card_type_code)
				{
					type = card_type_code;
					br_rx = info.is_felica ? ((info.felica_speed == 2) ? 0x02 : 0x01) : 0x00;
					br_tx = br_rx;
					m_tg1_br = br_rx;
					m_tg1_type = type;
				}
			}
			else
			{
				has_target = false;
			}
		}

		if (has_target)
		{
			build_response({
				res,
				last_err, // Err: Latest error detected, cleared after reading
				0x00,     // Field: No external RF field detected per UM0701-02 §7.2.3 (initiator passive mode)
				0x01,     // NbTg: 1 target present
				0x01,     // Tg 1: Target logical number 1
				br_rx,    // BrRx 1
				br_tx,    // BrTx 1
				type,     // Type 1
				0x00      // SAM status
			});
		}
		else
		{
			// No targets present, no external RF field
			build_response({
				res,
				last_err, // Err: Latest error detected, cleared after reading
				0x00,     // Field: No external RF field
				0x00,     // NbTg: 0 targets
				0x00      // SAM status
			});
		}
		break;
	}
	case command_code::read_register:
	{
		// UM0701-02 §7.2.4 ReadRegister (0x06): 1..131 16-bit big-endian addresses
		if (payload.size() < 3 || ((payload.size() - 1) % 2 != 0))
		{
			build_response();
			break;
		}

		const usz num_addrs = (payload.size() - 1) / 2;

		// UM0701-02 §7.2.4: Unknown SFR address results in a syntax error.
		if (!has_valid_reg_addrs(payload.subspan(1), 2))
		{
			build_response();
			break;
		}

		m_exec_response.assign({res});
		m_exec_response.reserve(1 + num_addrs);

		for (usz i = 0; i < num_addrs; ++i)
		{
			const u16 addr = (static_cast<u16>(payload[1 + 2 * i]) << 8) | payload[2 + 2 * i];
			m_exec_response.push_back(read_register_value(addr));
		}

		build_response(m_exec_response);
		break;
	}
	case command_code::write_register:
	{
		// UM0701-02 §7.2.5 WriteRegister (0x08): 1..87 (ADR_H, ADR_L, VAL) triplets
		if (payload.size() < 4 || ((payload.size() - 1) % 3 != 0))
		{
			build_response();
			break;
		}

		const usz num_triplets = (payload.size() - 1) / 3;

		// Validate all addresses before applying writes (atomic rejection per UM0701-02 §7.2.5)
		if (!has_valid_reg_addrs(payload.subspan(1), 3))
		{
			build_response(); // Syntax error: unknown SFR address
			break;
		}

		for (usz i = 0; i < num_triplets; ++i)
		{
			const u16 addr = (static_cast<u16>(payload[1 + 3 * i]) << 8) | payload[2 + 3 * i];
			const u8 val = payload[3 + 3 * i];
			write_register_value(addr, val);
		}

		// Different from what PN532 manual indicates, the application expects an extra byte of 0x00 following the response code,
		// and RC-S620/S Commend Reference Manual also indicates the same (the response should be D5 09 00).
		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::read_gpio:
	{
		// UM0701-02 §7.2.6 ReadGPIO (0x0C): returns P3, P7, I0/I1 (fixed 0x00)
		if (payload.size() != 1)
		{
			build_response();
			break;
		}

		build_response({res, m_gpio_p3, m_gpio_p7, 0x00});
		break;
	}
	case command_code::write_gpio:
	{
		// UM0701-02 §7.2.7 WriteGPIO (0x0E); P3=0x08 multiplexes vendor buzzer control
		if (payload.size() != 3)
		{
			build_response();
			break;
		}

		const u8 p3_in = payload[1];
		const u8 p7_in = payload[2];

		// Vendor buzzer control command multiplexed onto WriteGPIO (P3 = 0x08, P7 = mode)
		if (p3_in == 0x08 && m_buzzer)
		{
			// Type 0x20~0x3F, 0x40~0x5F, ..., 0x80~0x9F (primarily used range), ..., and 0xE0~0xFF behave the same as 0x00~0x1F
			const u8 type = p7_in & 0x1F;
			switch (type)
			{
			case 0x01:
			{
				m_buzzer->play_beep_1();
				break;
			}
			case 0x02:
			{
				m_buzzer->play_beep_3();
				break;
			}
			case 0x03:
			{
				m_buzzer->play_periodic_burst();
				break;
			}
			case 0x04:
			{
				m_buzzer->play_short_long_alert();
				break;
			}
			case 0x05:
			{
				m_buzzer->play_descending_alert();
				break;
			}
			case 0x06:
			{
				m_buzzer->play_chromatic_siren();
				break;
			}
			case 0x07:
			{
				m_buzzer->play_arpeggio();
				break;
			}
			case 0x09:
			case 0x13:
			{
				m_buzzer->play_scale();
				break;
			}
			case 0x0A:
			{
				m_buzzer->play_click();
				break;
			}
			case 0x0B:
			case 0x0C:
			case 0x0D:
			case 0x0E:
			case 0x0F:
			{
				m_buzzer->play_count(type - 0x0B);
				break;
			}
			case 0x14:
			{
				m_buzzer->play_high_scale();
				break;
			}
			case 0x1F:
			{
				m_buzzer->play_count(0);
				break;
			}
			default:
			{
				m_buzzer->stop();
				break;
			}
			}
		}
		else
		{
			if (p3_in & 0x80) // Bit 7: Val validates P30..P35
			{
				write_register_value(0xFFB0, p3_in & 0x3F);
			}

			if (p7_in & 0x80) // Bit 7: Val validates P71, P72
			{
				write_register_value(0xFFF7, p7_in & 0x06);
			}
		}

		build_response({res});
		break;
	}
	case command_code::set_serial_baud_rate:
	{
		// UM0701-02 §7.2.8 SetSerialBaudRate (0x10): BR 0x00..0x08 (9600..1288000)
		if (payload.size() != 2 || payload[1] > 0x08)
		{
			build_response();
			break;
		}

		build_response({res});
		break;
	}
	case command_code::set_parameters:
	{
		// UM0701-02 §7.2.9 SetParameters (0x12): bitmask flags (fRemovePrePostAmble=bit6, fAutoRATS=bit4, fPICC=bit5)
		if (payload.size() != 2)
		{
			build_response();
			break;
		}

		m_parameters_flags.store(payload[1], std::memory_order_release);
		build_response({res});
		break;
	}
	case command_code::sam_configuration:
	{
		// UM0701-02 §7.2.10 SAMConfiguration (0x14): Mode 1..4 (HW SAM interface unimplemented)
		if (payload.size() < 2 || payload.size() > 4)
		{
			build_response();
			break;
		}

		// UM0701-02 §7.2.10: Mode must be 0x01..0x04; Timeout is mandatory for Virtual Card mode (0x02)
		if (payload[1] < 0x01 || payload[1] > 0x04)
		{
			build_response(); // Syntax error: incorrect Mode value
			break;
		}

		if (payload[1] == 0x02 && payload.size() < 3)
		{
			build_response(); // Syntax error: Timeout parameter missing in Virtual Card mode
			break;
		}

		if (payload.size() >= 4 && payload[3] > 0x01)
		{
			build_response(); // Syntax error: IRQ parameter must be 0x00 or 0x01
			break;
		}

		if (payload[1] == 0x01)
		{
			// PN532 UM0701-02 §3.1.3.8 Fig 9: SAM Normal mode returns PN532 to Standby mode when no initiator target is active
			if (m_initiator_state == initiator_target_state::released)
			{
				enter_standby_mode(pcsc);
			}
		}
		else if (payload[1] == 0x02 || payload[1] == 0x03)
		{
			// PN532 UM0701-02 §3.1.3.2 & §7.2.10: Virtual Card (0x02) / Wired Card (0x03, no RF field emitted) drop active RF initiator state and enter Standby
			if (m_initiator_state != initiator_target_state::released)
			{
				if (is_pcsc)
				{
					pcsc->release_target(m_authenticated_sector >= 0);
				}
				reset_target_state();
			}
			enter_standby_mode(pcsc);
		}

		build_response({res});
		break;
	}
	case command_code::power_down:
	{
		// UM0701-02 §7.2.11 PowerDown (0x16)
		if (payload.size() < 2 || payload.size() > 3 || (payload[1] & 0x04) != 0 || (payload.size() == 3 && payload[2] > 0x01))
		{
			build_response();
			break;
		}

		if (is_pcsc)
		{
			pcsc->release_target(m_authenticated_sector >= 0);
		}

		reset_target_state();
		// PN532 UM0701-02 §7.2.11: PowerDown explicitly forces Power Down mode (RF field disabled) regardless of bCPUPowerMode;
		// 0x6304 is only directly modified by RFConfiguration.
		m_worker_hint_preload_key = false;
		if (is_pcsc)
		{
			pcsc->set_rf_field(false);
		}
		m_fake_rf_off = true;
		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::reset:
	{
		// RC-S620/S §8.2.5 Reset (0x18): Function must be 0x01
		if (payload.size() != 2 || payload[1] != 0x01)
		{
			build_response();
			break;
		}

		if (is_pcsc)
		{
			pcsc->release_target(m_authenticated_sector >= 0);
		}

		reset_target_state();
		m_last_error = 0x00;
		enter_standby_mode(pcsc);
		build_response({res});
		break;
	}
	case command_code::rf_configuration:
	{
		// UM0701-02 §7.3.1 & RC-S620/S §8.2.4 RFConfiguration (0x32)
		if (payload.size() < 2)
		{
			build_response();
			break;
		}

		const u8 cfg_item = payload[1];
		switch (cfg_item)
		{
		case 0x01: // RF field on/off & AutoRFCA (1 byte)
		{
			if (payload.size() != 3)
			{
				build_response();
				break;
			}

			const u8 rf_field = payload[2];
			const bool rf_on = (rf_field & 0x01) != 0;
			// Bit 0: RF on/off -> CIU_TxControl (0x6304) Tx1RFEn/Tx2RFEn
			// Bit 1: AutoRFCA -> CIU_TxAuto (0x6305) CAOn/InitialRFOn
			const u8 r04 = read_register_value(0x6304);
			write_register_value(0x6304, rf_on ? (r04 | 0x03) : (r04 & ~0x03));
			const u8 r05 = read_register_value(0x6305);
			write_register_value(0x6305, (rf_field & 0x02) ? (r05 | 0x0C) : (r05 & ~0x0C));
			m_fake_rf_off = !rf_on;

			if (!rf_on)
			{
				m_worker_hint_preload_key = false;
				reset_active_pcsc();
			}
			if (pcsc)
			{
				pcsc->set_rf_field(rf_on);
			}

			build_response({res});
			break;
		}
		case 0x02: // Various timings (3 bytes: RFU, fATR_RES_Timeout, fRetryTimeout)
		{
			if (payload.size() != 5)
			{
				build_response();
				break;
			}

			// UM0701-02 Section 7.3.1: Syntax error if timing value > 0x10
			if (payload[3] > 0x10 || payload[4] > 0x10)
			{
				build_response();
				break;
			}

			build_response({res});
			break;
		}
		case 0x04: // MaxRtyCOM (1 byte)
		case 0x81: // Sony RC-S620/S additional wait time for Target ID acquisition (1 byte)
		{
			if (payload.size() != 3)
			{
				build_response();
				break;
			}

			build_response({res});
			break;
		}
		case 0x05: // MaxRetries (3 bytes: MxRtyATR, MxRtyPSL, MxRtyPassiveActivation)
		{
			if (payload.size() != 5)
			{
				build_response();
				break;
			}

			build_response({res});
			break;
		}
		case 0x0A: // Analog 106k Type A (11 bytes)
		case 0x0B: // Analog 212/424 kbps (8 bytes)
		{
			const bool is_106k = (cfg_item == 0x0A);
			const usz count = is_106k ? 11 : 8;
			if (payload.size() != 2 + count)
			{
				build_response();
				break;
			}

			// Shared Tables 19 & 20 analog CIU registers (payload[8] = RF-Off Demod is only cached in XRAM)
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
				write_register_value(0x6314, payload[10]); // CIU_ModWidth
				write_register_value(0x630C, payload[11]); // CIU_MifNFC
				write_register_value(0x6315, payload[12]); // CIU_TxBitPhase
			}
			else
			{
				// Synchronize shared 424 kbps driver conductance cache (0xA0CB..0xA0CE)
				write_register_value(0xA0CB, payload[3]); // CIU_GsNOn
				write_register_value(0xA0CC, payload[4]); // CIU_CWGsP
				write_register_value(0xA0CD, payload[5]); // CIU_ModGsP
				write_register_value(0xA0CE, payload[9]); // CIU_GsNOff
			}

			const u16 xram_base = is_106k ? 0xA010 : 0xA01B;
			for (usz i = 0; i < count; ++i)
			{
				write_register_value(::narrow<u16>(xram_base + i), payload[2 + i]);
			}

			build_response({res});
			break;
		}
		case 0x0C: // Analog Type B (3 bytes)
		{
			if (payload.size() != 5)
			{
				build_response();
				break;
			}

			// Table 21: 3 bytes of analog settings for Type B
			write_register_value(0x6317, payload[2]); // CIU_GsNOn
			write_register_value(0x6319, payload[3]); // CIU_ModGsP
			write_register_value(0x6308, payload[4]); // CIU_RxThreshold

			build_response({res});
			break;
		}
		case 0x0D: // Analog 212/424/848 kbps ISO/IEC14443-4 (9 bytes)
		{
			if (payload.size() != 11)
			{
				build_response();
				break;
			}

			// Table 22: 9 bytes of analog settings (RxThreshold, ModWidth, MifNFC for 212k, 424k, 848k)
			// Apply the 212 kbps active settings to current CIU registers
			write_register_value(0x6308, payload[2]); // CIU_RxThreshold (212k)
			write_register_value(0x6314, payload[3]); // CIU_ModWidth (212k)
			write_register_value(0x630C, payload[4]); // CIU_MifNFC (212k)

			build_response({res});
			break;
		}
		case 0x82: // DEP timeout parameters (Sony RC-S620/S extension, 3 bytes)
		{
			// RC-S620/S §8.2.4: CfgItem 0x82 returns Syntax Error in Mode 6 (target selected)
			if (payload.size() != 5 || m_initiator_state == initiator_target_state::selected)
			{
				build_response();
				break;
			}

			// Byte 1: gbyAtrResTo (0x00..0x0E), Byte 2: gbyRtox (0x01..0x3B), Byte 3: gbyTargetStoTo (0x00..0x0E)
			if (payload[2] > 0x0E || payload[3] < 0x01 || payload[3] > 0x3B || payload[4] > 0x0E)
			{
				build_response();
				break;
			}

			build_response({res});
			break;
		}
		default:
		{
			build_response(); // Syntax error: invalid CfgItem
			break;
		}
		}
		break;
	}
	case command_code::in_data_exchange:
	{
		// UM0701-02 §7.3.8 InDataExchange (0x40): MIFARE Classic/UL, ISO14443-4 T=CL, FeliCa exchange
		if (payload.size() < 2) // Max 264B (262B DataOut) is enforced at frame dispatch
		{
			build_response();
			break;
		}

		// Validate Tg (bits 0..5): PN532 only holds target 1 in this emulation session.
		// If target is invalid / not active, return Context Error (0x27)
		if ((payload[1] & 0x3F) != 0x01)
		{
			build_status_response(res, status::context_error);
			break;
		}

		if (is_pcsc)
		{
			if (m_initiator_state == initiator_target_state::released)
			{
				build_status_response(res, status::context_error);
				break;
			}

			if (pcsc->is_rf_field_off())
			{
				reset_card_session();
				build_status_response(res, status::timeout);
				break;
			}

			const auto card_info = pcsc->get_card_status(m_initiator_state == initiator_target_state::deselected);
			if (!card_info.present)
			{
				reset_target_state();
				enter_standby_mode(pcsc);
				build_status_response(res, status::context_error);
				break;
			}

			m_initiator_state = initiator_target_state::selected;

			const std::span<const u8> data_out = payload.subspan(2);
			if (data_out.empty())
			{
				if (card_info.is_mifare)
				{
					build_response(); // UM0701-02 §7.3.8: MIFARE InDataExchange requires at least Cmd + Addr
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
				if (m_tg1_type != 0x10)
				{
					build_status_response(res, status::timeout);
				}
				else
				{
					send_passthru_response(pcsc->felica_pass_thru(data_out, m_exec_response));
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

			const auto handle_pcsc_auth_or_access_fail = [&]()
			{
				// Skip redundant 14 ms SCardGetStatusChange(true) probe when the card just responded cleanly over the live handle
				if (!pcsc->get_card_status(false).present && !pcsc->get_card_status(true).present)
				{
					m_worker_hint_preload_key = false;
					reset_target_state();
					enter_standby_mode(pcsc);
					build_status_response(res, status::timeout);
				}
				else
				{
					// Restore any UID-bound proven key to slot 0x01 after post-commit idle (e.g. failed op=61 fallback)
					m_worker_hint_preload_key = (card_info.is_mifare && !card_info.is_ultralight());
					build_status_response(res, status::mifare_auth_error);
				}
			};
			const auto handle_pcsc_rw_fail = [&]()
			{
				reset_card_session();
				if (is_ul)
				{
					build_status_response(res, status::timeout);
				}
				else
				{
					handle_pcsc_auth_or_access_fail();
				}
			};
			const auto is_classic_unauthenticated = [&](u8 block) -> bool
			{
				return !is_ul && card_info.sak_valid &&
				       (m_authenticated_sector != get_mifare_block_info(block).sector || m_authenticated_key == auth_key::none);
			};

			const auto mifare_check = validate_mifare_in_data_exchange(data_out);
			if (mifare_check == mifare_frame_check::invalid_length)
			{
				build_response(); // UM0701-02 §7.3.8: Syntax error on malformed MIFARE frame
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
					build_response(); // UM0701-02 §7.3.8: Unknown MIFARE Cmd -> Syntax error
				}
				break;
			}

			const bool is_auth_cmd = is_mifare_auth_op(cmd);

			// PN532 UM0701-02 §7.3.8, PN532/C1 §8.6.20.13 (MFAuthent TimerIRq), MF0ULX1 §8.4.4/§8.4.5:
			// Ultralight (SAK=0x00) ignores Classic Auth (0x60/0x61 with args) and value ops with silence and drops to IDLE/HALT -> timeout (0x01)
			if (is_ul && (is_auth_cmd || is_mifare_value_op(cmd)))
			{
				reset_card_session();
				build_status_response(res, status::timeout);
				break;
			}

			if (is_auth_cmd)
			{
				// MF1S50YYX §10.1.3 Table 16: Validate 4-byte Auth UID (CL1/CL2) or full 7-byte NFCID1 (RC-S620/S)
				if (!pcsc->check_mifare_auth_uid(data_out.subspan(8)))
				{
					reset_card_session();
					build_status_response(res, status::mifare_auth_error);
					break;
				}

				const u8 block = data_out[1];
				const bool is_key_a = (cmd == static_cast<u8>(mifare_cmd::auth_key_a));
				const std::span<const u8, 6> key(data_out.data() + 2, 6);
				bool can_prefetch = false;
				if (pcsc->mifare_authenticate(block, is_key_a, key, &can_prefetch))
				{
					m_authenticated_sector = get_mifare_block_info(block).sector;
					m_authenticated_key = is_key_a ? auth_key::key_a : auth_key::key_b;
					m_cached_trailer_sector = -1;
					// Slot 0x01 now holds the current authenticated session key (do not overwrite with previous Key A hint)
					m_worker_hint_preload_key = false;
					if (can_prefetch)
					{
						m_worker_hint_prefetch_sector_block = block;
					}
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
					reset_card_session();
					build_status_response(res, status::mifare_auth_error);
					break;
				}
				m_exec_response.resize(2 + mifare_block_size);
				if (pcsc->mifare_read_block(block, std::span<u8, mifare_block_size>(m_exec_response.data() + 2, mifare_block_size)))
				{
					m_exec_response[0] = res;
					m_exec_response[1] = static_cast<u8>(status::success);
					build_response(m_exec_response);
				}
				else if (is_ul && pcsc->part3_pass_thru(data_out, m_exec_response))
				{
					send_passthru_response(true);
				}
				else
				{
					handle_pcsc_rw_fail();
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
					reset_card_session();
					build_status_response(res, status::mifare_auth_error);
					break;
				}
				const std::span<const u8> write_bytes = data_out.subspan(2);
				if (!is_ul && get_mifare_block_info(block).is_trailer)
				{
					m_cached_trailer_sector = -1;
				}
				bool ok = pcsc->mifare_write(block, write_bytes);
				if (!ok && is_ul)
				{
					ok = (cmd == static_cast<u8>(mifare_cmd::write_4_bytes)) ? pcsc->part3_pass_thru(data_out, m_exec_response) : pcsc->ultralight_comp_write(block, write_bytes);
				}
				if (ok)
				{
					if (!is_ul && m_transfer_buffer_valid && block == m_transfer_src_block)
					{
						// Direct WRITE updated the card block without touching the PICC transfer buffer;
						// clear m_transfer_op so a following Transfer writes m_transfer_buffer instead of re-applying delta
						m_transfer_op = 0;
						m_transfer_operand = 0;
					}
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
					build_status_response(res, status::mifare_auth_error);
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
						build_status_response(res, status::mifare_auth_error);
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
						build_status_response(res, status::mifare_auth_error);
						break;
					}

					build_response({res, static_cast<u8>(status::success)});
					break;
				}

				const auto trailer_c = m_transfer_buffer_valid ? read_trailer_access() : std::nullopt;
				if (!m_transfer_buffer_valid || !is_trailer_value_allowed(trailer_c))
				{
					build_status_response(res, status::mifare_auth_error);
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
					committed = (vres == pcsc_driver::mifare_value_result::success) ||
					            (vres == pcsc_driver::mifare_value_result::unsupported && pcsc->mifare_write(block, m_transfer_buffer));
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
							if (diff >= -s64{INT32_MAX} && diff <= s64{INT32_MAX})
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

		if (m_initiator_state == initiator_target_state::released)
		{
			build_status_response(res, status::context_error);
			break;
		}

		if (m_fake_rf_off)
		{
			reset_card_session();
			build_status_response(res, status::timeout);
			break;
		}

		if (m_initiator_state == initiator_target_state::deselected)
		{
			// UM0701-02 §7.3.8: Automatically re-select deselected target before data exchange
			m_initiator_state = initiator_target_state::selected;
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
		// UM0701-02 §7.3.9 InCommunicateThru (0x42): raw RF exchange (CRC handled automatically, 0..263B DataOut)
		if (is_pcsc)
		{
			if (pcsc->is_rf_field_off())
			{
				reset_card_session();
				build_status_response(res, status::timeout);
				break;
			}

			// UM0701-02 §7.3.9 & §7.3.10 Table 23: InCommunicateThru requires an activated target (deselected non-FeliCa targets are halted)
			if (m_initiator_state == initiator_target_state::released ||
				(m_initiator_state == initiator_target_state::deselected && m_tg1_type != 0x10) ||
				payload.size() < 2)
			{
				build_status_response(res, status::timeout);
				break;
			}

			const auto card_info = pcsc->get_card_status(false);
			if (!card_info.present)
			{
				build_status_response(res, status::timeout);
				break;
			}

			const std::span<const u8> data_out = payload.subspan(1);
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
					 (m_authenticated_sector < 0 || is_mifare_auth_op(data_out[0]) || data_out[0] == static_cast<u8>(mifare_cmd::write_4_bytes)))
			{
				reset_active_pcsc();
				build_status_response(res, status::timeout);
			}
			else if (card_info.is_felica)
			{
				// UM0701-02 §7.3.9: InCommunicateThru uses the baud rate and modulation initialized by a prior target activation
				if (m_tg1_type != 0x10)
				{
					build_status_response(res, status::timeout);
				}
				else
				{
					send_passthru_response(pcsc->felica_pass_thru(data_out, m_exec_response));
				}
			}
			else
			{
				send_part3_passthru(data_out);
			}
			break;
		}

		if (m_fake_rf_off || payload.size() < 2 ||
			m_initiator_state == initiator_target_state::released ||
			(m_initiator_state == initiator_target_state::deselected && m_tg1_type != 0x10))
		{
			if (m_fake_rf_off)
			{
				reset_card_session();
			}
			build_status_response(res, status::timeout);
		}
		else
		{
			const std::span<const u8> data_out = payload.subspan(1);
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
		}
		break;
	}
	case command_code::in_deselect:
	{
		// UM0701-02 §7.3.10 InDeselect (0x44); accepts optional 3rd byte for RC-S620/S compatibility
		if ((payload.size() != 2 && payload.size() != 3) || payload[1] > 0x02)
		{
			build_response();
			break;
		}

		if (payload[1] == 0x02)
		{
			build_status_response(res, status::context_error);
			break;
		}

		if (is_pcsc)
		{
			if (m_initiator_state == initiator_target_state::released)
			{
				reset_target_state();
				build_status_response(res, status::context_error);
				break;
			}
			const bool rf_off = pcsc->is_rf_field_off();
			if (!rf_off && !pcsc->get_card_status(false).present)
			{
				reset_target_state();
				enter_standby_mode(pcsc);
				build_status_response(res, status::context_error);
				break;
			}
			// Preserve PC/SC card handle and cached card info unless Crypto1 auth was active (UM0701-02 §7.3.10 Table 23 HLTA drops auth)
			if (!rf_off)
			{
				reset_active_pcsc();
			}
			else
			{
				reset_card_session();
			}
			m_initiator_state = initiator_target_state::deselected;
			build_response({res, static_cast<u8>(status::success)});
			break;
		}

		if (m_initiator_state == initiator_target_state::released)
		{
			build_status_response(res, status::context_error);
			break;
		}

		reset_card_session();
		m_initiator_state = initiator_target_state::deselected;
		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::in_jump_for_psl:
	case command_code::in_jump_for_dep:
	{
		// UM0701-02 §7.3.3/§7.3.4 InJumpForDEP (0x56) / InJumpForPSL (0x46): P2P DEP/PSL activation (HW P2P unimplemented -> timeout)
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

		// Passive 212/424 kbps requires PassiveInitiatorData (UM0701-02 §7.3.3/7.3.4)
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
		// PN532 UM0701-02 §3.1.3.10 / §7.3.3 / §7.3.4 & §3.1.3.2 Standby mode
		reset_active_pcsc();
		reset_target_state();
		enter_standby_mode(pcsc);
		build_status_response(res, status::timeout);
		break;
	}
	case command_code::in_list_passive_target:
	{
		// UM0701-02 §7.3.5 InListPassiveTarget (0x4A): detect/activate passive ISO14443A/B, FeliCa, or Jewel targets
		if (payload.size() < 3 || payload[1] == 0 || payload[1] > 2 || payload[2] > 4 || (payload[2] == 4 && payload[1] > 1))
		{
			build_response();
			break;
		}

		const u8 in_list_br_ty = payload[2];
		if (in_list_br_ty == 0x00) // 106 kbps Type A: optional InitiatorData (UID/prefix, max 12B for CL3 incl. CT)
		{
			if (payload.size() > 15)
			{
				build_response(); // Syntax error: InitiatorData exceeds Cascade Level 3 max
				break;
			}
		}
		else if (in_list_br_ty == 0x01 || in_list_br_ty == 0x02) // FeliCa 212/424 kbps: mandatory 5 bytes InitiatorData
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
		else if (in_list_br_ty == 0x03) // ISO14443-3B: mandatory AFI (1B), optional Polling Method (1B)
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

		ensure_rf_active();
		if (in_list_br_ty == 0x04)
		{
			finish_no_target_found(res, pcsc);
			break;
		}

		if (is_pcsc)
		{
			const bool is_felica_poll = (in_list_br_ty == 0x01 || in_list_br_ty == 0x02);
			if (is_felica_poll && payload[3] == 0x00 && pcsc->is_identiv())
			{
				const auto cached = pcsc->get_card_status(false);
				if (cached.present && cached.is_felica)
				{
					const std::array<u8, 6> poll_cmd = {0x06, payload[3], payload[4], payload[5], payload[6], payload[7]};
					if (pcsc->felica_pass_thru(poll_cmd, m_exec_response) && (m_exec_response.size() == 18 || m_exec_response.size() == 20) && m_exec_response[1] == 0x01)
					{
						reset_active_pcsc();
						activate_target_state((in_list_br_ty == 0x02) ? 0x02 : 0x01, 0x10);
						const std::array<u8, 3> prefix{res, 0x01, 0x01};
						build_prefixed_response(prefix, m_exec_response);
						break;
					}
					// If the handle stayed valid, FF 40 genuinely saw SysCode mismatch or card timeout;
					// otherwise (card removed/swapped/unpowered) fall through to refresh card info.
					if (pcsc->get_card_status(false).present)
					{
						finish_no_target_found(res, pcsc);
						break;
					}
				}
			}

			if (!pcsc->get_card_info(m_exec_card_info, !pcsc->is_identiv()))
			{
				m_worker_hint_preload_key = false;
				finish_no_target_found(res, pcsc);
				break;
			}
			const auto& card_info = m_exec_card_info;
			m_worker_hint_preload_key = (card_info.is_mifare && !card_info.is_ultralight());

			if (in_list_br_ty == 0x00) // 106 kbps Type A
			{
				if (card_info.is_felica || card_info.is_type_b || card_info.uid.size() < mifare_uid_size ||
					(payload.size() > 3 && !matches_type_a_uid_filter(payload.subspan(3), card_info.uid)))
				{
					finish_no_target_found(res, pcsc);
					break;
				}

				const bool append_ats = (m_parameters_flags.load(std::memory_order_relaxed) & (1 << 4)) != 0 && card_info.is_iso14443_4;
				finish_type_a_activation(res, card_info, append_ats, pcsc);
			}
			else if (is_felica_poll) // FeliCa 212 / 424 kbps
			{
				if (!card_info.is_felica || payload[3] != 0x00)
				{
					finish_no_target_found(res, pcsc);
					break;
				}

				const u8 sys_msb = payload[4];
				const u8 sys_lsb = payload[5];
				const u8 req_code = payload[6];
				const u8 tsn = payload[7];

				const std::array<u8, 6> poll_cmd = {0x06, payload[3], sys_msb, sys_lsb, req_code, tsn};
				if (pcsc->felica_pass_thru(poll_cmd, m_exec_response) && (m_exec_response.size() == 18 || m_exec_response.size() == 20) && m_exec_response[1] == 0x01)
				{
					reset_active_pcsc();
					activate_target_state((in_list_br_ty == 0x02) ? 0x02 : 0x01, 0x10);
					const std::array<u8, 3> prefix{res, 0x01, 0x01};
					build_prefixed_response(prefix, m_exec_response);
					break;
				}

				// Identiv readers execute real card Polling via FF 40 / Escape 0xF3, and generic readers lack
				// Communication Performance (ReqCode=0x02) or RFU ReqCode (>0x01) metadata: never fabricate a synthetic POL_RES.
				if (pcsc->is_identiv() || req_code > 0x01)
				{
					finish_no_target_found(res, pcsc);
					break;
				}

				const bool sys_match = (sys_msb == 0xFF && sys_lsb == 0xFF) ||
					(card_info.system_code != 0xFFFF &&
					 (sys_msb == 0xFF || sys_msb == static_cast<u8>(card_info.system_code >> 8)) &&
					 (sys_lsb == 0xFF || sys_lsb == static_cast<u8>(card_info.system_code & 0xFF)));
				if (!sys_match || card_info.uid.size() < 8)
				{
					finish_no_target_found(res, pcsc);
					break;
				}

				reset_active_pcsc();
				activate_target_state((in_list_br_ty == 0x02) ? 0x02 : 0x01, 0x10);

				begin_target_response(res, std::nullopt);
				const std::span<const u8> pmm = get_felica_pmm(card_info.pmm);
				const std::optional<u16> sys_code = (req_code != 0x00) ? std::optional<u16>(card_info.system_code) : std::nullopt;
				append_felica_pol_res(0x01, std::span<const u8>(card_info.uid.data(), 8), pmm, sys_code);

				finalize_target_response(std::nullopt);
			}
			else if (in_list_br_ty == 0x03) // ISO/IEC 14443-3B (106 kbps)
			{
				if (!card_info.is_type_b || !finish_type_b_activation(res, card_info, pcsc))
				{
					finish_no_target_found(res, pcsc);
				}
			}
			else
			{
				finish_no_target_found(res, pcsc);
			}
			break;
		}

		if (card_tapped && in_list_br_ty == 0x00)
		{
			const auto card_t = get_card_type(card);
			std::array<u8, 7> uid_buf{};
			const auto uid_bytes = (card_t == card_type::mifare_classic || card_t == card_type::mifare_ultralight) ? get_card_uid_bytes(card, uid_buf) : std::span<const u8>{};
			if (uid_bytes.empty() || (payload.size() > 3 && !matches_type_a_uid_filter(payload.subspan(3), uid_bytes)))
			{
				finish_no_target_found(res, pcsc);
				break;
			}

			finish_fake_type_a_activation(res, card_t, card, uid_bytes);
		}
		else
		{
			finish_no_target_found(res, pcsc); // No targets found
		}
		break;
	}
	case command_code::in_psl:
	{
		// UM0701-02 §7.3.7 InPSL (0x4E): change bit rates for active target
		if (payload.size() != 4 || payload[1] < 0x01 || payload[1] > 0x02 || payload[2] > 0x02 || payload[3] > 0x02)
		{
			build_response();
			break;
		}

		if (m_initiator_state == initiator_target_state::released || payload[1] != 0x01)
		{
			build_status_response(res, status::context_error);
			break;
		}

		if (is_rf_field_off())
		{
			build_status_response(res, status::timeout);
		}
		else if (is_pcsc)
		{
			const auto st = pcsc->get_card_status(false);
			if (!st.present || st.is_type_b)
			{
				build_status_response(res, status::context_error);
			}
			else if (!st.is_iso14443_4 || st.is_felica)
			{
				build_status_response(res, status::not_allowed);
			}
			else
			{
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
		// UM0701-02 §7.3.6 InATR (0x50): DEP ATR activation (HW P2P unimplemented -> timeout)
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

		if (m_initiator_state == initiator_target_state::released || payload[1] != 0x01)
		{
			build_status_response(res, status::context_error);
			break;
		}

		if (is_rf_field_off())
		{
			build_status_response(res, status::timeout);
			break;
		}

		const bool has_valid_target = !is_pcsc || pcsc->get_card_status().present;
		build_status_response(res, has_valid_target ? status::timeout : status::context_error);
		break;
	}
	case command_code::in_release:
	{
		// UM0701-02 §7.3.11 InRelease (0x52); accepts optional 3rd byte for RC-S620/S compatibility
		if ((payload.size() != 2 && payload.size() != 3) || payload[1] > 0x02)
		{
			build_response();
			break;
		}

		if (payload[1] == 0x00 || payload[1] == 0x01)
		{
			if (is_pcsc)
			{
				pcsc->release_target(m_authenticated_sector >= 0);
			}

			reset_target_state();
		}
		// PN532 UM0701-02 §7.3.11 & §3.1.3.2: Return to Standby if no targets remain; physical RF off follows bCPUPowerMode
		if (m_initiator_state == initiator_target_state::released)
		{
			enter_standby_mode(pcsc);
		}
		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::in_select:
	{
		// UM0701-02 §7.3.12 InSelect (0x54): re-select deselected target
		if (payload.size() != 2 || payload[1] < 0x01 || payload[1] > 0x02)
		{
			build_response();
			break;
		}

		if (payload[1] != 0x01 || m_initiator_state == initiator_target_state::released)
		{
			build_status_response(res, status::context_error);
			break;
		}

		const bool rf_off = is_rf_field_off();
		if (is_pcsc && !rf_off && !pcsc->get_card_status().present)
		{
			reset_target_state();
			enter_standby_mode(pcsc);
			build_status_response(res, status::context_error);
			break;
		}

		if (rf_off)
		{
			// UM0701-02 §7.3.12 Table 25: WUPA/SELECT requires RF field ON; retain target context while RF is off
			build_status_response(res, status::timeout);
			break;
		}

		m_initiator_state = initiator_target_state::selected;
		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::rf_regulation_test:
	{
		// UM0701-02 §7.3.2 RFRegulationTest (0x58): continuous TX test (no response; TxSpeed <= 3, TxFraming bit 0 == 0)
		if (payload.size() != 2 || (payload[1] & 0x8D) != 0 || ((payload[1] >> 4) & 0x07) > 3)
		{
			build_response();
			break;
		}

		m_exec_response.clear();
		break;
	}
	case command_code::in_auto_poll:
	{
		// UM0701-02 §7.3.13 InAutoPoll (0x60): poll specified target types over PollNr cycles of Period * 150ms
		if (payload.size() < 4 || payload[1] == 0x00 || payload[2] == 0x00 || payload[2] > 0x0F || payload.size() > 18)
		{
			build_response();
			break;
		}

		bool polls_mifare = false;
		bool polls_tcl_a = false;
		bool has_invalid_type = false;
		std::optional<u8> first_felica_type;
		std::optional<u8> first_type_b_type;

		for (const u8 t : payload.subspan(3))
		{
			switch (t)
			{
			case 0x00: // Generic passive Type A
				polls_mifare = true;
				polls_tcl_a = true;
				break;
			case 0x10: // MIFARE card
				polls_mifare = true;
				break;
			case 0x20: // ISO/IEC 14443-4A
				polls_tcl_a = true;
				break;
			case 0x01: // Generic passive 212k
			case 0x02: // Generic passive 424k
			case 0x11: // FeliCa 212k
			case 0x12: // FeliCa 424k
				if (!first_felica_type)
				{
					first_felica_type = t;
				}
				break;
			case 0x03: // Generic passive Type B
			case 0x23: // ISO/IEC 14443-4B
				if (!first_type_b_type)
				{
					first_type_b_type = t;
				}
				break;
			case 0x04: // Innovision Jewel tag
			case 0x40: case 0x41: case 0x42: // DEP passive
			case 0x80: case 0x81: case 0x82: // DEP active
				break;
			default:
				has_invalid_type = true;
				break;
			}

			if (has_invalid_type)
			{
				break;
			}
		}

		if (has_invalid_type)
		{
			build_response(); // Syntax error: invalid Type value
			break;
		}
		const bool polls_type_a = polls_mifare || polls_tcl_a;

		ensure_rf_active();
		if (!polls_type_a && !first_felica_type && !first_type_b_type)
		{
			finish_no_target_found(res, pcsc);
			break;
		}

		if (is_pcsc)
		{
			if (!pcsc->get_card_info(m_exec_card_info))
			{
				m_worker_hint_preload_key = false;
				finish_no_target_found(res, pcsc);
				break;
			}
			const auto& card_info = m_exec_card_info;
			m_worker_hint_preload_key = (card_info.is_mifare && !card_info.is_ultralight());

			if (card_info.is_felica && first_felica_type)
			{
				if (card_info.uid.size() < 8)
				{
					finish_no_target_found(res, pcsc);
					break;
				}

				reset_active_pcsc();
				const u8 matched_felica = *first_felica_type;
				const u8 felica_type = (matched_felica == 0x02 || matched_felica == 0x12 || (matched_felica != 0x11 && card_info.felica_speed == 2)) ? 0x12 : 0x11;
				activate_target_state((felica_type == 0x12) ? 0x02 : 0x01, 0x10);

				begin_target_response(res, felica_type);
				append_felica_pol_res(0x01, std::span<const u8>(card_info.uid.data(), 8), get_felica_pmm(card_info.pmm));
				finalize_target_response(felica_type);
				break;
			}
			else if (card_info.is_type_b && first_type_b_type)
			{
				if (!finish_type_b_activation(res, card_info, pcsc, *first_type_b_type))
				{
					finish_no_target_found(res, pcsc);
				}
				break;
			}
			else if (!card_info.is_felica && !card_info.is_type_b &&
				((card_info.is_iso14443_4 && polls_tcl_a) || (card_info.is_mifare && polls_mifare) || (!card_info.is_iso14443_4 && !card_info.is_mifare && polls_type_a)))
			{
				if (card_info.uid.size() < mifare_uid_size)
				{
					finish_no_target_found(res, pcsc);
					break;
				}

				const bool auto_rats = (m_parameters_flags.load(std::memory_order_relaxed) & (1 << 4)) != 0;
				const bool report_iso14443_4 = card_info.is_iso14443_4 && polls_tcl_a &&
					(auto_rats || !card_info.is_mifare || !polls_mifare);

				finish_type_a_activation(res, card_info, report_iso14443_4 && auto_rats, pcsc, static_cast<u8>(report_iso14443_4 ? 0x20 : 0x10));
				break;
			}
			else
			{
				finish_no_target_found(res, pcsc);
				break;
			}
		}

		const auto card_t = (card_tapped && polls_mifare) ? get_card_type(card) : card_type::unknown;
		if (card_t == card_type::mifare_classic || card_t == card_type::mifare_ultralight)
		{
			std::array<u8, 7> uid_buf{};
			const auto uid_bytes = get_card_uid_bytes(card, uid_buf);
			if (uid_bytes.empty())
			{
				finish_no_target_found(res, pcsc);
				break;
			}

			finish_fake_type_a_activation(res, card_t, card, uid_bytes, u8{0x10});
		}
		else
		{
			finish_no_target_found(res, pcsc); // No targets found
		}
		break;
	}
	case command_code::tg_get_data:
	case command_code::tg_get_initiator_command:
	{
		// UM0701-02 §7.3.16/§7.3.19 TgGetData (0x86) / TgGetInitiatorCommand (0x88) (HW Target RF RX unimplemented)
		if (payload.size() != 1)
		{
			build_response();
			break;
		}

		if (m_target_state != 0x01 && m_target_state != 0x81)
		{
			build_status_response(res, status::invalid_state);
			break;
		}

		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::tg_get_target_status:
	{
		// UM0701-02 §7.3.21 TgGetTargetStatus (0x8A): returns {res, state, brit=0x00}
		if (payload.size() != 1)
		{
			build_response();
			break;
		}

		build_response({res, m_target_state, 0x00});
		break;
	}
	case command_code::tg_init_as_target:
	{
		// UM0701-02 §7.3.14 TgInitAsTarget (0x8C): min 38B header + LEN_Gt(<=47) + LEN_Tk(<=48) (HW AutoColl unimplemented)
		if (payload.size() < 38)
		{
			build_response();
			break;
		}

		// DEPOnly (bit 1) and PICCOnly (bit 2) cannot both be set
		// UM0701-02 §7.3.14: PICCOnly is set to 1 whereas fISO14443-4_PICC is set to 0 (SetParameters) -> Syntax Error
		if (((payload[1] & 0x06) == 0x06) || (((payload[1] & 0x04) != 0) && !(m_parameters_flags.load(std::memory_order_relaxed) & (1 << 5))))
		{
			build_response(); // Syntax error: invalid Mode combination or fISO14443-4_PICC disabled
			break;
		}

		{
			const u8 len_gt = payload[36];
			if (len_gt > 47 || payload.size() < usz{38} + len_gt)
			{
				build_response(); // Syntax error: LEN_Gt exceeds 47 bytes or data truncated
				break;
			}

			const u8 len_tk = payload[usz{37} + len_gt];
			if (len_tk > 48 || payload.size() != usz{38} + len_gt + len_tk)
			{
				build_response(); // Syntax error: LEN_Tk exceeds 48 bytes or incorrect payload size
				break;
			}
		}

		// Per UM0701-02 §7.3.14, PN532 enters AutoColl listening and returns D5 8D only when an external Initiator activates it.
		// Without an external RF Initiator, remain unactivated and return no fabricated InitiatorCommand frame.
		m_target_state = (payload[1] & 0x04) ? 0x80 : 0x00;
		if (m_initiator_state == initiator_target_state::released)
		{
			enter_standby_mode(pcsc);
		}
		m_exec_response.clear();
		break;
	}
	case command_code::tg_set_data:
	case command_code::tg_response_to_initiator:
	{
		// UM0701-02 §7.3.17/§7.3.20 TgSetData (0x8E) / TgResponseToInitiator (0x90) (HW Target RF TX unimplemented)
		if (payload.size() > 263)
		{
			build_response();
			break;
		}

		if (m_target_state != 0x01 && m_target_state != 0x81)
		{
			build_status_response(res, status::invalid_state);
			break;
		}

		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::tg_set_general_bytes:
	case command_code::tg_set_meta_data:
	{
		// UM0701-02 §7.3.15/§7.3.18 TgSetGeneralBytes (0x92, max 48B) / TgSetMetaData (0x94, max 263B)
		const usz max_len = (command == command_code::tg_set_general_bytes) ? 48u : 263u;
		if (payload.size() > max_len || m_target_state == 0x81)
		{
			build_response();
			break;
		}

		if (m_target_state != 0x01)
		{
			build_status_response(res, status::invalid_state);
			break;
		}

		build_response({res, static_cast<u8>(status::success)});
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

		// RC-S620/S §8.2.11: CommunicateThruEX requires Mode 6 (target selected via InListPassiveTarget / InAutoPoll)
		if (m_initiator_state != initiator_target_state::selected)
		{
			build_response();
			break;
		}

		const u16 timeout = read_from_ptr<le_t<u16>>(payload, 1);
		const std::span<const u8> data_out = payload.subspan(3);

		// RC-S620/S §8.2.11 Page 61-62: When DataOut is empty, RF command transmission is skipped
		// and RC-S620/S waits for an RF response from the Target.
		// Since passive FeliCa targets never transmit without first receiving an RF command,
		// reception inevitably times out (Status 0x01). No PC/SC call is needed.
		if (data_out.empty())
		{
			build_status_response(res, status::timeout);
			break;
		}

		// RC-S620/S §8.2.11 Page 61: Auto-enable RF field if turned off after InListPassiveTarget
		ensure_rf_active();

		// RC-S620/S §8.2.11 Page 62: When Timeout is 0000h, transmit DataOut without waiting for an RF reply
		// and return Status 0x01 (Timeout). PC/SC FeliCa pass-through APDUs / Escapes use reader-managed FWT.
		if (is_pcsc)
		{
			const auto card_info = pcsc->get_card_status(false);
			if (!card_info.present || !card_info.is_felica || m_tg1_type != 0x10)
			{
				build_status_response(res, status::timeout);
				break;
			}

			if (timeout == 0x0000)
			{
				pcsc->felica_pass_thru(data_out, m_exec_response);
				build_status_response(res, status::timeout);
				break;
			}

			send_passthru_response(pcsc->felica_pass_thru(data_out, m_exec_response));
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
		build_response(); // Respond with an error frame
		break;
	}
	}
}
