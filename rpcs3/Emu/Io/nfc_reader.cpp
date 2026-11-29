#include "stdafx.h"
#include "nfc_reader.h"
#include "buzzer_player.h"
#include "Utilities/StrUtil.h"

LOG_CHANNEL(nfc_log, "NFC");

nfc_reader::nfc_reader()
	: m_buzzer(std::make_unique<buzzer_player>())
{
	m_tx_buffer.reserve(300);
	m_exec_response.reserve(300);
	init_registers();
}

nfc_reader::~nfc_reader()
{
	stop_worker();
	if (m_buzzer)
	{
		m_buzzer->stop();
	}
}

void nfc_reader::set_device_name(std::string_view name)
{
	const std::string_view target_name = name.empty() ? pcsc_driver::fake_reader_name : name;

	{
		std::lock_guard lock(m_device_mutex);
		if (m_device_name == target_name)
		{
			return;
		}
	}

	stop_worker();

	std::lock_guard exec_lock(m_exec_mutex);
	{
		std::lock_guard dev_lock(m_device_mutex);
		if (m_device_name == target_name)
		{
			return;
		}
		// Release the previous physical claim before re-opening a reader
		m_pcsc_active.store(false, std::memory_order_release);
		if (m_pcsc)
		{
			m_pcsc->close();
			m_pcsc.reset();
		}
		// Set m_device_name to "Fake" before returning (Fake mode) or temporarily while m_device_mutex is released for open()
		m_device_name = pcsc_driver::fake_reader_name;
		if (target_name == pcsc_driver::fake_reader_name)
		{
			return;
		}
	}

	auto new_pcsc = std::make_shared<pcsc_driver>();
	const bool opened = new_pcsc->open(target_name);

	std::lock_guard dev_lock(m_device_mutex);
	// Record target_name even on failure so repeated process_request() calls do not thrash open() until config changes
	m_device_name = target_name;
	if (opened)
	{
		m_pcsc = std::move(new_pcsc);
		m_pcsc_active.store(true, std::memory_order_release);
	}
}

std::shared_ptr<pcsc_driver> nfc_reader::get_pcsc() const
{
	std::lock_guard lock(m_device_mutex);
	return m_pcsc;
}

bool nfc_reader::fallback_to_fake_if_disconnected()
{
	if (!m_pcsc_active.load(std::memory_order_acquire))
	{
		return false;
	}

	const auto pcsc = get_pcsc();
	// Lock-free check: pcsc_driver::is_open() reads an atomic bool, so this never blocks on PC/SC I/O
	if (pcsc && pcsc->is_open())
	{
		return true;
	}

	// Reader was disconnected asynchronously; preserve m_device_name to avoid per-frame retry storms until config changes
	std::lock_guard lock(m_device_mutex);
	if (m_pcsc == pcsc && (!m_pcsc || !m_pcsc->is_open()))
	{
		m_pcsc_active.store(false, std::memory_order_release);
		m_pcsc.reset();
	}
	return m_pcsc_active.load(std::memory_order_acquire);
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

		if (req_len == 0)
		{
			return true;
		}
		if (uid.size() < req_len)
		{
			return false;
		}
		return std::memcmp(uid.data(), req_uid.data(), req_len) == 0;
	}

	constexpr std::array<u8, 6> default_iso14443_4_ats = {0x06, 0x75, 0x77, 0x81, 0x02, 0x80};
	constexpr std::array<u8, 8> default_felica_pmm = {0x03, 0x00, 0x4B, 0x02, 0x4F, 0x49, 0x8A, 0x8A};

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

	// Validates whether an SFR address (0xFF00..0xFFFF) is an accessible SFR according to
	// UM0701-02 Table 14 (List of SFR registers) and PN532/C1 Table 289.
	// Unrecognized SFR addresses result in a Syntax Error frame according to UM0701-02 §7.2.4 & §7.2.5.
	constexpr bool is_valid_sfr_address(u8 sfr_offset)
	{
		switch (sfr_offset)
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

	constexpr bool is_valid_register_address(u16 address)
	{
		if ((address & 0xFF00) == 0xFF00)
		{
			return is_valid_sfr_address(static_cast<u8>(address & 0xFF));
		}

		return true;
	}
	struct reg_default_entry
	{
		u16 addr;
		u8 val;
	};

	// Sorted PN532 POR register table (XRAM peripheral/CIU/RF tables + 80C51 SFRs)
	constexpr auto default_register_table = std::to_array<reg_default_entry>({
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
		{0xFFAA, 0x00}, {0xFFAB, 0x00}, {0xFFAC, 0x01}, {0xFFAD, 0x18}, {0xFFAE, 0x70}, {0xFFB0, 0xC0},
		{0xFFB8, 0x00}, {0xFFD8, 0x00}, {0xFFD9, 0xF8}, {0xFFDA, 0x00}, {0xFFDB, 0x00}, {0xFFE8, 0x00},
		{0xFFF4, 0xFF}, {0xFFF5, 0x00}, {0xFFF7, 0xF8}, {0xFFF8, 0x00}, {0xFFFC, 0xFF}, {0xFFFD, 0x00},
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

void nfc_reader::init_registers()
{
	static_assert(default_register_table.size() == reg_table_size);
	m_extra_registers.clear();
	for (usz i = 0; i < reg_table_size; ++i)
	{
		m_reg_values[i] = default_register_table[i].val;
	}

	// Dynamic GPIO reset states
	if (const auto idx = find_default_reg_index(0x6103))
		m_reg_values[*idx] = ((m_gpio_i0i1 & 0x02) << 4) | ((m_gpio_i0i1 & 0x01) << 3);
	if (const auto idx = find_default_reg_index(0xFFB0))
		m_reg_values[*idx] = 0xC0 | m_gpio_p3;
	if (const auto idx = find_default_reg_index(0xFFF7))
		m_reg_values[*idx] = 0xF8 | m_gpio_p7;
}

u8 nfc_reader::read_register_value(u16 address) const
{
	const u16 canonical_addr = canonicalize_register_address(address);

	u8 val = 0x00;
	bool found = false;
	if (const auto idx = find_default_reg_index(canonical_addr))
	{
		val = m_reg_values[*idx];
		found = true;
	}
	else
	{
		for (const auto& [addr, extra_val] : m_extra_registers)
		{
			if (addr == canonical_addr)
			{
				val = extra_val;
				found = true;
				break;
			}
		}
	}

	if (!found)
	{
		return 0x00;
	}

	switch (canonical_addr)
	{
	case 0x6103:
		// Bits 5 (pad_I1) and 3 (pad_I0) reflect hardware interface pins
		val = (val & ~0x28) | ((m_gpio_i0i1 & 0x02) << 4) | ((m_gpio_i0i1 & 0x01) << 3);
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
	case 0x6103: value = (value & 0x87) | ((m_gpio_i0i1 & 0x02) << 4) | ((m_gpio_i0i1 & 0x01) << 3); break;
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
			value = 0x00;
		else
			return;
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
		return false;

	if (!std::equal(start_code.begin(), start_code.end(), in.begin()))
		return false;

	if (std::equal(ack_frame.begin(), ack_frame.end(), in.begin()) ||
		std::equal(nack_frame.begin(), nack_frame.end(), in.begin())) // Further checks are not applicable for ACK and NACK, so simply return true
		return true;

	if (in.size() < sizeof(frame_header))
		return false;

	usz tfi_offset = 0; // TFI is the last byte of either header
	usz len = 0;
	u8 len_checksum = 0;
	frame_identifier tfi{};

	if (is_extended_frame(in)) // Extended Information Frame
	{
		if (in.size() < sizeof(extended_frame_header))
			return false;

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
		return false;

	// TFI + data + DCS
	u8 data_checksum = 0;
	for (usz i = tfi_offset; i < tfi_offset + len + 1; i++)
		data_checksum += in[i];

	return data_checksum == 0x00;
}

void nfc_reader::build_response(std::span<const u8> in)
{
	auto& out = m_exec_response;
	const bool strip_ambles = remove_pre_and_postamble();
	const usz in_size = in.size();
	const bool in_place = !in.empty() && in.data() == out.data() && in_size == out.size();

	if (!in_place)
	{
		out.clear();
	}

	if (in_size == 0)
	{
		out.reserve(error_frame.size() + 2);
		if (!strip_ambles)
			out.push_back(preamble);

		out.insert(out.end(), error_frame.begin(), error_frame.end());

		if (!strip_ambles)
			out.push_back(postamble);

		return;
	}

	const usz total_len = in_size + 1; // Including TFI
	const bool is_ext = (total_len > 0xFF);
	const usz hdr_len = is_ext ? sizeof(extended_frame_header) : sizeof(frame_header);
	const usz prefix_len = (strip_ambles ? 0 : 1) + hdr_len;

	out.reserve(prefix_len + in_size + sizeof(frame_footer) + 1);
	if (in_place)
	{
		out.resize(prefix_len + in_size);
		std::memmove(out.data() + prefix_len, out.data(), in_size);
	}
	else
	{
		out.resize(prefix_len);
		out.insert(out.end(), in.begin(), in.end());
	}

	const usz hdr_offset = strip_ambles ? 0 : 1;
	if (!strip_ambles)
		out[0] = preamble;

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

	u8 dcs = static_cast<u8>(0x00 - static_cast<u8>(frame_identifier::to_host));
	for (usz i = prefix_len; i < out.size(); ++i)
	{
		dcs -= out[i];
	}
	out.push_back(dcs);

	if (!strip_ambles)
		out.push_back(postamble);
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
		return card_type::mifare_ultralight;

	// Extensible classification point for future simulated card types (FeliCa, ISO14443-4, Type B, Jewel, DEP)
	if (card.size() >= mifare_uid_size)
		return card_type::mifare_classic;

	return card_type::unknown;
}

std::optional<std::array<u8, mifare_uid_size>> nfc_reader::get_card_uid(std::span<const u8> card) const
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

std::span<const u8> nfc_reader::get_card_uid_bytes(std::span<const u8> card, std::array<u8, 7>& out_uid) const
{
	const auto card_t = get_card_type(card);
	if (card_t == card_type::mifare_ultralight)
	{
		// MIFARE Ultralight / EV1: 7-byte UID ([0..2] = SN0..SN2, [4..7] = SN3..SN6)
		if (card.size() < 8)
		{
			return {};
		}

		out_uid = {card[0], card[1], card[2], card[4], card[5], card[6], card[7]};
		return out_uid;
	}
	else if (card_t == card_type::iso14443_4 || (card_t == card_type::mifare_classic && is_7byte_classic_uid(card)))
	{
		if (card.size() >= 7)
		{
			std::memcpy(out_uid.data(), card.data(), 7);
			return out_uid;
		}
	}

	// MIFARE Classic 1K / 4K 4-byte NUID from Block 0 (bytes 0..3)
	if (card.size() < mifare_uid_size)
	{
		return {};
	}

	std::memcpy(out_uid.data(), card.data(), mifare_uid_size);
	return std::span<const u8>(out_uid.data(), mifare_uid_size);
}

nfc_reader::mifare_block_info nfc_reader::get_mifare_block_info(u8 block)
{
	mifare_block_info info{};
	if (block < 128)
	{
		// Sectors 0..31: 4 blocks per sector (Mifare Classic 1K / 4K lower sectors)
		info.sector = block / 4;
		info.block_rel = block % 4;
		info.trailer_block = info.sector * 4 + 3;
		info.is_trailer = (info.block_rel == 3);
		info.cond_index = info.block_rel;
	}
	else
	{
		// Sectors 32..39: 16 blocks per sector (Mifare Classic 4K upper sectors)
		info.sector = static_cast<u8>(32 + (block - 128) / 16);
		info.block_rel = static_cast<u8>((block - 128) % 16);
		info.trailer_block = static_cast<u8>(128 + (info.sector - 32) * 16 + 15);
		info.is_trailer = (info.block_rel == 15);

		// NXP MF1S703x Table 5: 15 data blocks grouped into 3 access condition sets
		if (info.block_rel < 5)
			info.cond_index = 0;
		else if (info.block_rel < 10)
			info.cond_index = 1;
		else if (info.block_rel < 15)
			info.cond_index = 2;
		else
			info.cond_index = 3; // Block 15 is Sector Trailer
	}
	return info;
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

nfc_reader::access_bits nfc_reader::get_access_bits(std::span<const u8> trailer, u8 cond_index)
{
	if (trailer.size() < mifare_block_size || cond_index >= 4)
	{
		return {};
	}

	const u8 b6 = trailer[6];
	const u8 b7 = trailer[7];
	const u8 b8 = trailer[8];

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

bool nfc_reader::are_sector_access_bits_valid(std::span<const u8> trailer)
{
	if (trailer.size() < mifare_block_size)
	{
		return false;
	}

	for (u8 cond_idx = 0; cond_idx < 4; ++cond_idx)
	{
		if (!get_access_bits(trailer, cond_idx).valid)
		{
			return false;
		}
	}
	return true;
}

std::array<u8, mifare_block_size> nfc_reader::format_value_block(s32 value, u8 addr)
{
	std::array<u8, mifare_block_size> b{};
	write_to_ptr<le_t<s32>>(b, 0, value);
	write_to_ptr<le_t<s32>>(b, 4, ~value);
	write_to_ptr<le_t<s32>>(b, 8, value);

	const u8 inv_a = static_cast<u8>(~addr);
	b[12] = addr;
	b[13] = inv_a;
	b[14] = addr;
	b[15] = inv_a;

	return b;
}

bool nfc_reader::get_value_from_block(std::span<const u8> block, s32& out_value, u8& out_addr)
{
	if (block.size() < mifare_block_size)
		return false;

	for (usz i = 0; i < 4; ++i)
	{
		if (block[i] != static_cast<u8>(~block[4 + i]))
			return false;
		if (block[i] != block[8 + i])
			return false;
	}

	if (block[12] != static_cast<u8>(~block[13]) || block[12] != block[14] || block[13] != block[15])
		return false;

	out_value = read_from_ptr<le_t<s32>>(block, 0);
	out_addr = block[12];
	return true;
}

void nfc_reader::reset_card_session()
{
	m_authenticated_sector = -1;
	m_authenticated_key = auth_key::none;
	m_ul_authenticated = false;
	m_transfer_buffer_valid = false;
	m_transfer_buffer.fill(0);
}

void nfc_reader::reset_target_state()
{
	reset_card_session();
	m_ul_auth_fail_count = 0;
	m_target_state = 0x00;
	m_initiator_state = initiator_target_state::released;
	if (const auto pcsc = get_pcsc())
	{
		pcsc->invalidate_card_cache();
	}
}

void nfc_reader::append_type_a_target_data(u8 tg, u16 atqa_wire, u8 sak, std::span<const u8> uid, std::span<const u8> ats)
{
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

void nfc_reader::append_fake_type_a_target(u8 tg, card_type card_t, std::span<const u8> card, std::span<const u8> uid_bytes)
{
	if (card_t == card_type::mifare_ultralight)
	{
		append_type_a_target_data(tg, 0x4400, 0x00, uid_bytes);
		return;
	}
	if (card_t == card_type::iso14443_4)
	{
		const auto ats = (m_parameters_flags.load(std::memory_order_relaxed) & (1 << 4))
			? std::span<const u8>(default_iso14443_4_ats)
			: std::span<const u8>{};
		append_type_a_target_data(tg, 0x4403, 0x20, uid_bytes, ats);
		return;
	}

	const bool is_4k = is_4k_card(card);
	const bool is_7b = (uid_bytes.size() == 7);
	const u8 sak = is_4k ? 0x18 : ((!is_7b && card.size() >= 8 && card[5] != 0) ? card[5] : 0x08);
	u16 atqa_wire = is_4k ? 0x0200 : 0x0400;
	if (!is_7b && card.size() >= 8 && (card[6] != 0 || card[7] != 0))
	{
		atqa_wire = static_cast<u16>((card[6] << 8) | card[7]);
	}
	else if (is_7b)
	{
		atqa_wire |= 0x4000; // MF1S50YYX Table 11: 0x4400 (1K 7B), 0x4200 (4K 7B)
	}
	append_type_a_target_data(tg, atqa_wire, sak, uid_bytes);
}

void nfc_reader::append_felica_pol_res(u8 tg, std::span<const u8> idm, std::span<const u8> pmm, std::optional<u16> sys_code)
{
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

bool nfc_reader::handle_ultralight_exchange(u8 res, std::span<const u8> data_out, std::vector<u8>& card)
{
	if (data_out.empty())
	{
		build_response();
		return true;
	}

	const usz total_pages_sz = card.size() / 4;
	if (total_pages_sz < 16 || total_pages_sz > 255)
	{
		build_response({res, static_cast<u8>(status::timeout)});
		return true;
	}

	const u8 total_pages = static_cast<u8>(total_pages_sz);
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
	case 0x60: // GET_VERSION (1B on EV1) or invalid Classic Auth A
	{
		if (data_out.size() == 1 && is_ev1)
		{
			const u8 storage = is_ul11 ? 0x0B : 0x0E;
			build_response({res, static_cast<u8>(status::success), 0x00, 0x04, 0x03, 0x01, 0x01, 0x00, storage, 0x03});
			return true;
		}
		build_response({res, static_cast<u8>(status::timeout)});
		return true;
	}
	case 0x61: // MIFARE Classic Auth B (unsupported)
	{
		build_response({res, static_cast<u8>(status::timeout)});
		return true;
	}
	case 0x1B: // PWD_AUTH (MF0ULX1 §10.7)
	{
		if (data_out.size() != 5)
		{
			build_response();
			return true;
		}
		if (!is_ev1 || (authlim != 0 && m_ul_auth_fail_count >= authlim))
		{
			m_ul_authenticated = false;
			build_response({res, static_cast<u8>(status::timeout)});
			return true;
		}

		const usz pwd_off = static_cast<usz>(pwd_page) * 4;
		if (std::memcmp(data_out.data() + 1, card.data() + pwd_off, 4) == 0)
		{
			m_ul_authenticated = true;
			m_ul_auth_fail_count = 0;
			const usz pack_off = static_cast<usz>(pack_page) * 4;
			build_response({res, static_cast<u8>(status::success), card[pack_off], card[pack_off + 1]});
		}
		else
		{
			m_ul_authenticated = false;
			if (authlim != 0 && m_ul_auth_fail_count < 0xFF)
			{
				++m_ul_auth_fail_count;
			}
			build_response({res, static_cast<u8>(status::timeout)});
		}
		return true;
	}
	case static_cast<u8>(mifare_cmd::read_16_bytes): // 0x30 READ (4 pages with roll-over)
	{
		if (data_out.size() != 2)
		{
			build_response();
			return true;
		}
		const u8 page = data_out[1];
		if (page >= total_pages)
		{
			build_response({res, static_cast<u8>(status::timeout)});
			return true;
		}

		u8 wrap_pages = total_pages;
		if (is_ev1 && prot && !m_ul_authenticated && auth0 < total_pages)
		{
			if (page >= auth0)
			{
				build_response({res, static_cast<u8>(status::timeout)});
				return true;
			}
			wrap_pages = auth0;
		}

		in_data_exchange_response resp{};
		resp.cmd = res;
		resp.status = static_cast<u8>(status::success);
		for (usz i = 0; i < 4; ++i)
		{
			const u8 src_page = static_cast<u8>((page + i) % wrap_pages);
			read_page_bytes(src_page, resp.block.data() + i * 4);
		}
		build_response(to_bytes(resp));
		return true;
	}
	case 0x3A: // FAST_READ (MF0ULX1 §10.3)
	{
		if (data_out.size() != 3)
		{
			build_response();
			return true;
		}
		const u8 start_page = data_out[1];
		const u8 end_page = data_out[2];
		if (!is_ev1 || start_page > end_page || end_page >= total_pages)
		{
			build_response({res, static_cast<u8>(status::timeout)});
			return true;
		}
		if (prot && !m_ul_authenticated && end_page >= auth0)
		{
			build_response({res, static_cast<u8>(status::timeout)});
			return true;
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
	case static_cast<u8>(mifare_cmd::write_4_bytes):  // 0xA2 WRITE (4B)
	case static_cast<u8>(mifare_cmd::write_16_bytes): // 0xA0 COMPATIBILITY_WRITE (16B -> first 4B)
	{
		const usz expected_len = (cmd == static_cast<u8>(mifare_cmd::write_4_bytes)) ? 6 : 18;
		if (data_out.size() != expected_len)
		{
			build_response();
			return true;
		}

		const u8 page = data_out[1];
		if (page < 2 || page >= total_pages)
		{
			build_response({res, static_cast<u8>(status::timeout)});
			return true;
		}
		if (is_ev1 && !m_ul_authenticated && page >= auth0)
		{
			build_response({res, static_cast<u8>(status::timeout)});
			return true;
		}
		if (is_ev1 && cfglck && (page == cfg0_page || page == cfg1_page))
		{
			build_response({res, static_cast<u8>(status::timeout)});
			return true;
		}

		// Static lock checks (Page 2 bytes 2..3)
		const u8 lock0 = card[10];
		const u8 lock1 = card[11];
		if ((page == 3 && (lock0 & 0x08)) ||
			(page >= 4 && page <= 7 && (lock0 & (1 << page))) ||
			(page >= 8 && page <= 15 && (lock1 & (1 << (page - 8)))))
		{
			build_response({res, static_cast<u8>(status::timeout)});
			return true;
		}

		// Dynamic lock checks for MF0UL21 (Page 0x24 covering pages 0x10..0x23)
		if (is_ul21 && page >= 16 && page <= 35)
		{
			const usz dl_off = 0x24 * 4;
			const bool dyn_locked = (page <= 31)
				? ((card[dl_off] & (1 << ((page - 16) / 2))) != 0)
				: ((card[dl_off + 1] & (1 << ((page - 32) / 2))) != 0);
			if (dyn_locked)
			{
				build_response({res, static_cast<u8>(status::timeout)});
				return true;
			}
		}

		const std::span<const u8> wdata = data_out.subspan(2, 4);
		if (page == 2)
		{
			// Bytes 0..1 unaffected; bytes 2..3 bitwise OR'd respecting BL freeze bits
			u8 allow0 = 0xFF;
			if (lock0 & 0x01) allow0 &= ~0x08; // BL_OTP freezes L_OTP
			if (lock0 & 0x02) allow0 &= ~0xF0; // BL9-4 freezes L4..L7
			u8 allow1 = 0xFF;
			if (lock0 & 0x02) allow1 &= ~0x03; // BL9-4 freezes L8..L9
			if (lock0 & 0x04) allow1 &= ~0xFC; // BL15-10 freezes L10..L15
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
			const usz dl_off = 0x24 * 4;
			const u8 bl = card[dl_off + 2];
			u8 allow2 = 0xFF;
			if (bl & 0x01) allow2 &= ~0x03;
			if (bl & 0x02) allow2 &= ~0x0C;
			if (bl & 0x04) allow2 &= ~0x30;
			if (bl & 0x08) allow2 &= ~0xC0;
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
		build_response({res, static_cast<u8>(status::timeout)});
		return true;
	}
}

void nfc_reader::build_dep_activation_response(u8 res, bool include_tg, bool is_pcsc, std::span<const u8> card)
{
	if (!is_pcsc && !card.empty() && get_card_type(card) == card_type::nfcip_dep && card.size() >= 10)
	{
		m_initiator_state = initiator_target_state::selected;
		m_exec_response.assign({res, static_cast<u8>(status::success)});
		if (include_tg)
		{
			m_exec_response.push_back(0x01); // Tg: Logical target number
		}
		m_exec_response.insert(m_exec_response.end(), card.begin(), card.begin() + 10); // NFCID3t (10B)
		m_exec_response.insert(m_exec_response.end(), {0x00, 0x00, 0x00, 0x0E, 0x00});  // DIDt, BSt, BRt, TO, PPt
		build_response(m_exec_response);
		return;
	}

	build_response({res, static_cast<u8>(status::timeout)});
}

nfc_reader::mifare_check_result nfc_reader::check_mifare_block_access(std::span<const u8> card, u8 block, bool allow_trailer, bool allow_block_0) const
{
	const usz total_blocks = is_4k_card(card) ? mifare_4k_blocks : mifare_1k_blocks;
	if (block >= total_blocks)
	{
		return {.error = status::timeout};
	}

	const auto info = get_mifare_block_info(block);

	// Must be authenticated to the target block's sector
	if (m_authenticated_sector != info.sector || m_authenticated_key == auth_key::none)
	{
		return {.error = status::mifare_auth_error};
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
	const u8 c = (bits.c1 << 2) | (bits.c2 << 1) | bits.c3;
	return {info, bits, c, offset, status::success};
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

	m_worker_stop.store(false, std::memory_order_release);
	m_worker_running.store(true, std::memory_order_release);
	m_worker_thread = std::thread([this]()
	{
		worker_loop();
	});
}

void nfc_reader::start_worker()
{
	std::lock_guard lifecycle_lock(m_worker_lifecycle_mutex);
	ensure_worker_started_locked();
}

void nfc_reader::stop_worker()
{
	std::lock_guard lifecycle_lock(m_worker_lifecycle_mutex);
	if (!m_worker_running.load(std::memory_order_acquire) && !m_worker_thread.joinable())
	{
		return;
	}

	{
		std::lock_guard lock(m_task_mutex);
		m_worker_stop.store(true, std::memory_order_release);
		m_task_queue.clear();
		m_task_seq.store(0, std::memory_order_release);
		m_task_cv.notify_all();
	}

	if (m_worker_thread.joinable())
	{
		m_worker_thread.join();
	}
	m_worker_running.store(false, std::memory_order_release);
}

void nfc_reader::worker_loop()
{
	while (true)
	{
		worker_task task;
		{
			std::unique_lock lock(m_task_mutex);
			m_task_cv.wait(lock, [this]()
			{
				return m_worker_stop.load(std::memory_order_acquire) || !m_task_queue.empty();
			});
			if (m_worker_stop.load(std::memory_order_acquire) && m_task_queue.empty())
			{
				break;
			}

			// Only skip obsolete non-mutating polling/status requests when newer commands arrived
			const auto extract_cmd_byte = [](std::span<const u8> frame) -> u8
			{
				const usz hdr_off = is_extended_frame(frame) ? sizeof(extended_frame_header) : sizeof(frame_header);
				return (frame.size() > hdr_off) ? frame[hdr_off] : 0xFF;
			};
			while (m_task_queue.size() > 1 && m_task_queue.front().id < m_task_seq.load(std::memory_order_acquire))
			{
				const u8 front_cmd = extract_cmd_byte(m_task_queue.front().frame);
				if (front_cmd != static_cast<u8>(command_code::get_general_status) &&
					front_cmd != static_cast<u8>(command_code::in_list_passive_target) &&
					front_cmd != static_cast<u8>(command_code::in_auto_poll))
				{
					break;
				}
				m_task_queue.pop_front();
			}

			task = std::move(m_task_queue.front());
			m_task_queue.pop_front();
		}

		{
			std::vector<u8> dummy_card;
			std::lock_guard exec_lock(m_exec_mutex);
			execute_command(task.frame, dummy_card, false);

			{
				std::lock_guard buffer_lock(m_buffer_mutex);
				// Check m_task_seq while holding m_buffer_mutex so process_request cannot clear/increment between check and write
				if (task.id == m_task_seq.load(std::memory_order_acquire) && !m_exec_response.empty())
				{
					if (m_response_offset == no_response_offset && m_tx_read_pos == m_tx_buffer.size())
					{
						// Host already consumed ACK; hand off response buffer without copying or losing capacity
						m_tx_buffer.clear();
						m_tx_buffer.swap(m_exec_response);
						m_tx_read_pos = 0;
						m_response_offset = 0;
					}
					else
					{
						m_response_offset = m_tx_buffer.size();
						m_tx_buffer.insert(m_tx_buffer.end(), m_exec_response.begin(), m_exec_response.end());
					}
				}
				m_exec_response.clear();
			}
		}
	}
}

void nfc_reader::dispatch_async_command(u64 task_id, std::span<const u8> frame)
{
	std::lock_guard lifecycle_lock(m_worker_lifecycle_mutex);
	ensure_worker_started_locked();
	{
		std::lock_guard lock(m_task_mutex);
		m_task_queue.push_back({
			task_id,
			std::vector<u8>(frame.begin(), frame.end())
		});
		m_task_cv.notify_one();
	}
}

void nfc_reader::process_request(const std::vector<u8>& in, std::string_view device_name, std::vector<u8>& card, bool card_tapped)
{
	if (m_buzzer)
	{
		m_buzzer->check_device();
	}

	const std::span<const u8> frame = find_frame(in);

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
		++m_task_seq;
		reset_tx_buffer_locked();
		return;
	}

	set_device_name(device_name);

	const bool is_pcsc = fallback_to_fake_if_disconnected();
	const auto enqueue_async = [&]()
	{
		// Allocate task_id while holding m_buffer_mutex so superseded checks cannot race with buffer reset
		u64 task_id = 0;
		{
			std::lock_guard lock(m_buffer_mutex);
			task_id = ++m_task_seq;
			reset_tx_buffer_locked();
			append_ack_to_tx();
		}
		dispatch_async_command(task_id, frame);
	};

	if (!is_pcsc)
	{
		// Avoid blocking the USB/emulator thread if the PC/SC worker is still unwinding after an unplug
		std::unique_lock exec_lock(m_exec_mutex, std::defer_lock);
		if (m_worker_running.load(std::memory_order_acquire))
		{
			if (!exec_lock.try_lock())
			{
				enqueue_async();
				return;
			}
		}
		else
		{
			exec_lock.lock();
		}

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
		}
		m_exec_response.clear();
		return;
	}

	// Real hardware PC/SC reader mode:
	// 1. Immediately acknowledge the verified frame to the host (host will read ACK first without delay)
	// 2. Asynchronously execute the PC/SC command on worker thread without blocking the thread calling this function
	enqueue_async();
}

void nfc_reader::execute_command(std::span<const u8> frame, std::vector<u8>& card, bool card_tapped)
{
	std::lock_guard lock(m_exec_mutex);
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

	const auto command = static_cast<command_code>(::at32(payload, 0));
	const u8 res = response_code(command);

	const auto send_passthru_response = [&](bool ok)
	{
		if (ok)
		{
			m_exec_response.insert(m_exec_response.begin(), {res, static_cast<u8>(status::success)});
			build_response(m_exec_response);
		}
		else
		{
			build_response({res, static_cast<u8>(status::timeout)});
		}
	};

	switch (command)
	{
	case command_code::diagnose:
	{
		// -------------------------------------------------------------------------
		// 7.2.1 Diagnose (0x00)
		// Performs internal self-diagnosis and communication testing routines.
		//
		// Expected Request Frame Parameters:
		//   Length: >= 2 bytes
		//   Data:   [0] 0x00 (Command Code)
		//           [1] NumTst (1 byte):
		//                 0x00: Communication Line Test
		//                 0x01: ROM Test
		//                 0x02: RAM Test
		//                 0x04: Polling Test to Target
		//                 0x05: Echo Back Test
		//                 0x06: Attention Request Test / Card Presence Detection
		//                 0x07: Antenna Test
		//           [2..n] InParam: Test-specific parameters
		//
		// Expected Response Frame Parameters:
		//   Length: Variable (1 to 263 bytes payload; no response for NumTst=0x05)
		//   Data:   [0] 0x01 (Response Code)
		//           [1..m] OutParam: Test-specific result bytes:
		//                 0x00: Echoes NumTst + InParam (m = InParam.size() + 1)
		//                 0x01, 0x02: 0x00 (OK) or 0xFF (NG) (1 byte)
		//                 0x04: Number of polling fails (1 byte, 0..128)
		//                 0x05: Infinite loop, no response frame returned
		//                 0x06: 0x00 (Target present) or non-zero (NG) (1 byte)
		//                 0x07: 0x00 (Antenna detected) or non-zero (NG) (1 byte)
		// -------------------------------------------------------------------------
		if (payload.size() < 2)
		{
			build_response();
			break;
		}

		const u8 num_tst = payload[1];
		switch (num_tst)
		{
		case 0x00: // Communication Line Test: Echo back NumTst + InParam
		{
			if (payload.size() > 264)
			{
				build_response();
				break;
			}

			const auto echo_params = payload.subspan(1);
			m_exec_response.assign({res});
			m_exec_response.insert(m_exec_response.end(), echo_params.begin(), echo_params.end());
			build_response(m_exec_response);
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
			const bool target_active = (m_initiator_state != initiator_target_state::released) &&
				(card_tapped || (is_pcsc && pcsc->get_card_status().present));
			build_response({res, static_cast<u8>(target_active ? status::success : status::timeout)});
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
		// -------------------------------------------------------------------------
		// 7.2.2 GetFirmwareVersion (0x02)
		// Retrieves the IC model, embedded firmware version, and supported standards.
		//
		// Expected Request Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x02 (Command Code)
		//
		// Expected Response Frame Parameters:
		//   Length: 5 bytes
		//   Data:   [0] 0x03 (Response Code)
		//           [1] IC (0x32 for PN532; 0x33 for RC-S620/S)
		//           [2] Ver (Firmware major version, e.g. 0x01)
		//           [3] Rev (Firmware minor revision, e.g. 0x06 for v1.6, 0x30 for v1.48)
		//           [4] Support bitmask (0x07: bit 0=ISO14443A, bit 1=ISO14443B, bit 2=ISO18092)
		// -------------------------------------------------------------------------
		if (payload.size() != 1)
		{
			build_response();
			break;
		}

		build_response(to_bytes(get_firmware_version_response{}));
		break;
	}
	case command_code::get_general_status:
	{
		// -------------------------------------------------------------------------
		// 7.2.3 GetGeneralStatus (0x04)
		// Inspects current situation of the PN532: last error, RF field, targets, SAM.
		//
		// Expected Request Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x04 (Command Code)
		//
		// Expected Response Frame Parameters:
		//   Length: 5 bytes (0 targets) to 13 bytes (2 targets)
		//   Data:   [0] 0x05 (Response Code)
		//           [1] Err (Latest error code, cleared after reading)
		//           [2] Field (0x01 if external RF field present, else 0x00)
		//           [3] NbTg (Number of targets currently controlled: 0, 1, or 2)
		//           For each target (4 bytes each):
		//             [+0] Tg (Logical target number: 1 or 2)
		//             [+1] BrRx (Rx bit rate: 0x00=106k, 0x01=212k, 0x02=424k)
		//             [+2] BrTx (Tx bit rate: 0x00=106k, 0x01=212k, 0x02=424k)
		//             [+3] Type (Modulation: 0x00=Mifare/ISO14443A, 0x10=FeliCa, etc.)
		//           [Last] SAM status (Status of SAM connection and CLAD line)
		// -------------------------------------------------------------------------
		if (payload.size() != 1)
		{
			build_response();
			break;
		}

		const u8 last_err = m_last_error;
		m_last_error = 0x00; // Cleared after reading per UM0701-02 §7.2.3

		if (is_pcsc)
		{
			if (m_initiator_state != initiator_target_state::released)
			{
				const auto info = pcsc->get_card_status();
				if (info.present)
				{
					const u8 br = info.is_felica ? ((info.felica_speed == 2) ? 0x02 : 0x01) : 0x00;
					const u8 type = info.is_felica ? 0x10 : (info.is_type_b ? 0x03 : 0x00);
					build_response({
						res,
						last_err,
						0x00,
						0x01,
						0x01,
						br,
						br,
						type,
						0x00
					});
					break;
				}
			}
			build_response({
				res,
				last_err,
				0x00,
				0x00,
				0x00
			});
			break;
		}

		if (card_tapped && m_initiator_state != initiator_target_state::released)
		{
			const auto card_t = get_card_type(card);
			u8 br_rx = 0x00; // 106 kbps
			u8 br_tx = 0x00; // 106 kbps
			u8 type = 0x00;  // Mifare / ISO14443-3A / ISO14443-4

			if (card_t == card_type::felica)
			{
				br_rx = 0x01; // 212 kbps default for FeliCa
				br_tx = 0x01; // 212 kbps default for FeliCa
				type = 0x10;  // FeliCa / ISO18092 passive 212/424 kbps
			}
			else if (card_t == card_type::jewel)
			{
				type = 0x02; // Innovision Jewel tag
			}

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
		// -------------------------------------------------------------------------
		// 7.2.4 ReadRegister (0x06)
		// Reads internal registers (SFRs: 0xFF00-0xFFFF, CIU: 0x6300-0x633F).
		//
		// Expected Request Frame Parameters:
		//   Length: 1 + 2*n bytes (n >= 1)
		//   Data:   [0] 0x06 (Command Code)
		//           [1..2*n] ADR_H ADR_L pairs (16-bit big-endian addresses)
		//
		// Expected Response Frame Parameters:
		//   Length: 1 + n bytes
		//   Data:   [0] 0x07 (Response Code)
		//           [1..n] VAL1..VALn (Register values)
		// -------------------------------------------------------------------------
		if (payload.size() < 3 || ((payload.size() - 1) % 2 != 0))
		{
			build_response();
			break;
		}

		const usz num_addrs = (payload.size() - 1) / 2;

		// UM0701-02 §7.2.4: Unknown SFR address results in a syntax error.
		bool syntax_error = false;
		for (usz i = 0; i < num_addrs; ++i)
		{
			const u16 addr = (static_cast<u16>(payload[1 + 2 * i]) << 8) | payload[2 + 2 * i];
			if (!is_valid_register_address(addr))
			{
				syntax_error = true;
				break;
			}
		}

		if (syntax_error)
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
		// -------------------------------------------------------------------------
		// 7.2.5 WriteRegister (0x08)
		// Overwrites internal SFR or CIU registers.
		//
		// Expected Request Frame Parameters:
		//   Length: 1 + 3*n bytes (n >= 1)
		//   Data:   [0] 0x08 (Command Code)
		//           [1..3*n] ADR_H ADR_L VAL triplets (16-bit address and 8-bit value)
		//
		// Expected Response Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x09 (Response Code)
		// -------------------------------------------------------------------------
		if (payload.size() < 4 || ((payload.size() - 1) % 3 != 0))
		{
			build_response();
			break;
		}

		const usz num_triplets = (payload.size() - 1) / 3;

		// Validate all addresses before applying writes (atomic rejection per UM0701-02 §7.2.5)
		bool syntax_error = false;
		for (usz i = 0; i < num_triplets; ++i)
		{
			const u16 addr = (static_cast<u16>(payload[1 + 3 * i]) << 8) | payload[2 + 3 * i];
			if (!is_valid_register_address(addr))
			{
				syntax_error = true;
				break;
			}
		}

		if (syntax_error)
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
		// -------------------------------------------------------------------------
		// 7.2.6 ReadGPIO (0x0C)
		// Reads current port state of P3, P7, and interface mode lines I0/I1.
		//
		// Expected Request Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x0C (Command Code)
		//
		// Expected Response Frame Parameters:
		//   Length: 4 bytes
		//   Data:   [0] 0x0D (Response Code)
		//           [1] P3: Port 3 GPIO status (bits 0..5: P30..P35)
		//           [2] P7: Port 7 GPIO status (bit 1: P71, bit 2: P72)
		//           [3] I0I1: Interface selection lines (bit 0: I0, bit 1: I1)
		// -------------------------------------------------------------------------
		if (payload.size() != 1)
		{
			build_response();
			break;
		}

		read_gpio_response resp{};
		resp.p3 = m_gpio_p3;
		resp.p7 = m_gpio_p7;
		resp.i0i1 = m_gpio_i0i1;
		build_response(to_bytes(resp));
		break;
	}
	case command_code::write_gpio:
	{
		// -------------------------------------------------------------------------
		// 7.2.7 WriteGPIO (0x0E)
		// Applies output values to general-purpose ports P3 and P7 simultaneously.
		//
		// Expected Request Frame Parameters:
		//   Length: 3 bytes
		//   Data:   [0] 0x0E (Command Code)
		//           [1] P3 (Bit 7: Val=1 validates, bits 0..5: P30..P35 output value)
		//           [2] P7 (Bit 7: Val=1 validates, bit 1: P71, bit 2: P72 output value)
		//
		// Expected Response Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x0F (Response Code)
		// -------------------------------------------------------------------------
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
		// -------------------------------------------------------------------------
		// 7.2.8 SetSerialBaudRate (0x10)
		// Configures HSU (High Speed UART) interface baud rate.
		//
		// Expected Request Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x10 (Command Code)
		//           [1] BR (0x00: 9600, 0x01: 19200, 0x02: 38400, 0x03: 57600,
		//                   0x04: 115200 (default), 0x05: 230400, 0x06: 460800,
		//                   0x07: 921600, 0x08: 1288000)
		//
		// Expected Response Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x11 (Response Code)
		//   Note: The ACK and response frame are returned at the current baud rate
		//         before the baud rate switch takes effect.
		// -------------------------------------------------------------------------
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
		// -------------------------------------------------------------------------
		// 7.2.9 SetParameters (0x12)
		// Configures internal firmware flags and behavior.
		//
		// Expected Request Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x12 (Command Code)
		//           [1] Flags bitmask:
		//                 Bit 0: fNADUsed (Use NAD in DEP / ISO14443-4 PCD)
		//                 Bit 1: fDIDUsed (Use DID/CID in DEP / ISO14443-4 PCD)
		//                 Bit 2: fAutomaticATR_RES (Auto-generate ATR_RES in Target mode)
		//                 Bit 3: RFU (Must be set to 0 for PN532; Must be set to 1 for RC-S620/S)
		//                 Bit 4: fAutomaticRATS (Auto-generate RATS in ISO14443-4 PCD mode)
		//                 Bit 5: fISO14443-4_PICC (Enable ISO14443-4 PICC emulation)
		//                 Bit 6: fRemovePrePostAmble (Suppress Preamble and Postamble)
		//                 Bit 7: RFU (Must be set to 0)
		//
		// Expected Response Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x13 (Response Code)
		// -------------------------------------------------------------------------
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
		// -------------------------------------------------------------------------
		// 7.2.10 SAMConfiguration (0x14)
		// Configures the internal data flow switch for SAM (Security Access Module).
		//
		// Requires further hardware implementation (Physical SAM interface and secure element communication)
		//
		// Expected Request Frame Parameters:
		//   Length: 2 to 4 bytes
		//   Data:   [0] 0x14 (Command Code)
		//           [1] Mode:
		//                 0x01: Normal Mode (SAM not used, default)
		//                 0x02: Virtual Card (PN532+SAM seen as one contactless card)
		//                 0x03: Wired Card (Host controller accesses SAM directly)
		//                 0x04: Dual Card (PN532 Target and SAM both visible)
		//           [2] Timeout (optional for Modes 1/3/4; mandatory for Mode 2):
		//                 Timeout value in units of 50ms (0x00 = no timeout, max 12.75s)
		//           [3] IRQ (optional):
		//                 0x00: P70_IRQ pin remains High
		//                 0x01: P70_IRQ pin driven by PN532 (default)
		//
		// Expected Response Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x15 (Response Code)
		// -------------------------------------------------------------------------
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

		m_sam_mode = payload[1];
		build_response({res});
		break;
	}
	case command_code::power_down:
	{
		// -------------------------------------------------------------------------
		// 7.2.11 PowerDown (0x16)
		// Puts the PN532 and RF frontend into power-down mode to save energy.
		//
		// Expected Request Frame Parameters:
		//   Length: 2 to 3 bytes
		//   Data:   [0] 0x16 (Command Code)
		//           [1] WakeUpEnable bitmask:
		//                 Bit 0: INT0 (P32), Bit 1: INT1 (P33)
		//                 Bit 3: RFLevelDetector
		//                 Bit 4: HSU (5th rising edge)
		//                 Bit 5: SPI (NSS low)
		//                 Bit 6: GPIO
		//                 Bit 7: I2C (address match)
		//           [2] GenerateIRQ (optional): 0x01 asserts P70_IRQ on RF wake up
		//
		// Expected Response Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x17 (Response Code)
		//           [1] Status (0x00 = Success)
		// -------------------------------------------------------------------------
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
		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::reset:
	{
		// -------------------------------------------------------------------------
		// 8.2.5 Reset (0x18) - Sony RC-S620/S Specification
		// Transitions operating mode back to Mode 0 (Idle / Standby) and clears target context.
		//
		// Expected Request Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x18 (Command Code)
		//           [1] Function (0x01 fixed for RC-S620/S)
		//
		// Expected Response Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x19 (Response Code)
		// -------------------------------------------------------------------------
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
		build_response({res});
		break;
	}
	case command_code::rf_configuration:
	{
		// -------------------------------------------------------------------------
		// 7.3.1 RFConfiguration (0x32)
		// Configures RF analog registers, timeouts, retries, and field status.
		//
		// Expected Request Frame Parameters:
		//   Length: Variable (2 to 13 bytes)
		//   Data:   [0] 0x32 (Command Code)
		//           [1] CfgItem (Configuration Item ID):
		//                 0x01: RF Field (1B: AutoRFCA, RF on/off)
		//                 0x02: Various timings (3B: RFU, fATR_RES_Timeout, fRetryTimeout)
		//                 0x04: MaxRtyCOM (1B: Max retry count in non-DEP communications)
		//                 0x05: MaxRetries (3B: MxRtyATR, MxRtyPSL, MxRtyPassiveActivation)
		//                 0x0A: Analog 106k Type A (11B CIU register values)
		//                 0x0B: Analog 212/424k (8B CIU register values)
		//                 0x0C: Analog Type B (3B CIU register values)
		//                 0x0D: Analog 212/424/848k ISO14443-4 (9B CIU register values)
		//                 0x81: Additional wait time for Target ID acquisition (Sony RC-S620/S extension, 1B)
		//                 0x82: DEP timeout parameters (Sony RC-S620/S extension, 3B: gbyAtrResTo, gbyRtox, gbyTargetStoTo)
		//           [2..n] ConfigurationData: Specific to CfgItem
		//
		// Expected Response Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x33 (Response Code)
		// -------------------------------------------------------------------------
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

			const auto set_reg_bits = [&](u16 addr, u8 mask, bool enable)
			{
				const u8 cur = read_register_value(addr);
				write_register_value(addr, enable ? (cur | mask) : (cur & ~mask));
			};
			const u8 rf_field = payload[2];
			// Bit 0: RF on/off -> CIU_TxControl (0x6304) Tx1RFEn/Tx2RFEn
			set_reg_bits(0x6304, 0x03, (rf_field & 0x01) != 0);
			// Bit 1: AutoRFCA -> CIU_TxAuto (0x6305) CAOn/InitialRFOn
			set_reg_bits(0x6305, 0x0C, (rf_field & 0x02) != 0);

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

			m_atr_res_timeout = payload[3];
			m_retry_timeout = payload[4];
			build_response({res});
			break;
		}
		case 0x04: // MaxRtyCOM (1 byte)
		{
			if (payload.size() != 3)
			{
				build_response();
				break;
			}

			m_max_rty_com = payload[2];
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

			m_mx_rty_atr = payload[2];
			m_mx_rty_psl = payload[3];
			m_mx_rty_passive_activation = payload[4];
			build_response({res});
			break;
		}
		case 0x0A: // Analog 106k Type A (11 bytes)
		{
			if (payload.size() != 13)
			{
				build_response();
				break;
			}

			// Table 19: 11 bytes of analog settings for 106 kbps type A
			write_register_value(0x6316, payload[2]);  // CIU_RFCfg
			write_register_value(0x6317, payload[3]);  // CIU_GsNOn
			write_register_value(0x6318, payload[4]);  // CIU_CWGsP
			write_register_value(0x6319, payload[5]);  // CIU_ModGsP
			write_register_value(0x6309, payload[6]);  // CIU_Demod (when own RF is On)
			write_register_value(0x6308, payload[7]);  // CIU_RxThreshold
			write_register_value(0x6313, payload[9]);  // CIU_GsNOff
			write_register_value(0x6314, payload[10]); // CIU_ModWidth
			write_register_value(0x630C, payload[11]); // CIU_MifNFC
			write_register_value(0x6315, payload[12]); // CIU_TxBitPhase

			// Also synchronize to XRAM 106 kbps analog configuration table (0xA010..0xA01A)
			// Note: payload[8] (Table 19 Byte 7, "CIU_Demod when own RF is Off") is NOT written
			// to CIU register 0x6309 here — the physical register holds the RF-On value from
			// payload[6]. The RF-Off value is only cached in XRAM (0xA016) via this loop and
			// applied at runtime by PN532 firmware when the RF field is switched off.
			for (usz i = 0; i < 11; ++i)
			{
				write_register_value(::narrow<u16>(0xA010 + i), payload[2 + i]);
			}

			build_response({res});
			break;
		}
		case 0x0B: // Analog 212/424 kbps (8 bytes)
		{
			if (payload.size() != 10)
			{
				build_response();
				break;
			}

			// Table 20: 8 bytes of analog settings for 212/424 kbps
			write_register_value(0x6316, payload[2]);  // CIU_RFCfg
			write_register_value(0x6317, payload[3]);  // CIU_GsNOn
			write_register_value(0x6318, payload[4]);  // CIU_CWGsP
			write_register_value(0x6319, payload[5]);  // CIU_ModGsP
			write_register_value(0x6309, payload[6]);  // CIU_Demod (when own RF is On)
			write_register_value(0x6308, payload[7]);  // CIU_RxThreshold
			write_register_value(0x6313, payload[9]);  // CIU_GsNOff

			// Synchronize to XRAM 212/424 kbps analog configuration table (0xA01B..0xA022)
			// Note: payload[8] (Table 20 Byte 7, "CIU_Demod when own RF is Off") is NOT written
			// to CIU register 0x6309 here — the physical register holds the RF-On value from
			// payload[6]. The RF-Off value is only cached in XRAM (0xA022) via this loop and
			// applied at runtime by PN532 firmware when the RF field is switched off.
			for (usz i = 0; i < 8; ++i)
			{
				write_register_value(::narrow<u16>(0xA01B + i), payload[2 + i]);
			}

			// Synchronize shared 424 kbps driver conductance cache (0xA0CB..0xA0CE)
			write_register_value(0xA0CB, payload[3]); // CIU_GsNOn
			write_register_value(0xA0CC, payload[4]); // CIU_CWGsP
			write_register_value(0xA0CD, payload[5]); // CIU_ModGsP
			write_register_value(0xA0CE, payload[9]); // CIU_GsNOff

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
		case 0x81: // Additional wait time for Target ID acquisition (Sony RC-S620/S extension, 1 byte)
		{
			if (payload.size() != 3)
			{
				build_response();
				break;
			}

			// Extra wait time after RF On before sending Target ID acquisition command (e.g. Polling)
			// Wait time = 0.1 * ConfigurationData + 5.7 ms
			m_rf_on_wait_time = payload[2];
			build_response({res});
			break;
		}
		case 0x82: // DEP timeout parameters (Sony RC-S620/S extension, 3 bytes)
		{
			if (payload.size() != 5)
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

			m_dep_atr_res_to = payload[2];
			m_dep_rtox = payload[3];
			m_dep_target_sto_to = payload[4];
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
		// -------------------------------------------------------------------------
		// 7.3.8 InDataExchange (0x40)
		// Supports high-level protocol data exchanges with activated targets.
		// Handles Mifare Classic 1K / 4K authentication (Key A / Key B), Access Condition checking,
		// and read/write operations with asymmetric sector support (4-block / 16-block sectors).
		//
		// Expected Request Frame Parameters:
		//   Length: 2 to 264 bytes
		//   Data:   [0] 0x40 (Command Code)
		//           [1] Tg: Target logical number (Bit 6 is MI = More Information for chaining)
		//           [2..n] DataOut: Command payload formatted by card type:
		//                   - MIFARE: [Cmd] [Addr] [Data0..15]
		//                       0x60/0x61: Authenticate with Key A/B (6B Key + 4B UID)
		//                       0x30: Read 16 bytes
		//                       0xA0: Write 16 bytes
		//                       0xA2: Write 4 bytes
		//                       0xC1: Incrementation
		//                       0xC0: Decrementation
		//                       0xB0: Transfer
		//                       0xC2: Restore
		//                   - ISO/IEC 14443-4: C-APDU (up to 261 bytes)
		//                   - FeliCa: [Len] [Cmd] [Data...]
		//                   - Jewel: [Cmd] [Addr] [Data1..8]
		//
		// Expected Response Frame Parameters:
		//   Length: 2 to 264 bytes
		//   Data:   [0] 0x41 (Response Code)
		//           [1] Status: Bit 7=NAD present, Bit 6=MI (chaining), Bits 0..5=Error code:
		//                 0x00: Success
		//                 0x01: Timeout
		//                 0x14: Mifare authentication error
		//                 0x27: Target not active / invalid context
		//           [2..m] DataIn: Received response payload (e.g. 16B Mifare block, R-APDU)
		// -------------------------------------------------------------------------
		if (payload.size() < 2 || payload.size() > 264)
		{
			build_response();
			break;
		}

		// Validate Tg (bits 0..5): PN532 only holds target 1 in this emulation session.
		// If target is invalid / not active, return Context Error (0x27)
		if ((payload[1] & 0x3F) != 0x01)
		{
			build_response({res, static_cast<u8>(status::context_error)});
			break;
		}

		if (is_pcsc)
		{
			const auto card_info = pcsc->get_card_status(false);
			if (!card_info.present || m_initiator_state == initiator_target_state::released)
			{
				reset_target_state();
				m_last_error = static_cast<u8>(status::context_error);
				build_response({res, static_cast<u8>(status::context_error)});
				break;
			}

			if (m_initiator_state == initiator_target_state::deselected)
			{
				pcsc->connect_card();
				m_initiator_state = initiator_target_state::selected;
			}

			const std::span<const u8> data_out = payload.subspan(2);
			if (data_out.empty())
			{
				build_response({res, static_cast<u8>(status::success)});
				break;
			}

			const u8 cmd = data_out[0];
			const bool is_auth_cmd = (cmd == static_cast<u8>(mifare_cmd::auth_key_a) || cmd == static_cast<u8>(mifare_cmd::auth_key_b)) &&
				!(cmd == 0x60 && data_out.size() == 1);
			const bool is_read_cmd = (cmd == static_cast<u8>(mifare_cmd::read_16_bytes) && data_out.size() == 2);
			const bool is_write_cmd = (cmd == static_cast<u8>(mifare_cmd::write_16_bytes) || cmd == static_cast<u8>(mifare_cmd::write_4_bytes));
			const bool is_valid_write_len = (cmd == static_cast<u8>(mifare_cmd::write_16_bytes) && data_out.size() == 18) ||
				(cmd == static_cast<u8>(mifare_cmd::write_4_bytes) && data_out.size() == 6);

			if (card_info.is_felica && !(is_auth_cmd && data_out[0] != data_out.size()))
			{
				send_passthru_response(pcsc->felica_pass_thru(data_out, m_exec_response));
				break;
			}
			else if (is_auth_cmd)
			{
				if (data_out.size() < 8)
				{
					build_response();
					break;
				}

				// Non-MIFARE cards (e.g. EMV credit cards, Type B, DESFire) and MIFARE Ultralight/NTAG (SAK=0x00)
				// do not support Crypto1 auth. Reject immediately instead of leaking into T=CL or stalling on RF.
				if (!card_info.is_mifare || (card_info.sak_valid && card_info.sak == 0x00))
				{
					reset_card_session();
					build_response({res, static_cast<u8>(status::mifare_auth_error)});
					break;
				}

				const u8 block = data_out[1];
				const bool is_key_a = (cmd == static_cast<u8>(mifare_cmd::auth_key_a));
				std::span<const u8, 6> key(data_out.subspan(2, 6).data(), 6);
				if (pcsc->mifare_authenticate(block, is_key_a, key))
				{
					m_authenticated_sector = get_mifare_block_info(block).sector;
					m_authenticated_key = is_key_a ? auth_key::key_a : auth_key::key_b;
					build_response({res, static_cast<u8>(status::success)});
				}
				else
				{
					reset_card_session();
					build_response({res, static_cast<u8>(status::mifare_auth_error)});
				}
				break;
			}
			else if (is_read_cmd)
			{
				if (!card_info.is_mifare)
				{
					// Do not send raw 2-byte MIFARE read frames to ISO 14443-4 cards (e.g. credit cards)
					build_response({res, static_cast<u8>(status::timeout)});
					break;
				}

				const u8 block = data_out[1];
				const bool ok = pcsc->mifare_read(block, m_exec_response) ||
					(card_info.sak_valid && card_info.sak == 0x00 && pcsc->part3_pass_thru(data_out, m_exec_response));
				send_passthru_response(ok);
				break;
			}
			else if (card_info.is_iso14443_4 && !(card_info.is_mifare && is_valid_write_len))
			{
				send_passthru_response(pcsc->tcl_pass_thru(data_out, m_exec_response));
				break;
			}
			else if (card_info.is_mifare && is_valid_write_len)
			{
				const u8 block = data_out[1];
				const std::span<const u8> write_bytes = data_out.subspan(2);
				if (pcsc->mifare_write(block, write_bytes) ||
					(card_info.sak_valid && card_info.sak == 0x00 && pcsc->part3_pass_thru(data_out, m_exec_response)))
				{
					build_response({res, static_cast<u8>(status::success)});
				}
				else
				{
					build_response({res, static_cast<u8>(status::timeout)});
				}
				break;
			}
			else if (card_info.is_mifare && is_write_cmd)
			{
				build_response(); // UM0701-02 §7.3.8: Syntax error on malformed MIFARE write length
				break;
			}
			else
			{
				const bool use_felica = !card_info.is_mifare && data_out.size() >= 2 && data_out[0] == data_out.size();
				const bool ok = use_felica
					? pcsc->felica_pass_thru(data_out, m_exec_response)
					: pcsc->part3_pass_thru(data_out, m_exec_response);
				send_passthru_response(ok);
				break;
			}
		}

		if (!card_tapped || m_initiator_state == initiator_target_state::released)
		{
			reset_target_state();
			m_last_error = static_cast<u8>(status::context_error);
			build_response({res, static_cast<u8>(status::context_error)});
			break;
		}

		if (m_initiator_state == initiator_target_state::deselected)
		{
			// UM0701-02 §7.3.8: Automatically re-select deselected target before data exchange
			m_initiator_state = initiator_target_state::selected;
		}

		const auto card_t = get_card_type(card);

		if (card_t == card_type::iso14443_4 || card_t == card_type::iso14443_3b)
		{
			const std::span<const u8> data_out = (payload.size() > 2) ? payload.subspan(2) : std::span<const u8>{};
			if (!data_out.empty() && (data_out[0] == static_cast<u8>(mifare_cmd::auth_key_a) || data_out[0] == static_cast<u8>(mifare_cmd::auth_key_b)) &&
				!(data_out[0] == 0x60 && data_out.size() == 1))
			{
				reset_card_session();
				build_response({res, static_cast<u8>(status::mifare_auth_error)});
				break;
			}
			// UM0701-02 §7.3.8: ISO/IEC 14443-4 / ISO/IEC 14443-3B C-APDU exchange -> R-APDU response
			build_response({res, static_cast<u8>(status::success), 0x90, 0x00});
			break;
		}

		if (card_t == card_type::felica)
		{
			// UM0701-02 §7.3.8: FeliCa data exchange
			build_response({res, static_cast<u8>(status::success)});
			break;
		}

		if (card_t == card_type::nfcip_dep)
		{
			// UM0701-02 §7.3.8: DEP data exchange
			build_response({res, static_cast<u8>(status::success)});
			break;
		}

		if (card_t == card_type::jewel)
		{
			// UM0701-02 §7.3.8: Jewel tag data exchange
			build_response({res, static_cast<u8>(status::success)});
			break;
		}

		if (card_t == card_type::mifare_ultralight)
		{
			if (payload.size() < 3)
			{
				build_response();
				break;
			}
			handle_ultralight_exchange(res, payload.subspan(2), card);
			break;
		}

		if (payload.size() < sizeof(in_data_exchange_request))
		{
			build_response(); // Syntax error: frame too short for Mifare command and block (UM0701-02 §7.3.8)
			break;
		}

		const auto req = read_from_ptr<in_data_exchange_request>(payload);
		const usz total_blocks = is_4k_card(card) ? mifare_4k_blocks : mifare_1k_blocks;

		switch (static_cast<u8>(req.mifare))
		{
		case static_cast<u8>(mifare_cmd::auth_key_a):
		case static_cast<u8>(mifare_cmd::auth_key_b):
		{
			if (payload.size() != sizeof(mifare_auth_request))
			{
				build_response(); // Syntax error: invalid auth request frame size
				break;
			}

			const auto auth_req = read_from_ptr<mifare_auth_request>(payload);
			const u8 block = auth_req.block;

			// Verify block boundary for 1K (64 blocks) or 4K (256 blocks)
			if (block >= total_blocks)
			{
				reset_card_session();
				build_response({res, static_cast<u8>(status::mifare_auth_error)});
				break;
			}

			const auto info = get_mifare_block_info(block);
			const auto trailer = get_block_span(card, info.trailer_block);

			// MF1S503x Section 8.6.2: Corrupt access bits lock the entire sector
			if (!are_sector_access_bits_valid(trailer))
			{
				reset_card_session();
				build_response({res, static_cast<u8>(status::mifare_auth_error)});
				break;
			}

			const auto trailer_bits = get_access_bits(trailer, 3);

			const auto card_uid = get_card_uid(card);
			if (!card_uid || auth_req.uid != *card_uid)
			{
				reset_card_session();
				build_response({res, static_cast<u8>(status::mifare_auth_error)});
				break;
			}

			const bool is_key_a = (auth_req.mifare == mifare_cmd::auth_key_a);
			const u8 c_trailer = (trailer_bits.c1 << 2) | (trailer_bits.c2 << 1) | trailer_bits.c3;
			// Table 6: In configurations 000, 001, 010, Key B is readable as data and cannot authenticate
			const bool key_can_auth = is_key_a || (c_trailer != 0 && c_trailer != 1 && c_trailer != 2);

			bool auth_success = false;
			if (key_can_auth)
			{
				const usz key_off = is_key_a ? 0 : 10;
				if (std::memcmp(auth_req.key.data(), trailer.data() + key_off, 6) == 0)
				{
					auth_success = true;
					m_authenticated_sector = info.sector;
					m_authenticated_key = is_key_a ? auth_key::key_a : auth_key::key_b;
				}
			}

			if (auth_success)
			{
				build_response({res, static_cast<u8>(status::success)});
			}
			else
			{
				reset_card_session();
				build_response({res, static_cast<u8>(status::mifare_auth_error)});
			}
			break;
		}
		case static_cast<u8>(mifare_cmd::read_16_bytes):
		{
			if (payload.size() != sizeof(in_data_exchange_request))
			{
				build_response(); // Syntax error: invalid read request frame size
				break;
			}

			const auto check = check_mifare_block_access(card, req.block, true, true);
			if (!check.ok())
			{
				build_response({res, static_cast<u8>(check.error)});
				break;
			}

			if (!check.info.is_trailer)
			{
				// Data Block: Table 7 access conditions
				// Key A: can read if C in {0, 1, 2, 4, 6}
				// Key B: can read if C in {0, 1, 2, 3, 4, 5, 6} (Never if C == 7)
				bool can_read = false;
				if (m_authenticated_key == auth_key::key_a)
				{
					can_read = (check.c == 0 || check.c == 1 || check.c == 2 || check.c == 4 || check.c == 6);
				}
				else if (m_authenticated_key == auth_key::key_b)
				{
					can_read = (check.c != 7);
				}

				if (!can_read)
				{
					build_response({res, static_cast<u8>(status::mifare_auth_error)});
					break;
				}

				in_data_exchange_response resp{};
				resp.status = static_cast<u8>(status::success);
				std::memcpy(resp.block.data(), card.data() + check.offset, mifare_block_size);
				build_response(to_bytes(resp));
			}
			else
			{
				// Sector Trailer: Table 6 access conditions
				// Key A: NEVER readable
				// Access Bits: readable by Key A or Key B in all valid states
				// Key B: readable by Key A or Key B only if C in {0, 1, 2}
				const auto trailer = get_block_span(card, check.info.trailer_block);
				in_data_exchange_response resp{};
				resp.status = static_cast<u8>(status::success);

				// Key A is always blanked out (zeros)
				std::fill_n(resp.block.begin(), 6, 0x00);

				// Access bits (bytes 6..9)
				std::memcpy(resp.block.data() + 6, trailer.data() + 6, 4);

				// Key B (bytes 10..15): readable only if C in {0, 1, 2}
				if (check.c <= 2)
				{
					std::memcpy(resp.block.data() + 10, trailer.data() + 10, 6);
				}
				else
				{
					std::fill_n(resp.block.begin() + 10, 6, 0x00);
				}

				build_response(to_bytes(resp));
			}
			break;
		}
		case static_cast<u8>(mifare_cmd::write_16_bytes):
		{
			if (payload.size() != 4 + mifare_block_size)
			{
				build_response(); // Syntax error: invalid write 16 bytes frame size
				break;
			}

			const auto check = check_mifare_block_access(card, req.block, true, false);
			if (!check.ok())
			{
				build_response({res, static_cast<u8>(check.error)});
				break;
			}

			if (!check.info.is_trailer)
			{
				// Table 7 Data block write:
				// C=0 (000): Key A | B
				// C=3 (011): Key B
				// C=4 (100): Key B
				// C=6 (110): Key B
				// C=1, 2, 5, 7: Never
				bool can_write = false;
				if (m_authenticated_key == auth_key::key_a)
				{
					can_write = (check.c == 0);
				}
				else if (m_authenticated_key == auth_key::key_b)
				{
					can_write = (check.c == 0 || check.c == 3 || check.c == 4 || check.c == 6);
				}

				if (!can_write)
				{
					build_response({res, static_cast<u8>(status::mifare_auth_error)});
					break;
				}

				std::memcpy(card.data() + check.offset, payload.data() + 4, mifare_block_size);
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
					build_response({res, static_cast<u8>(status::mifare_auth_error)});
					break;
				}

				if (can_write_key_a)
				{
					std::memcpy(card.data() + check.offset, payload.data() + 4, 6);
				}
				if (can_write_access)
				{
					std::memcpy(card.data() + check.offset + 6, payload.data() + 10, 4);

					// Sector corruption simulation: MIFARE Classic writes invalid access bits into EEPROM (write succeeds),
					// but all blocks become permanently inaccessible and the active auth session is immediately lost.
					if (!are_sector_access_bits_valid(get_block_span(card, check.info.trailer_block)))
					{
						reset_card_session();
					}
				}
				if (can_write_key_b)
				{
					std::memcpy(card.data() + check.offset + 10, payload.data() + 14, 6);
				}

				build_response({res, static_cast<u8>(status::success)});
			}
			break;
		}
		case static_cast<u8>(mifare_cmd::write_4_bytes):
		{
			// MIFARE Classic does not support 4-byte WRITE (0xA2)
			if (payload.size() != 8)
			{
				build_response();
				break;
			}
			build_response({res, static_cast<u8>(status::timeout)});
			break;
		}
		case static_cast<u8>(mifare_cmd::increment):
		case static_cast<u8>(mifare_cmd::decrement):
		{
			if (payload.size() != 8)
			{
				build_response();
				break;
			}

			const auto check = check_mifare_block_access(card, req.block, false, false);
			if (!check.ok())
			{
				build_response({res, static_cast<u8>(check.error)});
				break;
			}

			const bool is_inc = (payload[2] == 0xC1);
			const bool can_do = is_inc
				? ((m_authenticated_key == auth_key::key_a && check.c == 0) ||
				   (m_authenticated_key == auth_key::key_b && (check.c == 0 || check.c == 6)))
				: (check.c == 0 || check.c == 1 || check.c == 6);

			if (!can_do)
			{
				build_response({res, static_cast<u8>(status::mifare_auth_error)});
				break;
			}

			s32 current_val = 0;
			u8 current_addr = 0;
			if (!get_value_from_block(std::span<const u8>(card.data() + check.offset, mifare_block_size), current_val, current_addr))
			{
				build_response({res, static_cast<u8>(status::mifare_auth_error)});
				break;
			}

			const s32 operand = read_from_ptr<le_t<s32>>(payload, 4);
			const s32 new_val = static_cast<s32>(is_inc
				? (static_cast<u32>(current_val) + static_cast<u32>(operand))
				: (static_cast<u32>(current_val) - static_cast<u32>(operand)));

			m_transfer_buffer = format_value_block(new_val, current_addr);
			m_transfer_buffer_valid = true;

			build_response({res, static_cast<u8>(status::success)});
			break;
		}
		case static_cast<u8>(mifare_cmd::restore):
		{
			// Accepts 4 bytes (no operand) or 8 bytes (with 4 zero operand bytes, libnfc compatibility)
			if (payload.size() != 4 && payload.size() != 8)
			{
				build_response();
				break;
			}

			const auto check = check_mifare_block_access(card, req.block, false, false);
			if (!check.ok())
			{
				build_response({res, static_cast<u8>(check.error)});
				break;
			}

			// Table 7: Restore allowed by Key A or Key B when C in {0, 1, 6}
			if (check.c != 0 && check.c != 1 && check.c != 6)
			{
				build_response({res, static_cast<u8>(status::mifare_auth_error)});
				break;
			}

			s32 current_val = 0;
			u8 current_addr = 0;
			if (!get_value_from_block(std::span<const u8>(card.data() + check.offset, mifare_block_size), current_val, current_addr))
			{
				build_response({res, static_cast<u8>(status::mifare_auth_error)});
				break;
			}

			std::memcpy(m_transfer_buffer.data(), card.data() + check.offset, mifare_block_size);
			m_transfer_buffer_valid = true;

			build_response({res, static_cast<u8>(status::success)});
			break;
		}
		case static_cast<u8>(mifare_cmd::transfer):
		{
			if (payload.size() != 4)
			{
				build_response();
				break;
			}

			if (!m_transfer_buffer_valid)
			{
				build_response({res, static_cast<u8>(status::mifare_auth_error)});
				break;
			}

			const auto check = check_mifare_block_access(card, req.block, false, false);
			if (!check.ok())
			{
				build_response({res, static_cast<u8>(check.error)});
				break;
			}

			// Table 7: Transfer allowed by Key A or Key B when C in {0, 1, 6}
			if (check.c != 0 && check.c != 1 && check.c != 6)
			{
				build_response({res, static_cast<u8>(status::mifare_auth_error)});
				break;
			}

			std::memcpy(card.data() + check.offset, m_transfer_buffer.data(), mifare_block_size);

			// In MIFARE Classic hardware (MF1S503x §8.6.2.1), the transfer buffer retains its content
			// until overwritten by another Increment, Decrement or Restore command.
			build_response({res, static_cast<u8>(status::success)});
			break;
		}
		default:
		{
			// UM0701-02 §7.3.8: If Cmd value is incorrect, the PN532 returns a Syntax Error.
			build_response();
			break;
		}
		}
		break;
	}
	case command_code::in_communicate_thru:
	{
		// -------------------------------------------------------------------------
		// 7.3.9 InCommunicateThru (0x42)
		// Direct RF raw transceiver data exchange without high-level protocol handling.
		// PN532 automatically calculates CRC for transmission and validates CRC on reception.
		//
		// Requires further hardware implementation (Raw RF contactless data transmit/receive)
		//
		// Expected Request Frame Parameters:
		//   Length: 1 to 265 bytes
		//   Data:   [0] 0x42 (Command Code)
		//           [1..n] DataOut: Raw RF payload (max 264 bytes)
		//
		// Expected Response Frame Parameters:
		//   Length: 2 to 265 bytes
		//   Data:   [0] 0x43 (Response Code)
		//           [1] Status: RF transaction status (0x00 = Success, 0x01 = Timeout)
		//           [2..m] DataIn: Raw data received from target (CRC stripped)
		// -------------------------------------------------------------------------
		if (payload.size() < 1 || payload.size() > 265)
		{
			build_response();
			break;
		}

		if (is_pcsc)
		{
			const auto card_info = pcsc->get_card_status(false);
			if (!card_info.present)
			{
				build_response({res, static_cast<u8>(status::timeout)});
				break;
			}

			const std::span<const u8> data_out = payload.subspan(1);
			const bool ok = card_info.is_felica
				? pcsc->felica_pass_thru(data_out, m_exec_response)
				: pcsc->part3_pass_thru(data_out, m_exec_response);
			send_passthru_response(ok);
			break;
		}

		if (!card_tapped)
		{
			build_response({res, static_cast<u8>(status::timeout)});
		}
		else if (get_card_type(card) == card_type::mifare_ultralight && payload.size() > 1)
		{
			handle_ultralight_exchange(res, payload.subspan(1), card);
		}
		else
		{
			build_response({res, static_cast<u8>(status::success)});
		}
		break;
	}
	case command_code::in_deselect:
	{
		// -------------------------------------------------------------------------
		// 7.3.10 InDeselect (0x44)
		// Deselects target(s) while retaining target context in PN532 internal memory.
		// Sends SLP_REQ / DSL_REQ / S(DESELECT) over the RF field.
		//
		// Expected Request Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x44 (Command Code)
		//           [1] Tg: Target logical number (0x00 = all targets, 0x01..0x02 = specific)
		//
		// Expected Response Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x45 (Response Code)
		//           [1] Status: 0x00 = Success, 0x27 = Unknown target
		// -------------------------------------------------------------------------
		if (payload.size() < 2 || payload.size() > 3 || payload[1] > 0x02)
		{
			build_response();
			break;
		}

		if (is_pcsc)
		{
			if (m_initiator_state == initiator_target_state::released || !pcsc->get_card_status(false).present)
			{
				reset_target_state();
				build_response({res, static_cast<u8>(status::context_error)});
				break;
			}
			// Preserve PC/SC card handle and cached card info (UM0701-02 §7.3.10 keeps target context for InSelect)
			reset_card_session();
			m_initiator_state = initiator_target_state::deselected;
			build_response({res, static_cast<u8>(status::success)});
			break;
		}

		if (!card_tapped || m_initiator_state == initiator_target_state::released)
		{
			build_response({res, static_cast<u8>(status::context_error)});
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
		// -------------------------------------------------------------------------
		// 7.3.4 InJumpForPSL (0x46)
		// Activates a target in active or passive mode for subsequent PSL parameter negotiation.
		//
		// Requires further hardware implementation (RF P2P PSL Initiator activation)
		//
		// Expected Request Frame Parameters:
		//   Length: 4 to 67 bytes
		//   Data:   [0] 0x46 (Command Code)
		//           [1] ActPass: 0x00=Passive mode, 0x01=Active mode
		//           [2] BR: Baud Rate (0x00=106k, 0x01=212k, 0x02=424k)
		//           [3] Next: Bitmask (Bit 0: PassiveInitiatorData, Bit 1: NFCID3i, Bit 2: Gi)
		//           [4..n] Optional parameters:
		//                    PassiveInitiatorData (4B ID or 5B Polling request payload)
		//                    NFCID3i (10B initiator identifier)
		//                    Gi (0..48B general bytes)
		//
		// Expected Response Frame Parameters:
		//   Length: 18 to 65 bytes (success) or 2 bytes (failure)
		//   Data:   [0] 0x47 (Response Code)
		//           [1] Status: 0x00 = Success, 0x01 = Timeout
		//           [2] Tg: Logical target number (0x01)
		//           [3..12] NFCID3t: 10 bytes target NFCID3
		//           [13] DIDt, [14] BSt, [15] BRt, [16] TO, [17] PPt, [18..m] Gt
		// -------------------------------------------------------------------------
		// 7.3.3 InJumpForDEP (0x56)
		// Activates a target in active or passive mode directly for DEP exchanges.
		// Handles RF collision resolution and ATR_REQ/ATR_RES internally.
		//
		// Requires further hardware implementation (RF P2P DEP Initiator activation)
		//
		// Expected Request Frame Parameters:
		//   Length: 4 to 67 bytes
		//   Data:   [0] 0x56 (Command Code)
		//           [1] ActPass: 0x00=Passive mode, 0x01=Active mode
		//           [2] BR: Baud Rate (0x00=106k, 0x01=212k, 0x02=424k)
		//           [3] Next: Bitmask (Bit 0: PassiveInitiatorData, Bit 1: NFCID3i, Bit 2: Gi)
		//           [4..n] Optional parameters:
		//                    PassiveInitiatorData (4B ID or 5B Polling request payload)
		//                    NFCID3i (10B initiator identifier)
		//                    Gi (0..48B general bytes)
		//
		// Expected Response Frame Parameters:
		//   Length: 18 to 65 bytes (success) or 2 bytes (failure)
		//   Data:   [0] 0x57 (Response Code)
		//           [1] Status: 0x00 = Success, 0x01 = Timeout
		//           [2] Tg: Logical target number (0x01)
		//           [3..12] NFCID3t: 10 bytes target NFCID3
		//           [13] DIDt, [14] BSt, [15] BRt, [16] TO, [17] PPt, [18..m] Gt
		// -------------------------------------------------------------------------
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
				const u8 tsn = payload[8]; // payload[4..8] is PassiveInitiatorData
				if (tsn != 0x00 && tsn != 0x01 && tsn != 0x03 && tsn != 0x07 && tsn != 0x0F)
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

		if (payload.size() < expected_len || payload.size() > expected_len + 48)
		{
			build_response();
			break;
		}

		build_dep_activation_response(res, true, is_pcsc, card);
		break;
	}
	case command_code::in_list_passive_target:
	{
		// -------------------------------------------------------------------------
		// 7.3.5 InListPassiveTarget (0x4A)
		// Detects and activates up to MaxTg passive targets (ISO14443A/B, FeliCa, Jewel).
		// Emulates Mifare Classic 1K (SAK=0x08, ATQA=0x0004) or 4K (SAK=0x18, ATQA=0x0002).
		//
		// Expected Request Frame Parameters:
		//   Length: 3 to 14 bytes
		//   Data:   [0] 0x4A (Command Code)
		//           [1] MaxTg: Maximum number of targets to initialize (1 or 2; Jewel=1)
		//           [2] BrTy: Baud rate and modulation type (0x00 = 106 kbps Type A)
		//           [3..n] InitiatorData (optional)
		//
		// Expected Response Frame Parameters:
		//   Length: Variable (2 bytes when NbTg=0, 12 bytes for 1 Type A target)
		//   Data:   [0] 0x4B (Response Code)
		//           [1] NbTg: Number of initialized targets (0..2)
		//           TargetData: Tg(1B) SENS_RES(2B) SEL_RES(1B) NFCIDLen(1B) NFCID1(NFCIDLen)
		// -------------------------------------------------------------------------
		if (payload.size() < 3 || payload[1] == 0 || payload[1] > 2 || payload[2] > 4 || (payload[2] == 4 && payload[1] > 1))
		{
			build_response();
			break;
		}

		const u8 in_list_br_ty = payload[2];
		if (in_list_br_ty == 0x01 || in_list_br_ty == 0x02) // FeliCa 212/424 kbps: mandatory 5 bytes InitiatorData
		{
			if (payload.size() != 8)
			{
				build_response(); // Syntax error: missing or invalid InitiatorData
				break;
			}
			const u8 tsn = payload[7]; // payload[3..7] is InitiatorData
			if (tsn != 0x00 && tsn != 0x01 && tsn != 0x03 && tsn != 0x07 && tsn != 0x0F)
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

		if (is_pcsc)
		{
			const auto card_info = pcsc->get_card_info();
			if (!card_info.present)
			{
				reset_target_state();
				build_response({res, 0x00});
				break;
			}

			if (in_list_br_ty == 0x00) // 106 kbps Type A
			{
				if (card_info.is_felica || card_info.is_type_b)
				{
					build_response({res, 0x00});
					break;
				}

				if (card_info.uid.size() < mifare_uid_size)
				{
					reset_target_state();
					build_response({res, 0x00});
					break;
				}

				const std::span<const u8> target_uid{card_info.uid};

				if (payload.size() > 3 && !matches_type_a_uid_filter(payload.subspan(3), target_uid))
				{
					build_response({res, 0x00});
					break;
				}

				reset_card_session();
				m_initiator_state = initiator_target_state::selected;

				m_exec_response.assign({res, 0x01});
				const u16 atqa_wire = static_cast<u16>(((card_info.atqa & 0xFF) << 8) | (card_info.atqa >> 8));
				append_type_a_target_data(0x01, atqa_wire, card_info.sak, target_uid);

				if ((m_parameters_flags.load(std::memory_order_relaxed) & (1 << 4)) && card_info.is_iso14443_4)
				{
					append_iso14443_4_ats(m_exec_response, card_info);
				}

				build_response(m_exec_response);
			}
			else if (in_list_br_ty == 0x01 || in_list_br_ty == 0x02) // FeliCa 212 / 424 kbps
			{
				if (!card_info.is_felica)
				{
					build_response({res, 0x00});
					break;
				}

				const u8 sys_msb = payload[4];
				const u8 sys_lsb = payload[5];
				const u8 req_code = payload[6];
				const u8 tsn = payload[7];

				const std::array<u8, 6> poll_cmd = {0x06, payload[3], sys_msb, sys_lsb, req_code, tsn};
				if (pcsc->felica_pass_thru(poll_cmd, m_exec_response) && (m_exec_response.size() == 18 || m_exec_response.size() == 20) && m_exec_response[1] == 0x01)
				{
					reset_card_session();
					m_initiator_state = initiator_target_state::selected;
					m_exec_response.insert(m_exec_response.begin(), {res, 0x01, 0x01});
					build_response(m_exec_response);
					break;
				}

				const bool sys_match = (sys_msb == 0xFF && sys_lsb == 0xFF) ||
					(card_info.system_code != 0xFFFF &&
					 (sys_msb == 0xFF || sys_msb == static_cast<u8>(card_info.system_code >> 8)) &&
					 (sys_lsb == 0xFF || sys_lsb == static_cast<u8>(card_info.system_code & 0xFF)));
				if (payload[3] != 0x00 || !sys_match)
				{
					build_response({res, 0x00});
					break;
				}

				if (card_info.uid.size() < 8)
				{
					reset_target_state();
					build_response({res, 0x00});
					break;
				}

				reset_card_session();
				m_initiator_state = initiator_target_state::selected;

				m_exec_response.assign({res, 0x01});
				const std::span<const u8> pmm = (card_info.pmm.size() >= 8)
					? std::span<const u8>(card_info.pmm.data(), 8)
					: std::span<const u8>(default_felica_pmm);
				const std::optional<u16> sys_code = (req_code != 0x00) ? std::optional<u16>(card_info.system_code) : std::nullopt;
				append_felica_pol_res(0x01, std::span<const u8>(card_info.uid.data(), 8), pmm, sys_code);

				build_response(m_exec_response);
			}
			else if (in_list_br_ty == 0x03) // ISO/IEC 14443-3B (106 kbps)
			{
				if (!card_info.is_type_b)
				{
					build_response({res, 0x00});
					break;
				}

				m_exec_response.assign({res, 0x01});
				if (!append_type_b_target(m_exec_response, 0x01, card_info.uid, card_info.historical_bytes))
				{
					reset_target_state();
					build_response({res, 0x00});
					break;
				}

				reset_card_session();
				m_initiator_state = initiator_target_state::selected;
				build_response(m_exec_response);
			}
			else
			{
				build_response({res, 0x00});
			}
			break;
		}

		if (card_tapped)
		{
			const auto card_t = get_card_type(card);

			if (in_list_br_ty == 0x00) // 106 kbps Type A
			{
				if (card_t != card_type::mifare_classic && card_t != card_type::mifare_ultralight && card_t != card_type::iso14443_4)
				{
					// Non-Type A card does not respond to 106 kbps Type A polling
					build_response({res, 0x00});
					break;
				}

				std::array<u8, 7> uid_buf{};
				const auto uid_bytes = get_card_uid_bytes(card, uid_buf);
				if (uid_bytes.empty())
				{
					reset_target_state();
					build_response({res, 0x00});
					break;
				}

				if (payload.size() > 3 && !matches_type_a_uid_filter(payload.subspan(3), uid_bytes))
				{
					// Card UID does not match requested UID: no target detected
					build_response({res, 0x00});
					break;
				}

				reset_card_session(); // Reset Crypto1/auth state for new card activation
				m_initiator_state = initiator_target_state::selected;
				m_exec_response.assign({res, 0x01});
				append_fake_type_a_target(0x01, card_t, card, uid_bytes);
				build_response(m_exec_response);
			}
			else if (in_list_br_ty == 0x01 || in_list_br_ty == 0x02) // FeliCa 212 / 424 kbps
			{
				if (card_t != card_type::felica)
				{
					// Mifare/Type A card cannot respond to FeliCa 212/424 kbps polling
					build_response({res, 0x00});
					break;
				}

				if (card.size() < 8)
				{
					reset_target_state();
					build_response({res, 0x00});
					break;
				}

				reset_card_session();
				m_initiator_state = initiator_target_state::selected;

				m_exec_response.assign({res, 0x01});
				const std::span<const u8> pmm = (card.size() >= 16)
					? std::span<const u8>(card.data() + 8, 8)
					: std::span<const u8>(default_felica_pmm);
				const std::optional<u16> sys_code = (payload[6] != 0x00) ? std::optional<u16>(0xFFFF) : std::nullopt;
				append_felica_pol_res(0x01, std::span<const u8>(card.data(), 8), pmm, sys_code);
				build_response(m_exec_response);
			}
			else if (in_list_br_ty == 0x04) // Innovision Jewel (106 kbps)
			{
				if (card_t != card_type::jewel)
				{
					// Non-Jewel card does not respond to Innovision Jewel polling
					build_response({res, 0x00});
					break;
				}

				const auto uid = get_card_uid(card);
				if (!uid)
				{
					reset_target_state();
					build_response({res, 0x00});
					break;
				}

				reset_card_session();
				m_initiator_state = initiator_target_state::selected;

				// UM0701-02 §7.3.5 Page 117 & 120: Jewel response format
				// TargetData: [Tg(1B)] [SENS_RES(2B)] [JEWELID(4B)]
				m_exec_response.assign({
					res,
					0x01,       // NbTg: 1 target
					0x01,       // Tg: Target 1
					0x04, 0x00  // SENS_RES (ATQA) for Jewel/Topaz per UM0701-02 §7.3.5 Page 121 Example 4
				});
				m_exec_response.insert(m_exec_response.end(), uid->begin(), uid->end());
				build_response(m_exec_response);
			}
			else if (in_list_br_ty == 0x03) // ISO/IEC 14443-3B (106 kbps)
			{
				if (card_t != card_type::iso14443_3b)
				{
					// Non-Type B card does not respond to ISO/IEC 14443-3B polling
					build_response({res, 0x00});
					break;
				}

				const auto uid = get_card_uid(card);
				if (!uid)
				{
					reset_target_state();
					build_response({res, 0x00});
					break;
				}

				reset_card_session();
				m_initiator_state = initiator_target_state::selected;

				// UM0701-02 §7.3.5 Page 116 & 121: ISO/IEC 14443-3B TargetData format
				m_exec_response.assign({res, 0x01});
				append_type_b_target(m_exec_response, 0x01, *uid);
				build_response(m_exec_response);
			}
			else
			{
				// Unsupported BrTy
				build_response({res, 0x00});
			}
		}
		else
		{
			build_response({res, 0x00}); // No targets found
		}
		break;
	}
	case command_code::in_psl:
	{
		// -------------------------------------------------------------------------
		// 7.3.7 InPSL (0x4E)
		// Changes bit rates with an activated TPE target (PSL_REQ) or ISO14443-4 target (PPS).
		//
		// Requires further hardware implementation (RF parameter selection PSL/PPS)
		//
		// Expected Request Frame Parameters:
		//   Length: 4 bytes
		//   Data:   [0] 0x4E (Command Code)
		//           [1] Tg: Logical target number (1 or 2)
		//           [2] BRit: Baud rate Initiator -> Target (0x00=106k, 0x01=212k, 0x02=424k)
		//           [3] BRti: Baud rate Target -> Initiator (0x00=106k, 0x01=212k, 0x02=424k)
		//
		// Expected Response Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x4F (Response Code)
		//           [1] Status: 0x00 = Success, 0x26 = Not allowed, 0x27 = Context error
		// -------------------------------------------------------------------------
		if (payload.size() != 4 || payload[1] < 0x01 || payload[1] > 0x02 || payload[2] > 0x02 || payload[3] > 0x02)
		{
			build_response();
			break;
		}

		if (m_initiator_state == initiator_target_state::released || payload[1] != 0x01)
		{
			build_response({res, static_cast<u8>(status::context_error)});
			break;
		}

		if (is_pcsc)
		{
			const auto st = pcsc->get_card_status(false);
			if (!st.present || st.is_type_b)
			{
				build_response({res, static_cast<u8>(status::context_error)});
			}
			else if (!st.is_iso14443_4 || st.is_felica)
			{
				build_response({res, static_cast<u8>(status::not_allowed)});
			}
			else
			{
				build_response({res, static_cast<u8>(status::success)});
			}
		}
		else if (card_tapped)
		{
			build_response({res, static_cast<u8>(status::success)});
		}
		else
		{
			build_response({res, static_cast<u8>(status::context_error)});
		}
		break;
	}
	case command_code::in_atr:
	{
		// -------------------------------------------------------------------------
		// 7.3.6 InATR (0x50)
		// Activates a target previously found by InListPassiveTarget in passive mode using ATR_REQ.
		//
		// Requires further hardware implementation (RF P2P DEP ATR activation)
		//
		// Expected Request Frame Parameters:
		//   Length: 3 to 61 bytes
		//   Data:   [0] 0x50 (Command Code)
		//           [1] Tg: Target logical number
		//           [2] Next: Bitmask (Bit 0: NFCID3i, Bit 1: Gi)
		//           [3..n] NFCID3i (10B, optional), Gi (0..48B, optional)
		//
		// Expected Response Frame Parameters:
		//   Length: 17 to 64 bytes (success) or 2 bytes (failure)
		//   Data:   [0] 0x51 (Response Code)
		//           [1] Status: 0x00 = Success, 0x01 = Timeout, 0x27 = Unknown target
		//           [2..11] NFCID3t: 10 bytes target NFCID3
		//           [12] DIDt, [13] BSt, [14] BRt, [15] TO, [16] PPt, [17..m] Gt
		// -------------------------------------------------------------------------
		if (payload.size() < 3 || payload[1] < 0x01 || payload[1] > 0x02 || (payload[2] & 0xFC) != 0)
		{
			build_response();
			break;
		}

		const u8 atr_next = payload[2];
		const usz atr_min_len = 3 + ((atr_next & 0x01) ? 10 : 0);
		if (payload.size() < atr_min_len || payload.size() > atr_min_len + 48)
		{
			build_response();
			break;
		}

		const bool has_valid_target = is_pcsc
			? pcsc->get_card_status().present
			: card_tapped;
		if (!has_valid_target || m_initiator_state == initiator_target_state::released || payload[1] != 0x01)
		{
			build_response({res, static_cast<u8>(status::context_error)});
		}
		else
		{
			build_dep_activation_response(res, false, is_pcsc, card);
		}
		break;
	}
	case command_code::in_release:
	{
		// -------------------------------------------------------------------------
		// 7.3.11 InRelease (0x52)
		// Releases target(s) and erases their context from PN532 internal memory.
		// Sends HLTA / HLTB / DESELECT / RLS_REQ and switches off RF field if no more targets.
		//
		// Expected Request Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x52 (Command Code)
		//           [1] Tg: Target logical number (0x00 = all targets, 0x01..0x02 = specific)
		//
		// Expected Response Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x53 (Response Code)
		//           [1] Status: 0x00 = Success
		// -------------------------------------------------------------------------
		if (payload.size() < 2 || payload.size() > 3 || payload[1] > 0x02)
		{
			build_response();
			break;
		}

		if (is_pcsc)
		{
			pcsc->release_target(m_authenticated_sector >= 0);
		}

		reset_target_state();
		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::in_select:
	{
		// -------------------------------------------------------------------------
		// 7.3.12 InSelect (0x54)
		// Re-selects a previously deselected target.
		// Sends WUPA/SELECT for Type A, WUPB/ATTRIB for Type B, or WUP_REQ for DEP.
		//
		// Expected Request Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x54 (Command Code)
		//           [1] Tg: Target logical number (1 or 2)
		//
		// Expected Response Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x55 (Response Code)
		//           [1] Status: 0x00 = Success, 0x27 = Context error / unknown target
		// -------------------------------------------------------------------------
		if (payload.size() != 2 || payload[1] < 0x01 || payload[1] > 0x02)
		{
			build_response();
			break;
		}

		if (is_pcsc)
		{
			if (m_initiator_state != initiator_target_state::released && payload[1] == 0x01 && pcsc->get_card_status().present)
			{
				m_initiator_state = initiator_target_state::selected;
				build_response({res, static_cast<u8>(status::success)});
			}
			else
			{
				reset_target_state();
				build_response({res, static_cast<u8>(status::context_error)});
			}
			break;
		}

		if (card_tapped && m_initiator_state != initiator_target_state::released)
		{
			m_initiator_state = initiator_target_state::selected;
			build_response({res, static_cast<u8>(status::success)});
		}
		else
		{
			build_response({res, static_cast<u8>(status::context_error)});
		}
		break;
	}
	case command_code::rf_regulation_test:
	{
		// -------------------------------------------------------------------------
		// 7.3.2 RFRegulationTest (0x58)
		// Radio regulation continuous transmission test with PRBS15 pseudo-random sequence.
		//
		// Requires further hardware implementation (Continuous RF transmission for radio regulation testing)
		//
		// Expected Request Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x58 (Command Code)
		//           [1] TxMode:
		//                 Bits 2..0: TxFraming (00: Mifare, 10: FeliCa)
		//                 Bits 6..4: TxSpeed (000: 106k, 001: 212k, 010: 424k, 011: 848k)
		//
		// Expected Response Frame Parameters:
		//   This command transmits continuously and never terminates on its own; no response frame is sent.
		// -------------------------------------------------------------------------
		// UM0701-02 §7.3.2: TxMode Bits 6..4 TxSpeed <= 3, Bits 1..0 TxFraming (bit 0 == 0), Bits 7, 3, 2 are 0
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
		// -------------------------------------------------------------------------
		// 7.3.13 InAutoPoll (0x60)
		// Automatically polls for targets across specified types and periods.
		// Emulates Mifare Classic 1K (SAK=0x08) or 4K (SAK=0x18) when card_tapped == true.
		//
		// Expected Request Frame Parameters:
		//   Length: 4 to 18 bytes
		//   Data:   [0] 0x60 (Command Code)
		//           [1] PollNr: Number of polling cycles (0x01..0xFE, 0xFF=Endless)
		//           [2] Period: Polling interval in units of 150ms (0x01..0x0F)
		//           [3] Type 1: Mandatory first target type (0x00=Generic 106kA, 0x10=Mifare)
		//           [4..n] Type 2..N: Optional additional target types
		//
		// Expected Response Frame Parameters:
		//   Length: Variable (2 bytes if no targets found, 13 bytes for 1 Mifare target)
		//   Data:   [0] 0x61 (Response Code)
		//           [1] NbTg: Number of targets found (0..2)
		//           TargetData: Type(1B) Ln(1B) Tg(1B) SENS_RES(2B) SEL_RES(1B) NFCIDLen(1B) NFCID1
		// -------------------------------------------------------------------------
		if (payload.size() < 4 || payload.size() > 18 || payload[1] == 0x00 || payload[2] == 0x00 || payload[2] > 0x0F)
		{
			build_response();
			break;
		}

		const auto is_valid_autopoll_type = [](u8 t) {
			switch (t)
			{
			case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: // Generic passive
			case 0x10: case 0x11: case 0x12:                         // Mifare / FeliCa
			case 0x20: case 0x23:                                     // ISO/IEC 14443-4A / 4B
			case 0x40: case 0x41: case 0x42:                         // DEP passive
			case 0x80: case 0x81: case 0x82:                         // DEP active
				return true;
			default:
				return false;
			}
		};

		bool has_invalid_type = false;
		for (usz i = 3; i < payload.size(); ++i)
		{
			if (!is_valid_autopoll_type(payload[i]))
			{
				has_invalid_type = true;
				break;
			}
		}

		if (has_invalid_type)
		{
			build_response(); // Syntax error: invalid Type value
			break;
		}

		const auto card_t = card_tapped ? get_card_type(card) : card_type::unknown;

		const bool polls_mifare = std::any_of(payload.begin() + 3, payload.end(), [](u8 t) {
			return t == 0x00 || t == 0x10;
		});
		const bool polls_tcl_a = std::any_of(payload.begin() + 3, payload.end(), [](u8 t) {
			return t == 0x00 || t == 0x20;
		});
		const bool polls_type_a = polls_mifare || polls_tcl_a;

		auto it_felica = std::find_if(payload.begin() + 3, payload.end(), [](u8 t)
		{
			return t == 0x01 || t == 0x11 || t == 0x02 || t == 0x12;
		});
		const bool polls_felica = (it_felica != payload.end());

		auto it_type_b = std::find_if(payload.begin() + 3, payload.end(), [](u8 t)
		{
			return t == 0x03 || t == 0x23;
		});
		const bool polls_type_b = (it_type_b != payload.end());

		auto it_dep = std::find_if(payload.begin() + 3, payload.end(), [](u8 t)
		{
			return t == 0x00 || t == 0x01 || t == 0x02 ||
				t == 0x40 || t == 0x41 || t == 0x42 ||
				t == 0x80 || t == 0x81 || t == 0x82;
		});
		const bool polls_dep = (it_dep != payload.end());

		if (is_pcsc)
		{
			const auto card_info = pcsc->get_card_info();
			if (!card_info.present)
			{
				reset_target_state();
				build_response({res, 0x00});
				break;
			}

			if (card_info.is_felica && polls_felica)
			{
				if (card_info.uid.size() < 8)
				{
					reset_target_state();
					build_response({res, 0x00});
					break;
				}

				reset_card_session();
				m_initiator_state = initiator_target_state::selected;

				const u8 felica_type = (*it_felica == 0x02 || *it_felica == 0x12 || (*it_felica != 0x11 && card_info.felica_speed == 2)) ? 0x12 : 0x11;
				m_exec_response.assign({res, 0x01, felica_type, 0x13}); // Ln 1: 19 bytes (Tg + 18B POL_RES)
				const std::span<const u8> pmm = (card_info.pmm.size() >= 8)
					? std::span<const u8>(card_info.pmm.data(), 8)
					: std::span<const u8>(default_felica_pmm);
				append_felica_pol_res(0x01, std::span<const u8>(card_info.uid.data(), 8), pmm);

				build_response(m_exec_response);
				break;
			}
			else if (card_info.is_type_b && polls_type_b)
			{
				const u8 type_b_type = (*it_type_b == 0x23 || (*it_type_b == 0x03 && card_info.is_iso14443_4)) ? 0x23 : 0x03;
				m_exec_response.assign({res, 0x01, type_b_type, 0x00});
				const usz payload_start = m_exec_response.size();
				if (!append_type_b_target(m_exec_response, 0x01, card_info.uid, card_info.historical_bytes))
				{
					reset_target_state();
					build_response({res, 0x00});
					break;
				}

				reset_card_session();
				m_initiator_state = initiator_target_state::selected;
				m_exec_response[3] = static_cast<u8>(m_exec_response.size() - payload_start);

				build_response(m_exec_response);
				break;
			}
			else if (!card_info.is_felica && !card_info.is_type_b &&
				((card_info.is_iso14443_4 && polls_tcl_a) || (card_info.is_mifare && polls_mifare) || (!card_info.is_iso14443_4 && !card_info.is_mifare && polls_type_a)))
			{
				if (card_info.uid.size() < mifare_uid_size)
				{
					reset_target_state();
					build_response({res, 0x00});
					break;
				}

				reset_card_session();
				m_initiator_state = initiator_target_state::selected;

				const bool auto_rats = (m_parameters_flags.load(std::memory_order_relaxed) & (1 << 4)) != 0;
				const bool report_iso14443_4 = card_info.is_iso14443_4 && polls_tcl_a &&
					(auto_rats || !card_info.is_mifare || !polls_mifare);

				const u8 target_type = report_iso14443_4 ? 0x20 : 0x10;
				m_exec_response.assign({res, 0x01, target_type, 0x00});
				const u16 atqa_wire = static_cast<u16>(((card_info.atqa & 0xFF) << 8) | (card_info.atqa >> 8));
				append_type_a_target_data(0x01, atqa_wire, card_info.sak, card_info.uid);
				if (report_iso14443_4 && auto_rats)
				{
					append_iso14443_4_ats(m_exec_response, card_info);
				}
				m_exec_response[3] = static_cast<u8>(m_exec_response.size() - 4);
				build_response(m_exec_response);
				break;
			}
			else
			{
				build_response({res, 0x00});
				break;
			}
		}

		if (card_tapped && polls_type_a && (card_t == card_type::mifare_classic || card_t == card_type::mifare_ultralight || card_t == card_type::iso14443_4))
		{
			std::array<u8, 7> uid_buf{};
			const auto uid_bytes = get_card_uid_bytes(card, uid_buf);
			if (uid_bytes.empty())
			{
				reset_target_state();
				build_response({res, 0x00});
				break;
			}

			reset_card_session(); // Reset Crypto1/auth state for new card activation
			m_initiator_state = initiator_target_state::selected;

			const u8 target_type = (card_t == card_type::iso14443_4) ? 0x20 : 0x10;
			m_exec_response.assign({res, 0x01, target_type, 0x00});
			append_fake_type_a_target(0x01, card_t, card, uid_bytes);
			m_exec_response[3] = static_cast<u8>(m_exec_response.size() - 4);
			build_response(m_exec_response);
		}
		else if (card_tapped && polls_felica && card_t == card_type::felica)
		{
			if (card.size() < 8)
			{
				reset_target_state();
				build_response({res, 0x00});
				break;
			}

			reset_card_session();
			m_initiator_state = initiator_target_state::selected;

			const u8 felica_type = (*it_felica == 0x02 || *it_felica == 0x12) ? 0x12 : 0x11;
			m_exec_response.assign({res, 0x01, felica_type, 0x13}); // Ln 1: 19 bytes
			const std::span<const u8> pmm = (card.size() >= 16)
				? std::span<const u8>(card.data() + 8, 8)
				: std::span<const u8>(default_felica_pmm);
			append_felica_pol_res(0x01, std::span<const u8>(card.data(), 8), pmm);
			build_response(m_exec_response);
		}
		else if (card_tapped && polls_type_b && card_t == card_type::iso14443_3b)
		{
			const auto uid = get_card_uid(card);
			if (!uid)
			{
				reset_target_state();
				build_response({res, 0x00});
				break;
			}

			reset_card_session();
			m_initiator_state = initiator_target_state::selected;

			const u8 type_b_type = 0x23; // UM0701-02 §7.3.13 Page 144: Specific type for ISO/IEC 14443-4B
			const u8 ln = 15;            // Tg(1B) + ATQB(12B) + ATTRIB_RES len(1B) + ATTRIB_RES(1B)

			// UM0701-02 §7.3.13 Page 145: Non-DEP AutoPollTargetData is identical to TargetData in §7.3.5
			m_exec_response.assign({res, 0x01, type_b_type, ln});
			append_type_b_target(m_exec_response, 0x01, *uid);
			build_response(m_exec_response);
		}
		else if (card_tapped && polls_dep && card_t == card_type::nfcip_dep)
		{
			const auto uid = get_card_uid(card);
			if (!uid || card.size() < mifare_uid_size + 10)
			{
				reset_target_state();
				build_response({res, 0x00});
				break;
			}

			reset_card_session();
			m_initiator_state = initiator_target_state::selected;

			// UM0701-02 §7.3.13 Page 145: Generic types (0x00, 0x01, 0x02) map to specific DEP types (0x40, 0x41, 0x42)
			u8 dep_type = 0x40;
			if (it_dep != payload.end())
			{
				if (*it_dep == 0x01)
				{
					dep_type = 0x41;
				}
				else if (*it_dep == 0x02)
				{
					dep_type = 0x42;
				}
				else if (*it_dep != 0x00)
				{
					dep_type = *it_dep;
				}
			}

			// UM0701-02 §7.3.13 Page 145 & 150:
			// For DEP compliant passive targets, AutoPollTargetData is a concatenation of
			// InListPassiveTarget (§7.3.5) and InATR (§7.3.6):
			// Tg(1B) + SENS_RES(2B) + SEL_RES(1B) + NFCIDLength(1B) + NFCID1(4B) +
			// NFCID3t(10B) + DIDt(1B) + BSt(1B) + BRt(1B) + TO(1B) + PPt(1B)
			// Total length = 1 + 2 + 1 + 1 + 4 + 10 + 1 + 1 + 1 + 1 + 1 = 24 (0x18) bytes.
			const std::span<const u8> nfcid3t(card.data() + mifare_uid_size, 10);
			const u8 ln = 0x18; // 24 bytes

			m_exec_response.assign({
				res,
				0x01,       // NbTg: 1 target found
				dep_type,   // Type 1: DEP type (e.g. 0x40)
				ln,         // Ln 1: 24 bytes
				0x01,       // Logical Number Tg = 1
				0x00, 0x08, // SENS_RES (NFCIP-1 DEP 106 kbps passive target)
				0x40,       // SEL_RES (NFC Forum / ISO 18092 DEP mode)
				0x04        // NFCID1 length: 4 bytes
			});
			m_exec_response.insert(m_exec_response.end(), uid->begin(), uid->end());       // NFCID1t (4B)
			m_exec_response.insert(m_exec_response.end(), nfcid3t.begin(), nfcid3t.end()); // NFCID3t (10B)
			m_exec_response.push_back(0x00);                                               // DIDt
			m_exec_response.push_back(0x00);                                               // BSt
			m_exec_response.push_back(0x00);                                               // BRt
			m_exec_response.push_back(0x09);                                               // TO
			m_exec_response.push_back(0x01);                                               // PPt
			build_response(m_exec_response);
		}
		else
		{
			build_response({res, 0x00}); // No targets found
		}
		break;
	}
	case command_code::tg_get_data:
	case command_code::tg_get_initiator_command:
	{
		// -------------------------------------------------------------------------
		// 7.3.16 TgGetData (0x86)
		// Target mode: retrieves data received from initiator (DEP or ISO14443-4 PICC).
		// Automatically handles supervisory frames (S(TO)REQ / S(WTX)) to prevent timeouts.
		//
		// Requires further hardware implementation (Target mode RF reception of DEP / ISO/IEC 14443-4 data)
		//
		// Expected Request Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x86 (Command Code)
		//
		// Expected Response Frame Parameters:
		//   Length: 2 to 264 bytes
		//   Data:   [0] 0x87 (Response Code)
		//           [1] Status: Bit 7=NAD present, Bit 6=MI (chaining), Bits 0..5=Error code
		//           [2..n] DataIn: Received payload bytes (up to 262 bytes)
		// -------------------------------------------------------------------------
		// 7.3.19 TgGetInitiatorCommand (0x88)
		// Target mode: retrieves raw RF command packet directly from the initiator.
		// (Counterpart of InCommunicateThru on initiator side; no protocol handling).
		//
		// Requires further hardware implementation (Raw Target RF reception from external Initiator)
		//
		// Expected Request Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x88 (Command Code)
		//
		// Expected Response Frame Parameters:
		//   Length: 2 to 264 bytes
		//   Data:   [0] 0x89 (Response Code)
		//           [1] Status: 0x00 = Success, Error code on failure
		//           [2..n] InCommand: Raw command bytes received from initiator (CRC stripped)
		// -------------------------------------------------------------------------
		if (payload.size() != 1)
		{
			build_response();
			break;
		}

		if (m_target_state != 0x01 && m_target_state != 0x81)
		{
			build_response({res, static_cast<u8>(status::invalid_state)});
			break;
		}

		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::tg_get_target_status:
	{
		// -------------------------------------------------------------------------
		// 7.3.21 TgGetTargetStatus (0x8A)
		// Queries the current target state (IDLE, ACTIVATED, DESELECTED, RELEASED) and baud rate.
		//
		// Expected Request Frame Parameters:
		//   Length: 1 byte
		//   Data:   [0] 0x8A (Command Code)
		//
		// Expected Response Frame Parameters:
		//   Length: 3 bytes
		//   Data:   [0] 0x8B (Response Code)
		//           [1] State:
		//                 0x00: TG_IDLE / TG_RELEASED
		//                 0x01: TG_ACTIVATED (NFCIP-1 target activated)
		//                 0x02: TG_DESELECTED
		//                 0x80: PICC_RELEASED (ISO14443-4 PICC released)
		//                 0x81: PICC_ACTIVATED (ISO14443-4 PICC activated)
		//                 0x82: PICC_DESELECTED
		//           [2] BRit: Baud rate in TG_ACTIVATED state:
		//                 Bits 6..4: Initiator speed (000:106k, 001:212k, 010:424k)
		//                 Bits 2..0: Target speed (000:106k, 001:212k, 010:424k)
		// -------------------------------------------------------------------------
		if (payload.size() != 1)
		{
			build_response();
			break;
		}

		tg_get_target_status_response resp{};
		resp.state = m_target_state;
		resp.brit = 0x00;
		build_response(to_bytes(resp));
		break;
	}
	case command_code::tg_init_as_target:
	{
		// -------------------------------------------------------------------------
		// 7.3.14 TgInitAsTarget (0x8C)
		// Configures the PN532 as a target (DEP, ISO14443-4 PICC, or FeliCa target).
		// Activates hardware AutoColl to handle polling and anti-collision automatically
		// until the first valid command frame is received.
		//
		// Requires further hardware implementation (RF Target / PICC AutoColl emulation for ISO/IEC 18092 DEP, ISO/IEC 14443-4 PICC, FeliCa)
		//
		// Expected Request Frame Parameters:
		//   Length: 37 to 132 bytes
		//   Data:   [0] 0x8C (Command Code)
		//           [1] Mode: Bit 0=PassiveOnly, Bit 1=DEPOnly, Bit 2=PICCOnly
		//           [2..7] MifareParams (6B): SENS_RES (2B), NFCID1t (3B), SEL_RES (1B)
		//           [8..25] FeliCaParams (18B): NFCID2t (8B), PAD (8B), SystemCode (2B)
		//           [26..35] NFCID3t (10B): Target NFCID3 for ATR_RES
		//           [36] LEN_Gt, [37..] Gt: General bytes (max 47 bytes)
		//           [..] LEN_Tk, [..] Tk: Historical bytes for ATS (max 48 bytes)
		//
		// Expected Response Frame Parameters:
		//   Length: Variable (at least 3 bytes)
		//   Data:   [0] 0x8D (Response Code)
		//           [1] Mode:
		//                 Bits 1..0: Framing (00:Mifare, 01:Active, 10:FeliCa)
		//                 Bit 2: DEP target activated
		//                 Bit 3: ISO14443-4 PICC activated
		//                 Bits 6..4: Baud rate (000:106k, 001:212k, 010:424k)
		//           [2..n] InitiatorCommand: First frame received from Initiator (e.g. ATR_REQ, RATS)
		// -------------------------------------------------------------------------
		// UM0701-02 §7.3.14: Validate minimum length and parameters
		// Minimum: 1B Cmd + 1B Mode + 6B MifareParams + 18B FeliCaParams + 10B NFCID3t + 1B LEN_Gt + 1B LEN_Tk = 38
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
			if (len_gt > 47 || payload.size() < static_cast<usz>(38 + len_gt))
			{
				build_response(); // Syntax error: LEN_Gt exceeds 47 bytes or data truncated
				break;
			}

			const u8 len_tk = payload[37 + len_gt];
			if (len_tk > 48 || payload.size() != static_cast<usz>(38 + len_gt + len_tk))
			{
				build_response(); // Syntax error: LEN_Tk exceeds 48 bytes or incorrect payload size
				break;
			}
		}

		// Per UM0701-02 §7.3.14, PN532 enters AutoColl listening and returns D5 8D only when an external Initiator activates it.
		// Without an external RF Initiator, remain unactivated and return no fabricated InitiatorCommand frame.
		m_target_state = (payload[1] & 0x04) ? 0x80 : 0x00;
		m_exec_response.clear();
		break;
	}
	case command_code::tg_set_data:
	case command_code::tg_response_to_initiator:
	{
		// -------------------------------------------------------------------------
		// 7.3.17 TgSetData (0x8E)
		// Target mode: transmits response data to initiator in DEP or ISO14443-4 PICC mode.
		// Transmits complete payload in a single frame or as final frame of chained transfer.
		//
		// Requires further hardware implementation (Target mode RF transmission of DEP / ISO/IEC 14443-4 response data)
		//
		// Expected Request Frame Parameters:
		//   Length: 1 to 263 bytes
		//   Data:   [0] 0x8E (Command Code)
		//           [1..n] DataOut: Response payload to transmit (max 262 bytes)
		//
		// Expected Response Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x8F (Response Code)
		//           [1] Status: 0x00 = Success, Error code on failure
		// -------------------------------------------------------------------------
		// 7.3.20 TgResponseToInitiator (0x90)
		// Target mode: transmits raw RF response packet directly to the initiator.
		// (Counterpart of InCommunicateThru on target side; no protocol handling).
		//
		// Requires further hardware implementation (Raw Target RF transmission to external Initiator)
		//
		// Expected Request Frame Parameters:
		//   Length: 1 to 263 bytes
		//   Data:   [0] 0x90 (Command Code)
		//           [1..n] TgResponse: Raw response payload (max 262 bytes)
		//
		// Expected Response Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x91 (Response Code)
		//           [1] Status: 0x00 = Success, Error code on failure
		// -------------------------------------------------------------------------
		if (payload.size() < 1 || payload.size() > 263)
		{
			build_response();
			break;
		}

		if (m_target_state != 0x01 && m_target_state != 0x81)
		{
			build_response({res, static_cast<u8>(status::invalid_state)});
			break;
		}

		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::tg_set_general_bytes:
	case command_code::tg_set_meta_data:
	{
		// -------------------------------------------------------------------------
		// 7.3.15 TgSetGeneralBytes (0x92)
		// Target mode: sets General Bytes (Gt) when fAutomaticATR_RES=0, then triggers ATR_RES.
		//
		// Expected Request Frame Parameters:
		//   Length: 1 to 48 bytes
		//   Data:   [0] 0x92 (Command Code)
		//           [1..n] Gt: General bytes for ATR_RES (max 47 bytes)
		//
		// Expected Response Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x93 (Response Code)
		//           [1] Status: 0x00 = Success
		// -------------------------------------------------------------------------
		// 7.3.18 TgSetMetaData (0x94)
		// Target mode: transmits intermediate chained packet (>262B) with More Information (MI)=1.
		// Only supported in DEP mode.
		//
		// Requires further hardware implementation (Target RF DEP chained packet transmission with More Information bit)
		//
		// Expected Request Frame Parameters:
		//   Length: 1 to 263 bytes
		//   Data:   [0] 0x94 (Command Code)
		//           [1..n] DataOut: Chained packet payload (max 262 bytes)
		//
		// Expected Response Frame Parameters:
		//   Length: 2 bytes
		//   Data:   [0] 0x95 (Response Code)
		//           [1] Status: 0x00 = Success
		// -------------------------------------------------------------------------
		const usz max_len = (command == command_code::tg_set_general_bytes) ? 48u : 263u;
		if (payload.size() > max_len || m_target_state == 0x81)
		{
			build_response();
			break;
		}

		if (m_target_state != 0x01)
		{
			build_response({res, static_cast<u8>(status::invalid_state)});
			break;
		}

		build_response({res, static_cast<u8>(status::success)});
		break;
	}
	case command_code::communicate_thru_ex:
	{
		// -------------------------------------------------------------------------
		// Sony RC-S620/S Section 8.2.11 CommunicateThruEX (0xA0)
		// Direct RF raw transceiver data exchange extension for FeliCa (212/424 kbps).
		//
		// Transmits DataOut directly as an RF command packet to the Target at 212/424 kbps,
		// and returns the received RF response packet as DataIn to the host controller.
		//
		// Expected Request Frame Parameters:
		//   Length: >= 3 bytes (up to 258 bytes in normal/extended frame)
		//   Data:   [0]    0xA0 (Command Code)
		//           [1..2] Timeout (2 bytes, little-endian, unit: 0.5 ms)
		//           [3..n] DataOut: Command data sent to Target (0 to 255 bytes)
		//
		// Expected Response Frame Parameters:
		//   Length: >= 2 bytes
		//   Data:   [0]    0xA1 (Response Code)
		//           [1]    Status: RF transaction status
		//                  0x00 = Success (正常終了)
		//                  0x01 = Timeout (RF 通信中にタイムアウトエラーが発生)
		//                  0x02 = CRC Error (RF 通信中にCRC エラーが発生)
		//                  0x0D = Temperature anomaly (温度異常が発生)
		//                  0x31 = Target mode RF error (Target モードでRF 通信中にRF エラー)
		//                  0x35 = Response length exceeded (受信RF レスポンスがデータ長より大きい)
		//           [2..m] DataIn: Response data received from Target (0 to 255 bytes)
		// -------------------------------------------------------------------------
		if (payload.size() < 3 || payload.size() > 258)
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
			build_response({res, static_cast<u8>(status::timeout)});
			break;
		}

		// RC-S620/S §8.2.11 Page 62: When Timeout is 0000h, transmit DataOut without waiting for an RF reply
		// and return Status 0x01 (Timeout). PC/SC Escape 0xF3 uses reader-side FeliCa turnaround timing (~2.4 ms).
		if (is_pcsc)
		{
			const auto card_info = pcsc->get_card_status(false);
			if (!card_info.present || !card_info.is_felica)
			{
				build_response({res, static_cast<u8>(status::timeout)});
				break;
			}

			if (timeout == 0x0000)
			{
				pcsc->felica_pass_thru(data_out, m_exec_response);
				build_response({res, static_cast<u8>(status::timeout)});
				break;
			}

			send_passthru_response(pcsc->felica_pass_thru(data_out, m_exec_response));
			break;
		}

		// CommunicateThruEX is dedicated to 212/424 kbps FeliCa (ISO/IEC 18092 / JIS X 6319-4) communication.
		// If no card is tapped or the tapped card is not FeliCa (e.g. MIFARE Classic 1K/4K operates on
		// ISO/IEC 14443 Type A 106 kbps), the RF communication receives no response, resulting in a timeout.
		if (timeout == 0x0000 || !card_tapped || get_card_type(card) != card_type::felica)
		{
			build_response({res, static_cast<u8>(status::timeout)});
			break;
		}

		// Future implementation: process FeliCa command packet in data_out and return RF response in DataIn.
		build_response({res, static_cast<u8>(status::success)});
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
