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
	m_exec_response.reserve(300);
	init_register_defaults();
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

	constexpr bool is_valid_power_down_payload(std::span<const u8> payload) noexcept
	{
		// RC-S620/S: WakeUpEnable accepts mask 0x1B (bits 4, 3, 1, 0)
		return payload.size() == 2 && payload[0] == 0x16 && (payload[1] & ~0x1B) == 0;
	}

	constexpr bool is_mifare_auth_op(u8 cmd)
	{
		return cmd == static_cast<u8>(mifare_cmd::auth_key_a) || cmd == static_cast<u8>(mifare_cmd::auth_key_b);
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
	return m_tx_buffer.size() - m_tx_read_pos;
}

void nfc_reader::write_buffer(std::vector<u8>& out, usz max_size)
{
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
		m_last_error = static_cast<u8>(err);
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

void nfc_reader::activate_target_state(u8 br, u8 type, bool is_type_a)
{
	m_ul_card_halted = false;
	clear_type_a_last_read();
	m_ul_pending_comp_write.reset();
	m_rfoff_42_len1_pending = false;
	m_mode = operating_mode::initiator;
	m_initiator_state = initiator_target_state::selected;
	m_tg1_br = br;
	m_tg1_type = type;
	if (is_type_a)
	{
		// RC-S620/S: Type A activation sets CIU_TxAuto (0x6305) to 0x4F
		write_register_value(0x6305, 0x4F);
	}
}

void nfc_reader::reset_sw_target_state()
{
	m_tg1_br = 0x00;
	m_tg1_type = 0x00;
	m_initiator_state = initiator_target_state::released;
	if (m_mode == operating_mode::initiator)
	{
		m_mode = operating_mode::idle;
	}
}

void nfc_reader::clear_target_session()
{
	reset_card_session();
	m_ul_auth_fail_count = 0;
}

void nfc_reader::reset_target_state()
{
	clear_target_session();
	reset_sw_target_state();
}

void nfc_reader::clear_rf_field_reg()
{
	write_register_value(0x6304, static_cast<u8>(read_register_value(0x6304) & ~0x03));
}

void nfc_reader::enter_standby_mode()
{
	m_mode = operating_mode::idle;
	clear_rf_field_reg();
}

void nfc_reader::apply_reset_state()
{
	// RC-S620/S: Reset (0x18 0x01 + ACK) switches Mode to 0x00 (idle) while retaining NbTg, m_last_error, and CIU_TxControl (0x6304 / RF field)
	reset_card_session();
	m_ul_auth_fail_count = 0;
	clear_type_a_last_read();
	m_rfoff_42_len1_pending = false;
	m_mode = operating_mode::idle;
}

void nfc_reader::apply_rf_field_registers(u8 rf_field)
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

void nfc_reader::fail_classic_value_op(u8 res, std::optional<u8> extra)
{
	reset_card_session();
	m_classic_card_halted = true;
	m_last_error = static_cast<u8>(status::success);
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

void nfc_reader::release_target_preserving_type()
{
	// RC-S620/S: retain m_tg1_type so post-release 0x42/0xA0 preserve the last RF protocol
	m_tg1_br = 0x00;
	m_initiator_state = initiator_target_state::released;
}

void nfc_reader::finish_no_target_found(u8 res)
{
	// RC-S620/S: 4A failure clears target state (NbTg=0) while preserving operating Mode and keeping CIU_TxControl (0x6304) RF ON (0x83)
	clear_target_session();
	m_tg1_br = 0x00;
	m_tg1_type = 0x00;
	m_initiator_state = initiator_target_state::released;
	build_response({res, 0x00});
}

void nfc_reader::finish_standby_timeout(u8 res, bool keep_rf_on)
{
	// RC-S620/S: 46/56 failure preserves operating Mode;
	// passive (act_pass=0) keeps RF ON (6304=83) with NbTg=1 in Mode 0 / NbTg=0 in Mode 6,
	// while active (act_pass=1) clears RF (6304=80) with NbTg=0 in Mode 0 / NbTg=1 in Mode 6.
	clear_target_session();
	const bool was_initiator = (m_mode == operating_mode::initiator);
	m_tg1_br = 0x00;
	m_tg1_type = 0x00;
	m_initiator_state = (keep_rf_on == was_initiator)
		? initiator_target_state::released
		: initiator_target_state::selected;
	if (!keep_rf_on)
	{
		clear_rf_field_reg();
	}
	build_status_response(res, status::timeout);
}

void nfc_reader::build_general_status_response(std::vector<u8>& out, u8 res, u8 last_err, bool has_target, u8 br_rx, u8 br_tx, u8 type) const
{
	// RC-S620/S appends SAM status and operating Mode (0x00/0x06) -> 11B with target, 7B without;
	// PN532 UM0701-02 §7.2.3 reads CLAD (bit 7) high in idle Virtual Card mode without external RF.
	const u8 sam_status = (m_sam_mode == sam_mode::virtual_card) ? 0x80 : 0x00;
	const u8 mode = static_cast<u8>(m_mode);
	if (has_target)
	{
		build_response(out, {res, last_err, 0x00, 0x01, 0x01, br_rx, br_tx, type, sam_status, mode});
	}
	else
	{
		build_response(out, {res, last_err, 0x00, 0x00, sam_status, mode});
	}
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

void nfc_reader::commit_sync_response(std::vector<u8>& response_buf, bool pending_reset, std::optional<u8> power_down_wakeup)
{
	clear_power_down_tracking();
	m_pending_reset = pending_reset;
	reset_tx_buffer();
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
}

void nfc_reader::append_response_to_tx(std::vector<u8>& response_buf)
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

void nfc_reader::append_deferred_power_down_response()
{
	build_response(m_power_down_tx_scratch, {response_code(command_code::power_down), static_cast<u8>(status::success)});
	append_response_to_tx(m_power_down_tx_scratch);
}

bool nfc_reader::try_execute_sw_command(std::span<const u8> payload, std::vector<u8>& out, bool& out_pending_reset)
{
	out_pending_reset = false;
	const bool oversized = payload.empty() || payload.size() > max_host_payload_size;
	const auto command = oversized ? command_code::diagnose : static_cast<command_code>(payload[0]);

	out.clear();

	// RC-S620/S §5.2.2: Any packet received while in Mode 1 cancels TgInitTarget and returns to Mode 0
	if (m_mode == operating_mode::target_init)
	{
		m_mode = operating_mode::idle;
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
			if (m_mode != operating_mode::idle || payload.size() != 3 || (payload[2] != 0x01 && payload[2] != 0x02))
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
			if (payload.size() != 2 || m_mode != operating_mode::initiator)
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
		const u8 last_err = std::exchange(m_last_error, u8{0x00});
		const bool has_target = (m_initiator_state != initiator_target_state::released);
		build_general_status_response(out, res, last_err, has_target, m_tg1_br, m_tg1_br, m_tg1_type);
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
		if (m_mode == operating_mode::initiator)
		{
			m_last_error = static_cast<u8>(status::success);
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
		if (payload.size() != 2 || m_mode != operating_mode::idle)
		{
			build_error_response(out);
			break;
		}
		m_parameters_flags = static_cast<u8>((payload[1] & 0x14) | 0x08);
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
		m_sam_mode = mode;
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
		case 0x01: // Handled in execute_command for shared RF/session handling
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
			if (payload.size() != 5 || m_mode != operating_mode::idle ||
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
		if (m_mode != operating_mode::initiator || payload.size() != 3 || payload[1] != 0x01)
		{
			build_error_response(out);
			break;
		}
		if (payload[2] != 0x01 || m_initiator_state == initiator_target_state::released)
		{
			m_last_error = static_cast<u8>(status::context_error);
			build_response(out, {res, 0x01, static_cast<u8>(status::context_error)});
			break;
		}
		if (m_initiator_state != initiator_target_state::deselected)
		{
			reset_card_session();
			clear_type_a_last_read();
			m_initiator_state = initiator_target_state::deselected;
		}
		build_response(out, {res, 0x01, static_cast<u8>(status::success)});
		break;
	}
	case command_code::in_select:
	{
		// RC-S620/S: Mode 6 only (returns 7F in Mode 0); any Tg != 0x01 returns 0x27 (context_error)
		if (m_mode != operating_mode::initiator || payload.size() != 2)
		{
			build_error_response(out);
			break;
		}
		if (payload[1] != 0x01 || m_initiator_state == initiator_target_state::released)
		{
			build_status_response(out, res, status::context_error);
			break;
		}
		if (is_rf_field_off() || m_initiator_state == initiator_target_state::card_lost)
		{
			build_status_response(out, res, status::timeout);
			break;
		}
		m_initiator_state = initiator_target_state::selected;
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
		if (payload.size() > max_len || m_mode == operating_mode::initiator)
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

void nfc_reader::process_request(std::span<const u8> in, std::vector<u8>& card, bool card_tapped)
{
	const std::span<const u8> frame = extract_verified_frame(in);
	const bool has_wakeup_edges = is_wakeup_sequence(in);

	if (m_power_down_awaiting_wakeup)
	{
		// RC-S620/S: a valid command frame wakes PowerDown and emits D5 17 00 (no ACK)
		if (!has_wakeup_edges || (m_power_down_wakeup_flags & 0x10) == 0)
		{
			// RC-S620/S §8.2.3: While in Soft PowerDown, ignore UART frames and disabled wakeup edges
			return;
		}
		append_deferred_power_down_response();
		clear_power_down_tracking();
		return;
	}

	if (frame.empty())
	{
		return;
	}

	// In case NACK is received, the pending response should be retransmitted.
	// So only clear the pending response buffer when a new legitimate request or ACK is received.
	if (std::equal(nack_frame.begin(), nack_frame.end(), frame.begin()))
	{
		if (m_response_offset < m_tx_buffer.size())
		{
			m_tx_read_pos = m_response_offset; // Only retransmit the actual response; do not retransmit ACK
		}
		else
		{
			reset_tx_buffer();
		}
		return;
	}

	// Host ACK confirms completed commands (including Reset 0x18 execution per RC-S620/S §8.2.5)
	if (std::equal(ack_frame.begin(), ack_frame.end(), frame.begin()))
	{
		const bool response_was_pending = (m_response_offset != no_response_offset);
		const bool commit_pending_reset = response_was_pending && m_pending_reset;
		m_pending_reset = false;

		clear_power_down_tracking();
		reset_tx_buffer();

		if (commit_pending_reset)
		{
			apply_reset_state();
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
		if (hdr_info.hdr_len == 1 && hdr_info.tfi == frame_identifier::to_device && m_last_replayable_cmd != 0)
		{
			constexpr u8 tfi = static_cast<u8>(frame_identifier::to_device);
			len1_replay_buf = {
				start_code[0], start_code[1], 0x02, 0xFE, tfi, m_last_replayable_cmd,
				static_cast<u8>(0u - (tfi + m_last_replayable_cmd))
			};
			exec_frame = len1_replay_buf;
			replayed_len1 = true;
		}
	}

	if (!is_valid_host_command_frame(exec_frame))
	{
		build_response();
		commit_sync_response(m_exec_response);
		return;
	}

	const std::span<const u8> payload = extract_frame_payload(exec_frame);
	if (!replayed_len1)
	{
		// Other commands clear the replay slot so a subsequent LEN=1 frame returns 7F.
		m_last_replayable_cmd = (!payload.empty() &&
			(payload[0] == static_cast<u8>(command_code::get_firmware_version) ||
			 payload[0] == static_cast<u8>(command_code::get_general_status)))
			? payload[0]
			: u8{0};
	}

	const bool is_valid_power_down = is_valid_power_down_payload(payload);

	const bool pending_reset = execute_command(exec_frame, card, card_tapped);
	const std::optional<u8> power_down_wakeup =
		(is_valid_power_down && m_exec_response.empty()) ? std::optional<u8>(payload[1]) : std::nullopt;
	commit_sync_response(m_exec_response, pending_reset, power_down_wakeup);
}

bool nfc_reader::execute_command(std::span<const u8> frame, std::vector<u8>& card, bool card_tapped)
{
	m_exec_response.clear();

	if (card_tapped)
	{
		ensure_card_initialized(card);
	}
	else
	{
		reset_target_state();
	}

	const std::span<const u8> payload = extract_frame_payload(frame);
	const bool check_rf_reg_sync = (payload.size() >= 4 &&
		static_cast<command_code>(payload[0]) == command_code::write_register &&
		has_write_reg_addr_in_range(payload, 0x6304, 0x6304));

	const u8 old_r04 = check_rf_reg_sync ? read_register_value(0x6304) : 0;
	bool sw_pending_reset = false;
	if (try_execute_sw_command(payload, m_exec_response, sw_pending_reset))
	{
		if (check_rf_reg_sync)
		{
			const u8 new_r04 = read_register_value(0x6304);
			if (((old_r04 & 0x03) != 0) && ((new_r04 & 0x03) == 0))
			{
				// RC-S620/S: clearing CIU_TxControl (0x6304) RF bits powers down RF/card while preserving operating Mode and NbTg
				clear_target_session();
			}
		}
		return sw_pending_reset;
	}

	// RC-S620/S §5.2.2: Any packet received while in Mode 1 cancels TgInitTarget and returns to Mode 0
	if (m_mode == operating_mode::target_init)
	{
		m_mode = operating_mode::idle;
	}

	const auto ensure_rf_active = [&]()
	{
		const u8 r04 = read_register_value(0x6304);
		if ((r04 & 0x03) != 0x03)
		{
			write_register_value(0x6304, static_cast<u8>(r04 | 0x03));
		}
	};

	const auto command = static_cast<command_code>(payload[0]);
	const u8 res = response_code(command);
	const auto prepare_raw_rf_exchange = [&](std::span<const u8> data_out, bool allow_retries) -> bool
	{
		// Empty DataOut while RF off leaves 6304=80; on non-FeliCa, 1st call returns 0x02 (0x01 on 0x42 when MaxRtyCOM > 0) and 2nd returns 0x01
		if (data_out.empty())
		{
			const bool emit_crc_err = is_rf_field_off() && std::exchange(m_rfoff_42_len1_pending, false);
			const status empty_st = emit_crc_err
				? map_retried_error(status::crc_error, allow_retries && m_max_rty_com != 0)
				: status::timeout;
			build_status_response(res, empty_st);
			return false;
		}
		m_rfoff_42_len1_pending = false;
		if (is_rf_field_off())
		{
			reset_card_session();
			ensure_rf_active();
			build_status_response(res, status::timeout);
			return false;
		}
		return true;
	};

	const auto exec_raw_rf_exchange = [&](std::span<const u8> data_out, bool allow_retries, bool timeout_zero)
	{
		// RC-S620/S: FeliCa 0x42/0xA0 stay usable after InDeselect and InRelease (Mode=6, NbTg=0);
		// non-FeliCa targets (MIFARE Classic / Ultralight / NTAG) require an activated, selected target.
		if (m_tg1_type != 0x10 && (m_initiator_state == initiator_target_state::released ||
			                       m_initiator_state == initiator_target_state::card_lost ||
			                       m_initiator_state == initiator_target_state::deselected))
		{
			build_status_response(res, status::timeout);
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
			handle_ultralight_exchange(res, data_out, card, false, allow_retries && m_max_rty_com != 0);
		}
		else if (card_t == card_type::mifare_classic)
		{
			handle_fake_classic_exchange(res, data_out, true, card, allow_retries && m_max_rty_com != 0);
		}
		else
		{
			build_status_response(res, status::timeout);
		}
	};

	switch (command)
	{
	case command_code::power_down:
	{
		// RC-S620/S §8.2.3 PowerDown (0x16): soft power-down clears RF and defers D5 17 00 until an enabled WakeUpEnable trigger fires
		// RC-S620/S: WakeUpEnable accepts mask 0x1B (bits 4, 3, 1, 0)
		if (payload.size() != 2 || (payload[1] & ~0x1B) != 0)
		{
			build_response();
			break;
		}

		reset_card_session();
		clear_rf_field_reg();
		m_exec_response.clear();
		break;
	}
	case command_code::rf_configuration:
	{
		// Only CfgItem 0x01 falls through here after SW handling
		// RC-S620/S: reserved bits in CfgItem 0x01 are accepted (only length == 3 is checked)
		if (payload.size() != 3 || payload[1] != 0x01)
		{
			build_response();
			break;
		}

		const u8 rf_field = payload[2];
		apply_rf_field_registers(rf_field);

		if ((rf_field & 0x01) == 0)
		{
			// RC-S620/S: CfgItem 0x01 0x00 clears target state (NbTg=0) and powers down card/RF
			// while retaining operating Mode (0x06) and last RF protocol (m_tg1_type) for subsequent 0x42/0xA0.
			clear_target_session();
			m_rfoff_42_len1_pending = (m_tg1_type != 0x10);
			release_target_preserving_type();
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

		if (payload[1] != 0x01 || m_initiator_state == initiator_target_state::released)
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
		if (m_mode != operating_mode::initiator || payload.size() < 2) // Max 264B (262B DataOut) is enforced at frame dispatch
		{
			build_response();
			break;
		}

		// RC-S620/S: validates Tg bits 7 and 5; MI bit 0x41 returns 7F (2B) or 0x13 (>2B) on MIFARE Classic,
		// and all FeliCa 0x40 requests (including 0x40 0x01 / 0x40 0x41) return 7F.
		if ((payload[1] & 0xBF) != 0x01 || m_initiator_state == initiator_target_state::released)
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
		if (m_tg1_type == 0x10)
		{
			// RC-S620/S: InDataExchange (0x40) does not support FeliCa (all payloads return 7F; PN533 allows passthrough)
			build_response();
			break;
		}
		bool type_a_mi_replay_read = false;
		if ((payload[1] & 0x40) != 0)
		{
			const auto fake_type = get_card_type(card);
			if (fake_type == card_type::mifare_ultralight || fake_type == card_type::mifare_classic)
			{
				// RC-S620/S: on Type A Layer 3 / MIFARE targets, 0x40 0x41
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

		if (m_initiator_state == initiator_target_state::deselected)
		{
			// PN533 UM0801-03 §8.4.8: Automatically re-select deselected target before data exchange
			m_initiator_state = initiator_target_state::selected;
		}

		const auto card_t = get_card_type(card);
		const std::span<const u8> data_out = payload.subspan(2);

		if (card_t == card_type::mifare_ultralight)
		{
			handle_ultralight_exchange(res, data_out, card, type_a_mi_replay_read, m_max_rty_com != 0);
			break;
		}

		if (card_t != card_type::mifare_classic)
		{
			build_status_response(res, status::timeout);
			break;
		}

		handle_fake_classic_exchange(res, data_out, false, card, m_max_rty_com != 0, type_a_mi_replay_read);
		break;
	}
	case command_code::in_communicate_thru:
	{
		// RC-S620/S: Mode 6 only; max 256B payload (255B DataOut); 257..264B returns 7F (>264B silently dropped)
		if (m_mode != operating_mode::initiator || payload.size() > 256)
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
		finish_standby_timeout(res, act_pass == 0x00);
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
			reset_target_state();
		}
		else
		{
			ensure_rf_active();
			reset_target_state();
			enter_standby_mode();
		}

		m_last_error = static_cast<u8>(status::timeout);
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

		ensure_rf_active();
		if (card_tapped && in_list_br_ty == 0x00)
		{
			const auto card_t = get_card_type(card);
			std::array<u8, 7> uid_buf{};
			const auto uid_bytes = get_card_uid_bytes(card, uid_buf);
			if (uid_bytes.empty() || (payload.size() > 3 && !matches_type_a_uid_filter(payload.subspan(3), uid_bytes)))
			{
				finish_no_target_found(res);
				break;
			}

			finish_fake_type_a_activation(res, card_t, card, uid_bytes);
		}
		else
		{
			finish_no_target_found(res);
		}
		break;
	}
	case command_code::in_psl:
	{
		// RC-S620/S: Mode 6 only; rejects BR_R/BR_S > 0x02 (847 kbps -> 7F); any Tg != 0x01 returns 0x27
		if (m_mode != operating_mode::initiator || payload.size() != 4 || payload[2] > 0x02 || payload[3] > 0x02)
		{
			build_response();
			break;
		}

		if (m_initiator_state == initiator_target_state::released || payload[1] != 0x01)
		{
			build_status_response(res, status::context_error);
			break;
		}

		if (is_rf_field_off() || m_initiator_state == initiator_target_state::card_lost)
		{
			build_status_response(res, status::timeout);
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
		if (m_mode != operating_mode::initiator || payload.size() < 3)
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

		build_status_response(res, status::timeout);
		break;
	}
	case command_code::in_release:
	{
		// RC-S620/S: Mode 6 only, strictly 3B [0x52][0x01][Tg] -> 4B [D5][53][01][Status];
		// releasing Tg=0x01 clears NbTg to 0x00 while keeping Mode=0x06.
		if (m_mode != operating_mode::initiator || payload.size() != 3 || payload[1] != 0x01)
		{
			build_response();
			break;
		}

		if (payload[2] != 0x01 || m_initiator_state == initiator_target_state::released)
		{
			m_last_error = static_cast<u8>(status::context_error);
			build_response({res, 0x01, static_cast<u8>(status::context_error)});
			break;
		}

		clear_target_session();
		release_target_preserving_type();
		build_response({res, 0x01, static_cast<u8>(status::success)});
		break;
	}
	case command_code::tg_init_as_target:
	{
		// RC-S620/S §8.2.7 TgInitTarget (0x8C):
		// [0x8C][Mode][MifareParams(6B)][212/424kParams(18B)][NFCID3t(10B)][Gt(0..47B)] (no LEN_Gt / LEN_Tk)
		// Rejected in Mode 6 (Initiator active).
		// RC-S620/S: does not validate Mode byte (payload[1]); all values enter Mode 1.
		if (m_mode == operating_mode::initiator || payload.size() < 36 || payload.size() > 83)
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

		if (m_initiator_state != initiator_target_state::released)
		{
			reset_target_state();
		}
		m_mode = operating_mode::target_init;
		clear_rf_field_reg();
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
		if (m_mode != operating_mode::initiator)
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
