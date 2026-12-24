#pragma once

#include "util/types.hpp"
#include "util/atomic.hpp"
#include "util/endian.hpp"
#include "mifare_types.h"
#include "pcsc_driver.h"
#include "Utilities/Thread.h"

#include <condition_variable>
#include <functional>
#include <deque>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>

// Sony RC-S620/S (PN533 core) NFC controller host protocol
class nfc_reader
{
public:
	nfc_reader();
	~nfc_reader();

	nfc_reader(const nfc_reader&) = delete;
	nfc_reader& operator=(const nfc_reader&) = delete;
	nfc_reader(nfc_reader&&) = delete;
	nfc_reader& operator=(nfc_reader&&) = delete;

	// Get the buffer size required by write_buffer
	usz get_buffer_size() const;

	// Writes ACK and response to an external buffer (up to max_size bytes)
	void write_buffer(std::vector<u8>& out, usz max_size = umax);

	// Processes a request received from the host and ensures the configured device ("Fake", empty, or PC/SC reader name) is active.
	// Card data is only used in Fake mode (accepts uninitialized/partial/full dumps and normalizes to standard card sizes).
	void process_request(std::span<const u8> in, std::string_view device_name, std::vector<u8>& card, bool card_tapped = true);

	// Requests non-blocking cancellation of any active, opening, or closing PC/SC driver I/O
	void cancel_pending_io();

private:
	// PC/SC Reader integration
	std::string m_device_name{pcsc_driver::fake_reader_name};   // Guarded by m_device_mutex
	std::string m_worker_device_name{pcsc_driver::fake_reader_name}; // Worker-owned active reader name
	std::shared_ptr<pcsc_driver> m_pcsc;
	std::shared_ptr<pcsc_driver> m_opening_pcsc; // Guarded by m_device_mutex during pcsc_driver::open()

	// Switches back to synchronous Fake mode (cancels/defers closing active PC/SC without blocking caller)
	void switch_to_fake_mode();

	// Opens or switches PC/SC reader asynchronously on the worker thread
	void request_pcsc_device(std::string_view target_name, bool start_worker);
	void apply_requested_device();
	void reset_device_session_locked(std::string_view active_name);

	// Thread-safe snapshot of active PC/SC driver instance
	std::shared_ptr<pcsc_driver> get_pcsc() const;

	// Mifare Classic authentication key type
	enum class auth_key : u8
	{
		none  = 0,
		key_a = 1,
		key_b = 2,
	};

	// Variables for retaining internal status
	static constexpr usz mifare_1k_size   = 1024;
	static constexpr usz mifare_1k_blocks = 64;
	static constexpr usz no_response_offset = umax;
	static constexpr usz max_host_payload_size = 264;
	std::vector<u8> m_tx_buffer = {};
	usz m_tx_read_pos = 0;
	usz m_response_offset = no_response_offset;

	// MIFARE Classic / Ultralight internal authentication state
	s32 m_authenticated_sector = -1;
	auth_key m_authenticated_key = auth_key::none;
	bool m_classic_card_halted = false; // Guarded by m_exec_mutex; set after failed auth / 0x30 fail / 0xA0 reject / value-op 0x00 drop (auth->0x14, others->0x01)
	s32 m_cached_trailer_sector = -1;
	std::array<u8, 3> m_cached_trailer_access = {}; // Sector trailer access bytes [6..8] only (never stores keys)
	std::array<u8, mifare_block_size> m_transfer_buffer = {};
	bool m_transfer_buffer_valid = false;
	u8 m_transfer_src_block = 0;
	u8 m_transfer_op = 0;
	s32 m_transfer_operand = 0;
	bool m_ul_authenticated = false;
	u8 m_ul_auth_fail_count = 0;
	bool m_ul_card_halted = false;             // Guarded by m_exec_mutex; set after UL error/NAK so next op returns 0x01
	bool m_type_a_has_last_read = false;       // Guarded by m_exec_mutex; residual 0x40 command buffer replay for short 0x30 / MI-bit 0x41 on Type A Layer 3
	u8 m_type_a_last_read_page = 0;            // Guarded by m_exec_mutex
	std::optional<u8> m_ul_pending_comp_write; // Guarded by m_exec_mutex; 2-phase 0x42/0xA0 COMP_WRITE target page
	bool m_rfoff_42_len1_pending = false;      // Guarded by m_exec_mutex; first empty 0x42/0xA0 after non-FeliCa RF off returns 0x02, second returns 0x01

	// Internal CIU / EEPROM / SFR storage & GPIO / operating mode state
	void init_register_defaults();
	u8 read_register_value(u16 address) const;
	void write_register_value(u16 address, u8 value);

	static constexpr usz ciu_reg_base = 0x6100;  // XRAM-mapped CL/CIU/Andet register window
	static constexpr usz ciu_reg_size = 0x0300;  // 0x6100..0x63FF
	static constexpr usz eeprom_size = 256;      // PN533 UM0801-03 §6.1 / RC-S620/S §1.2: 0xA000..0xA0FF
	static constexpr usz sfr_table_size = 63;    // RC-S620/S accessible SFRs in 0xFF80..0xFFFF (superset of PN533 Table 16's 26)

	std::array<u8, ciu_reg_size> m_ciu_regs{};
	std::array<u8, eeprom_size> m_eeprom{};
	std::array<u8, sfr_table_size> m_sfr_values{};

	u8 m_gpio_p3 = 0x20; // Guarded by m_sw_state_mutex
	u8 m_gpio_p7 = 0x07; // Guarded by m_sw_state_mutex; bit 0 preserved for SFR 0xFFF7 reads, masked to bits 2..1 on WriteGPIO/ReadGPIO (PN533 §8.2.6)
	atomic_t<u8> m_parameters_flags{0x1C}; // Default 0x1C (PN533 §8.2.8 Table 17 / RC-S620/S §8.2.2): b4=fAutomaticRATS(1) | b3=1 fixed | b2=fAutomaticATR_RES(1)
	atomic_t<u8> m_last_error{0x00};
	atomic_t<u8> m_ciu_txcontrol{0x80}; // Atomic mirror of CIU_TxControl (0x6304) written under m_sw_state_mutex
	atomic_t<u8> m_tg1_br{0x00};
	atomic_t<u8> m_tg1_type{0x00};

	// RAM RF configuration state (PN533 UM0801-03 §8.4.1 / RC-S620/S §8.2.4)
	u8 m_max_rty_com = 0x00;
	u8 m_max_passive_retries = 0xFF; // RC-S620/S Table 8-3: MxRtyPassiveActivation
	std::array<u8, 9> m_rf_analog_14443_4{};              // Applied by InPSL (0x4E)

	// RC-S620/S operating mode state machine (RC-S620/S §5.1 / Table 6-2)
	enum class operating_mode : u8
	{
		idle        = 0, // Mode 0: Initial / Standby
		target_init = 1, // Mode 1: TgInitTarget waiting for Initiator
		initiator   = 6, // Mode 6: Active Initiator communication
	};
	atomic_t<operating_mode> m_mode{operating_mode::idle};

	// PN532 UM0701-02 §7.2.10 / AN10682 §12.3.7 SAM configuration mode (pure software state)
	enum class sam_mode : u8
	{
		normal       = 0x01,
		virtual_card = 0x02,
		wired_card   = 0x03,
		dual_card    = 0x04,
	};
	atomic_t<sam_mode> m_sam_mode{sam_mode::normal};

	// Target activation state in Initiator mode
	enum class initiator_target_state : u8
	{
		released   = 0,
		selected   = 1,
		deselected = 2,
		card_lost  = 3, // Logical Tg=1 preserved on RF/PC/SC timeout until InRelease / Reset / RF off
	};
	atomic_t<initiator_target_state> m_initiator_state{initiator_target_state::released};

	// Chip-to-host frames use 1-byte 0x00 preamble and postamble; host-to-chip frames accept
	// an undetermined number of bytes (0..n) of undetermined values per PN533 UM0801-03 §7.1.1.6
	static constexpr u8 preamble = 0x00;
	static constexpr u8 postamble = 0x00;

	// Start code of every frame
	static constexpr std::array<u8, 2> start_code = {0x00, 0xFF};

	// ACK frame (without preamble and postamble)
	static constexpr std::array<u8, 4> ack_frame = {0x00, 0xFF, 0x00, 0xFF};

	// NACK frame (without preamble and postamble)
	static constexpr std::array<u8, 4> nack_frame = {0x00, 0xFF, 0xFF, 0x00};

	// Error frame (application level error, e.g. syntax error) (without preamble and postamble)
	static constexpr std::array<u8, 6> error_frame = {0x00, 0xFF, 0x01, 0xFF, 0x7F, 0x81};

	// Frame identifier (direction of an information frame)
	enum class frame_identifier : u8
	{
		to_device = 0xD4,
		to_host = 0xD5,
	};

	// Command codes (the response code is always the command code + 1)
	enum class command_code : u8
	{
		// Miscellaneous commands (PN533 UM0801-03 §8.2 + RC-S620/S §8.2.1 - §8.2.5)
		diagnose                       = 0x00,
		get_firmware_version           = 0x02,
		get_general_status             = 0x04,
		read_register                  = 0x06,
		write_register                 = 0x08,
		read_gpio                      = 0x0C,
		write_gpio                     = 0x0E,
		set_serial_baud_rate           = 0x10, // AN10682 §5.3 / PN532 UM0701-02 §7.2.8 (software mock)
		set_parameters                 = 0x12,
		sam_configuration              = 0x14, // AN10682 §12.3.7 / PN532 UM0701-02 §7.2.10 (software mock)
		power_down                     = 0x16, // RC-S620/S §8.2.3 (overrides PN533 removal)
		reset                          = 0x18, // RC-S620/S §8.2.5 (overrides PN533 AlparCommandForTDA)

		// RF configuration & testing (PN533 UM0801-03 §8.4.1 - §8.4.2 + RC-S620/S §8.2.4)
		rf_configuration               = 0x32,
		rf_regulation_test             = 0x58,

		// Initiator commands (PN533 UM0801-03 §8.4.3 - §8.4.14 + RC-S620/S §8.2.6, §8.2.11)
		in_quartet_byte_exchange       = 0x38, // PN533-only (returns 7F on RC-S620/S)
		in_data_exchange               = 0x40,
		in_communicate_thru            = 0x42,
		in_deselect                    = 0x44,
		in_jump_for_psl                = 0x46,
		in_activate_deactivate_paypass = 0x48, // PN533-only (returns 7F on RC-S620/S)
		in_list_passive_target         = 0x4A,
		in_psl                         = 0x4E,
		in_atr                         = 0x50,
		in_release                     = 0x52,
		in_select                      = 0x54,
		in_jump_for_dep                = 0x56,
		communicate_thru_ex            = 0xA0, // RC-S620/S §8.2.11

		// Target commands (PN533 UM0801-03 §8.4.15 - §8.4.24 + RC-S620/S §8.2.7 - §8.2.10)
		tg_get_data                    = 0x86,
		tg_get_initiator_command       = 0x88, // PN533-only (returns 7F on RC-S620/S)
		tg_get_target_status           = 0x8A, // PN533-only (returns 7F on RC-S620/S)
		tg_init_as_target              = 0x8C,
		tg_set_data                    = 0x8E,
		tg_response_to_initiator       = 0x90, // PN533-only (returns 7F on RC-S620/S)
		tg_set_general_bytes           = 0x92,
		tg_set_meta_data               = 0x94, // PN533-only (returns 7F on RC-S620/S)
		tg_set_data_secure             = 0x96, // PN533-only (returns 7F on RC-S620/S)
		tg_set_meta_data_secure        = 0x98, // PN533-only (returns 7F on RC-S620/S)
	};

	// Status byte error codes (bits 5..0; RC-S620/S §8.1 Table 8-1 & PN533 UM0801-03 §8.1 Table 15)
	enum class status : u8
	{
		success                  = 0x00,
		timeout                  = 0x01,
		crc_error                = 0x02,
		parity_error             = 0x03,
		sdd_bit_count_error      = 0x04,
		mifare_framing_error     = 0x05, // PN533 only
		bit_collision_error      = 0x06, // PN533 only
		hw_buffer_overflow       = 0x07, // RC-S620/S §8.1 (PN533: comm buffer insufficient)
		ciu_rf_buffer_overflow   = 0x09, // PN533 only
		active_rf_timeout        = 0x0A,
		protocol_error           = 0x0B,
		temperature_error        = 0x0D,
		internal_buffer_overflow = 0x0E, // PN533 only
		sdd_length_exceeded      = 0x10, // RC-S620/S §8.1 (PN533: invalid parameter)
		unsupported_dep_command  = 0x12, // PN533 only
		format_error             = 0x13,
		mifare_auth_error        = 0x14, // Returned by RC-S620/S on MIFARE Auth failure (unlisted in Table 8-1)
		nfc_secure_unsupported   = 0x18, // PN533 only
		i2c_busy                 = 0x19, // PN533 only
		nfc_secure_ok            = 0x20, // PN533 §8.1 / §8.4.17
		uid_bcc_error            = 0x23, // PN533 only
		invalid_state            = 0x25,
		not_allowed              = 0x26, // PN533 only
		context_error            = 0x27,
		target_released          = 0x29,
		type_b_id_mismatch       = 0x2A, // PN533 only
		type_b_disappeared       = 0x2B, // PN533 only
		nfcid3_mismatch          = 0x2C, // PN533 only
		overcurrent_error        = 0x2D, // PN533 only
		nad_missing              = 0x2E, // PN533 only
		target_deselected        = 0x2F, // RC-S620/S only
		rf_off_error             = 0x31, // RC-S620/S only (Table 8-1 / §8.2.8-§8.2.11 Target RF error)
		fw_buffer_overflow       = 0x32, // RC-S620/S only
		unexpected_nack          = 0x34, // RC-S620/S only
		length_exceeded          = 0x35, // RC-S620/S only
	};

	static constexpr u8 response_code(command_code command)
	{
		return static_cast<u8>(static_cast<u8>(command) + 1);
	}

	// Normal information frame header (preamble/postamble handled separately)
	struct frame_header
	{
		std::array<u8, 2> start = start_code;
		u8 len = 0; // Length of TFI + data
		u8 lcs = 0; // Length checksum (len + lcs == 0)
		frame_identifier tfi = frame_identifier::to_host;
	};

	// Extended information frame header (len and lcs are 0xFF in the normal header position)
	struct extended_frame_header
	{
		std::array<u8, 2> start = start_code;
		std::array<u8, 2> marker = {0xFF, 0xFF};
		be_t<u16, 1> len = 0; // Length of TFI + data
		u8 lcs = 0;           // Length checksum (len_m + len_l + lcs == 0)
		frame_identifier tfi = frame_identifier::to_host;
	};

	// Frame footer
	struct frame_footer
	{
		u8 dcs = 0; // Data checksum (tfi + data + dcs == 0)
	};

	// Card types supported by emulated Fake card storage
	enum class card_type : u8
	{
		unknown           = 0,
		mifare_classic    = 1, // MIFARE Classic 1K / 4K (ISO/IEC 14443-3 Type A)
		mifare_ultralight = 2, // MIFARE Ultralight / Ultralight C (ISO/IEC 14443-3 Type A)
	};

	static card_type get_card_type(std::span<const u8> card);
	static bool is_ultralight_card(std::span<const u8> card);
	static bool is_7byte_classic_uid(std::span<const u8> card);
	static void ensure_card_initialized(std::vector<u8>& card);

	static constexpr bool is_4k_card(std::span<const u8> card) noexcept
	{
		return card.size() > mifare_1k_size;
	}

	// Mifare block geometric information (supporting asymmetric 1K / 4K layout)
	struct mifare_block_info
	{
		u8 sector = 0;
		u8 block_rel = 0;
		u8 trailer_block = 0;
		bool is_trailer = false;
		u8 cond_index = 0;
	};

	static constexpr mifare_block_info get_mifare_block_info(u8 block) noexcept
	{
		mifare_block_info info{};
		if (block < 128)
		{
			// Sectors 0..31: 4 blocks per sector (Mifare Classic 1K / 4K lower sectors)
			info.sector = block / 4;
			info.block_rel = block % 4;
			info.trailer_block = static_cast<u8>(info.sector * 4 + 3);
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

			// NXP MF1S703x Table 5: blocks 0..4 -> C0, 5..9 -> C1, 10..14 -> C2, 15 (trailer) -> C3
			info.cond_index = static_cast<u8>(info.block_rel / 5);
		}
		return info;
	}

	// Mifare Classic block access conditions
	struct access_bits
	{
		u8 c1 = 0;
		u8 c2 = 0;
		u8 c3 = 0;
		bool valid = false;

		constexpr u8 code() const
		{
			return static_cast<u8>((c1 << 2) | (c2 << 1) | c3);
		}
	};

	// Helpers for Mifare Classic 1K / 4K & Ultralight card emulation
	static std::optional<std::array<u8, mifare_uid_size>> get_card_uid(std::span<const u8> card);
	static std::span<const u8> get_card_uid_bytes(std::span<const u8> card, std::array<u8, 7>& out_uid);
	static std::span<const u8> get_block_span(std::span<const u8> card, u8 block);
	static access_bits get_access_bits_bytes(std::span<const u8> access_bytes, u8 cond_index);
	static access_bits get_access_bits(std::span<const u8> trailer, u8 cond_index);
	static bool are_sector_access_bits_valid(std::span<const u8> trailer);
	static bool get_value_from_block(std::span<const u8> block, s32& out_value, u8& out_addr);
	static bool is_mifare_data_access_allowed(u8 cmd, u8 c, auth_key key);
	enum class mifare_stage_result : u8
	{
		ok,
		rejected,
		inc_overflow,
		dec_underflow,
	};
	mifare_stage_result stage_mifare_transfer_buffer(u8 cmd, u8 block, std::span<const u8> block_data, std::span<const u8> data_out);

	struct mifare_check_result
	{
		mifare_block_info info{};
		u8 c = 0;
		usz offset = 0;
		status error = status::success;

		bool ok() const { return error == status::success; }
	};

	void clear_target_session();
	void reset_card_session();
	void reset_pcsc_session(const std::shared_ptr<pcsc_driver>& pcsc);
	void reset_target_state();
	void activate_target_state(u8 br, u8 type, bool is_type_a = false);
	void enter_standby_mode(const std::shared_ptr<pcsc_driver>& pcsc);
	void apply_reset_state();
	bool is_rf_field_off_state(bool is_pcsc, const std::shared_ptr<pcsc_driver>& pcsc) const noexcept
	{
		return (m_ciu_txcontrol.load() & 0x03) == 0 || (is_pcsc && pcsc && pcsc->is_rf_field_off());
	}
	struct frame_header_info
	{
		usz hdr_len = 0;
		usz data_offset = 0;
		frame_identifier tfi = frame_identifier::to_host;
	};
	static frame_header_info parse_frame_header_info(std::span<const u8> frame) noexcept;
	static std::span<const u8> extract_frame_payload(std::span<const u8> frame) noexcept;
	void clear_rf_field_reg_locked();
	void apply_rf_field_registers_locked(u8 rf_field);
	static bool is_valid_host_command_frame(std::span<const u8> frame) noexcept;
	static inline u8 extract_cmd_byte(std::span<const u8> frame) noexcept
	{
		const auto payload = extract_frame_payload(frame);
		return payload.empty() ? 0 : payload[0];
	}
	static constexpr bool is_activation_command(u8 cmd)
	{
		return cmd == static_cast<u8>(command_code::in_jump_for_dep) ||
		       cmd == static_cast<u8>(command_code::in_jump_for_psl) ||
		       cmd == static_cast<u8>(command_code::in_list_passive_target);
	}
	static constexpr bool is_abortable_rf_exchange(u8 cmd)
	{
		return cmd == static_cast<u8>(command_code::in_data_exchange) ||
		       cmd == static_cast<u8>(command_code::in_communicate_thru) ||
		       cmd == static_cast<u8>(command_code::communicate_thru_ex);
	}
	static constexpr bool is_sw_fast_path_command(u8 cmd) noexcept
	{
		switch (static_cast<command_code>(cmd))
		{
		case command_code::diagnose:
		case command_code::get_firmware_version:
		case command_code::get_general_status:
		case command_code::read_register:
		case command_code::write_register:
		case command_code::read_gpio:
		case command_code::write_gpio:
		case command_code::set_serial_baud_rate:
		case command_code::set_parameters:
		case command_code::sam_configuration:
		case command_code::reset:
		case command_code::rf_configuration:
		case command_code::in_deselect:
		case command_code::in_select:
		case command_code::rf_regulation_test:
		case command_code::tg_get_data:
		case command_code::tg_get_initiator_command:
		case command_code::tg_get_target_status:
		case command_code::tg_set_data:
		case command_code::tg_response_to_initiator:
		case command_code::tg_set_general_bytes:
		case command_code::tg_set_meta_data:
		case command_code::tg_set_data_secure:
		case command_code::tg_set_meta_data_secure:
			return true;
		default:
			return false;
		}
	}
	mifare_check_result check_mifare_block_access(std::span<const u8> card, u8 block, bool allow_trailer, bool allow_block_0 = false) const;
	void handle_fake_classic_exchange(u8 res, std::span<const u8> data_out, bool is_raw_thru, std::vector<u8>& card, bool rty_enabled = false, bool type_a_mi_replay_read = false);
	u8 resolve_type_a_read_block(std::span<const u8> data_out, bool replay_read) const noexcept
	{
		if (replay_read || data_out.size() < 2)
		{
			return m_type_a_has_last_read ? m_type_a_last_read_page : u8{0x00};
		}
		return data_out[1];
	}
	void clear_type_a_last_read() noexcept
	{
		m_type_a_has_last_read = false;
		m_type_a_last_read_page = 0;
	}
	static constexpr status map_retried_error(status st, bool rty_enabled) noexcept
	{
		// RC-S620/S: with MaxRtyCOM > 0, retried 0x40 (0x13) and 0x42 (0x02/0x03) RF errors time out to 0x01.
		return (rty_enabled && (st == status::crc_error || st == status::parity_error || st == status::format_error))
			? status::timeout
			: st;
	}
	bool auto_rats_enabled() const noexcept
	{
		return (m_parameters_flags.load() & 0x10) != 0;
	}
	bool is_tcl_active(const pcsc_driver::card_status& card_info) const noexcept
	{
		return card_info.is_iso14443_4 && auto_rats_enabled();
	}
	static bool ats_supports_br(std::span<const u8> ats, u8 br_r, u8 br_s) noexcept;
	void handle_ultralight_exchange(u8 res, std::span<const u8> data_out, std::vector<u8>& card, bool type_a_mi_replay_read = false, bool rty_enabled = false);
	void append_type_a_target_data(u8 tg, u16 atqa, u8 sak, std::span<const u8> uid, std::span<const u8> ats = {});
	void append_felica_pol_res(u8 tg, std::span<const u8> idm, std::span<const u8> pmm, std::optional<u16> sys_code = std::nullopt);
	void fail_classic_value_op(u8 res, std::optional<u8> extra = std::nullopt);
	void finish_mifare_stage_response(u8 res, mifare_stage_result stage_res, bool rty_enabled = false);
	void fail_classic_halted(u8 res, status err);
	void fail_ul_halted(u8 res, status err);
	void fail_ul_write_a2_reject(u8 res);
	void begin_ul_comp_write(u8 res, std::span<const u8> data_out, bool rty_enabled, bool phase1_ok, bool phase1_got_nak);
	void release_target_preserving_type(const std::shared_ptr<pcsc_driver>& pcsc, bool is_pcsc);
	void mark_target_lost(const std::shared_ptr<pcsc_driver>& pcsc);
	void finish_no_target_found(u8 res, const std::shared_ptr<pcsc_driver>& pcsc, bool skip_pcsc_unpower = false);
	void finish_standby_timeout(u8 res, const std::shared_ptr<pcsc_driver>& pcsc, bool keep_rf_on = false);
	void finish_target_timeout(u8 res, const std::shared_ptr<pcsc_driver>& pcsc);
	static bool in_data_exchange_verifies_rf_presence(const pcsc_driver::card_status& card_info, u8 tg1_type, std::span<const u8> data_out) noexcept;
	static void append_iso14443_4_ats(std::vector<u8>& resp, const pcsc_driver::card_info& card_info);
	void build_general_status_response(std::vector<u8>& out, u8 res, u8 last_err, bool has_target, u8 br_rx, u8 br_tx, u8 type) const;
	void finish_type_a_activation(u8 res, const pcsc_driver::card_info& card_info, bool auto_rats, const std::shared_ptr<pcsc_driver>& pcsc);
	bool finish_type_b_activation(u8 res, const pcsc_driver::card_info& card_info, const std::shared_ptr<pcsc_driver>& pcsc, u8 br = 0x00);
	void finish_fake_type_a_activation(u8 res, card_type card_t, std::span<const u8> card, std::span<const u8> uid_bytes);

	// Requires at least sizeof(frame_header) bytes
	static inline bool is_extended_frame(std::span<const u8> frame)
	{
		const auto header = read_from_ptr<frame_header>(frame);
		return header.len == 0xFF && header.lcs == 0xFF;
	}

	inline bool remove_pre_and_postamble() const
	{
		return (m_parameters_flags.load() & (1 << 6)) != 0;
	}

	inline void reset_tx_buffer_locked()
	{
		m_tx_buffer.clear();
		m_tx_read_pos = 0;
		m_response_offset = no_response_offset;
	}

	// Appends an ACK frame (with preamble and postamble, unless removed via SetParameters fRemovePrePostAmble) to m_tx_buffer
	inline void append_ack_to_tx()
	{
		const bool strip_ambles = remove_pre_and_postamble();

		if (!strip_ambles)
		{
			m_tx_buffer.push_back(preamble);
		}

		m_tx_buffer.insert(m_tx_buffer.end(), ack_frame.begin(), ack_frame.end());

		if (!strip_ambles)
		{
			m_tx_buffer.push_back(postamble);
		}
	}

	// Detects a frameless UART wakeup sequence (>= 5 rising edges under 8N1 per RC-S620/S §1.1.1 & §8.2.3).
	// Precondition: caller already confirmed extract_verified_frame(in).empty().
	static bool is_wakeup_sequence(std::span<const u8> in) noexcept;

	// Extracts and validates the first host frame (ignoring 0..n undetermined preamble bytes before 0x00 0xFF
	// and 0..n undetermined postamble bytes after DCS / ACK / NACK per PN533 UM0801-03 §7.1.1.6)
	static std::span<const u8> extract_verified_frame(std::span<const u8> in);

	// Records any unacknowledged in-flight worker command as aborted before advancing m_task_seq (requires m_buffer_mutex).
	// Returns true when an in-flight activation command was aborted.
	inline bool mark_inflight_aborted_locked() noexcept
	{
		// Store abort watermarks before ++m_task_seq so worker release-acquire sees the abort whenever it observes the new seq
		bool aborted_activation = false;
		if (m_pending_activation_id != 0)
		{
			m_aborted_activation_id.store(m_pending_activation_id);
			m_pending_activation_id = 0;
			aborted_activation = true;
		}
		if (m_pending_worker_task_id != 0)
		{
			m_aborted_task_id.release(m_pending_worker_task_id);
			m_pending_worker_task_id = 0;
		}
		return aborted_activation;
	}

	inline void clear_power_down_tracking_locked() noexcept
	{
		m_pending_power_down_task_id = 0;
		m_power_down_wakeup_flags = 0;
		m_power_down_awaiting_wakeup = false;
		m_power_down_wakeup_seen = false;
	}

	inline void clear_pending_ack_locked() noexcept
	{
		m_pending_ack_seq = 0;
		m_pending_reset_ack = false;
	}

	inline void set_pending_ack_locked(u64 seq, bool pending_reset) noexcept
	{
		if (pending_reset)
		{
			m_pending_ack_seq = seq;
			m_pending_reset_ack = true;
		}
		else
		{
			clear_pending_ack_locked();
		}
	}

	inline void reset_sequence_tracking_locked() noexcept
	{
		m_pending_worker_task_id = 0;
		m_pending_activation_id = 0;
		clear_pending_ack_locked();
		m_aborted_task_id.release(0);
		m_aborted_activation_id.store(0);
		clear_power_down_tracking_locked();
	}

	// Commits synchronous ACK + response buffer into m_tx_buffer and updates sequence/pending-ACK tracking.
	// Returns true when an in-flight activation command was aborted.
	bool commit_sync_response(std::vector<u8>& response_buf, bool pending_reset = false, std::optional<u8> power_down_wakeup = std::nullopt);
	void append_response_to_tx_locked(std::vector<u8>& response_buf);
	void append_deferred_power_down_response_locked();

	// Attempts to execute pure software/register/GPIO/Target-SW/idle InSelect commands under held m_sw_state_mutex.
	// Returns true when handled cleanly without needing blocking PC/SC I/O or m_exec_mutex.
	bool try_execute_sw_command_locked(std::span<const u8> payload, bool is_pcsc, const std::shared_ptr<pcsc_driver>& pcsc, std::vector<u8>& out, bool& out_pending_reset, bool prune_queue_if_inline);

	// Returns true when m_task_queue has no conflicting work for inline execution
	bool can_prune_queue_for_inline_locked(bool allow_deferred_reset_bypass);

	// Builds a valid response frame from prefix + in into explicit output buffer or m_exec_response; empty builds an error frame
	void build_prefixed_response(std::vector<u8>& out, std::span<const u8> prefix, std::span<const u8> in) const;
	inline void build_prefixed_response(std::span<const u8> prefix, std::span<const u8> in)
	{
		build_prefixed_response(m_exec_response, prefix, in);
	}
	inline void build_response(std::vector<u8>& out, std::span<const u8> in) const
	{
		build_prefixed_response(out, {}, in);
	}
	inline void build_error_response(std::vector<u8>& out) const
	{
		build_prefixed_response(out, {}, {});
	}
	inline void build_response(std::vector<u8>& out, std::initializer_list<u8> in) const
	{
		build_prefixed_response(out, {}, std::span<const u8>(in.begin(), in.size()));
	}
	inline void build_response(std::span<const u8> in = {})
	{
		build_prefixed_response(m_exec_response, {}, in);
	}
	inline void build_response(std::initializer_list<u8> in)
	{
		build_prefixed_response(m_exec_response, {}, std::span<const u8>(in.begin(), in.size()));
	}
	void build_status_response(std::vector<u8>& out, u8 res, status err);
	inline void build_status_response(u8 res, status err)
	{
		build_status_response(m_exec_response, res, err);
	}

	// Asynchronous worker for time-consuming PC/SC operations (avoids blocking caller threads)
	void ensure_worker_started_locked();
	void stop_worker();
	static constexpr usz max_pooled_task_frames = 8;
	std::vector<u8> alloc_task_frame_locked(std::span<const u8> frame);
	void recycle_task_frame_locked(std::vector<u8>& frame);
	void clear_task_queue_locked();
	void prune_superseded_tasks_locked();
	enum class worker_task_kind : u8
	{
		command = 0,
		apply_reset = 1,
	};

	struct worker_task
	{
		u64 id = 0;
		std::vector<u8> frame;
		worker_task_kind kind = worker_task_kind::command;
	};

	void ensure_worker_pcsc_ready();
	void execute_worker_command_locked(worker_task& task, std::vector<u8>& dummy_card);
	void worker_loop();
	bool execute_command(std::span<const u8> frame, std::vector<u8>& card, bool card_tapped);

	// Lock ordering (always acquire in ascending rank to avoid deadlock):
	// m_worker_lifecycle_mutex -> m_exec_mutex -> m_sw_state_mutex -> m_device_mutex / m_task_mutex -> m_buffer_mutex
	mutable std::mutex m_exec_mutex;
	mutable std::mutex m_sw_state_mutex;
	mutable std::mutex m_device_mutex;
	mutable std::mutex m_buffer_mutex;
	std::mutex m_worker_lifecycle_mutex;
	std::mutex m_task_mutex;
	std::condition_variable m_task_cv;
	std::unique_ptr<named_thread<std::function<void()>>> m_worker_thread;
	atomic_t<bool> m_pcsc_mode{false};
	atomic_t<bool> m_pcsc_active{false};
	atomic_t<bool> m_device_switch_pending{false};
	atomic_t<bool> m_worker_running{false};
	atomic_t<bool> m_worker_stop{false};
	atomic_t<u64> m_task_seq{0};
	atomic_t<u64> m_min_worker_task_id{0};
	atomic_t<u64> m_active_exec_task_id{0};
	u64 m_pending_worker_task_id = 0;            // Guarded by m_buffer_mutex
	u64 m_pending_activation_id = 0;             // Guarded by m_buffer_mutex
	u64 m_pending_ack_seq = 0;                   // Guarded by m_buffer_mutex; sequence awaiting host ACK commit
	bool m_pending_reset_ack = false;            // Guarded by m_buffer_mutex; deferred Reset (0x18 0x01) awaiting host ACK
	u64 m_pending_power_down_task_id = 0;        // Guarded by m_buffer_mutex; queued PowerDown (0x16) task awaiting completion/wakeup
	u8 m_power_down_wakeup_flags = 0;            // Guarded by m_buffer_mutex
	bool m_power_down_awaiting_wakeup = false;   // Guarded by m_buffer_mutex
	bool m_power_down_wakeup_seen = false;       // Guarded by m_buffer_mutex
	std::vector<u8> m_power_down_tx_scratch;     // Reused scratch buffer under m_buffer_mutex for deferred D5 17 00
	u8 m_last_replayable_cmd = 0;                // Guarded by m_buffer_mutex; LEN=1 replay opcode (0x02 / 0x04 only)
	atomic_t<u64> m_aborted_task_id{0};       // Written under m_buffer_mutex on ACK/command abort
	atomic_t<u64> m_aborted_activation_id{0}; // Written under m_buffer_mutex on ACK/command abort
	std::deque<worker_task> m_task_queue;
	bool m_worker_task_busy = false;                                // Guarded by m_task_mutex
	std::vector<std::vector<u8>> m_free_task_frames;                // Guarded by m_task_mutex
	std::deque<std::shared_ptr<pcsc_driver>> m_closing_pcsc_queue; // Guarded by m_task_mutex
	std::shared_ptr<pcsc_driver> m_active_closing_pcsc;             // Guarded by m_task_mutex
	std::vector<u8> m_sw_response;                                  // Guarded by m_sw_state_mutex
	std::vector<u8> m_exec_response;                                // Guarded by m_exec_mutex
	pcsc_driver::card_info m_exec_card_info;
	steady_clock::time_point m_last_device_open_attempt{};

	CHECK_SIZE(frame_header, 5);
	CHECK_SIZE(extended_frame_header, 8);
	CHECK_SIZE(frame_footer, 1);
};
