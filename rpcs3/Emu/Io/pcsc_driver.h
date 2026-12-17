#pragma once

#include "util/types.hpp"
#include "util/atomic.hpp"

#include <span>
#include <string_view>

// Cross-platform PC/SC smartcard / NFC reader driver
class pcsc_driver
{
	friend class nfc_reader;

public:
	static constexpr std::string_view fake_reader_name = "Fake";

	pcsc_driver();
	~pcsc_driver();

	pcsc_driver(const pcsc_driver&) = delete;
	pcsc_driver& operator=(const pcsc_driver&) = delete;
	pcsc_driver(pcsc_driver&&) = delete;
	pcsc_driver& operator=(pcsc_driver&&) = delete;

	// Enumerates all available PC/SC smartcard / NFC readers on the system
	static std::vector<std::string> list_readers();

private:
	// Presence and protocol flags for a detected card (scalar-only snapshot, zero heap allocations)
	struct card_status
	{
		bool present = false;
		bool is_felica = false;
		u8 felica_speed = 0; // 0 = default/unknown, 1 = 212 kbps, 2 = 424 kbps
		bool is_mifare = false;
		bool is_iso14443_4 = false;
		bool is_type_b = false;
		u8 sak = 0x00;
		bool sak_valid = false;

		constexpr bool is_ultralight() const
		{
			return is_mifare && sak_valid && sak == 0x00;
		}

		constexpr void assign_status(const card_status& other) noexcept
		{
			*this = other;
		}
	};

	// Information about a detected card in a PC/SC reader
	struct card_info : card_status
	{
		std::vector<u8> uid;
		std::vector<u8> pmm;
		u16 system_code = 0xFFFF;
		u16 atqa = 0x0000;
		std::vector<u8> historical_bytes;
		std::vector<u8> ats;

		void clear() noexcept;
	};

	// Opens connection to a specific reader by name
	bool open(std::string_view reader_name);

	// Closes the reader and releases handles
	void close();

	// Cancels any blocking PC/SC wait (such as SCardGetStatusChange) without acquiring m_impl->m_mutex
	void cancel_io();

	// Wakes any abortable retry/sleep/status wait for an aborted host activation without closing the driver
	void abort_active_wait();

	// Zero-allocation host abort check token checked across retry/recovery waits
	struct abort_token
	{
		const atomic_t<u64>* aborted_seq;
		u64 task_id;

		constexpr abort_token() noexcept
			: aborted_seq(nullptr), task_id(0)
		{
		}

		constexpr abort_token(const atomic_t<u64>* seq, u64 id) noexcept
			: aborted_seq(seq), task_id(id)
		{
		}

		bool triggered() const noexcept
		{
			return aborted_seq && task_id != 0 && task_id <= aborted_seq->load();
		}
	};

	// Requested RF modulation filter for InListPassiveTarget (PN533 UM0801-03 §8.4.5 BrTy)
	enum class card_tech_filter : u8
	{
		any = 0,
		type_a = 1,
		felica = 2,
		type_b = 3,
	};

	// Returns true if open on a valid reader
	bool is_open() const;

	// Lock-free check indicating whether a PC/SC card/direct handle is currently open
	bool has_card_handle() const noexcept;

	// Returns and clears whether a mid-session UID change forced card unpower
	bool consume_session_uid_changed() noexcept;

	// Releases target session (resets auth in-place via reconnect / exits Part 3 mode, keeping cached identity until removal)
	void release_target(bool reset_auth = false);

	// Unpowers any active PC/SC card handle (SCARD_UNPOWER_CARD) and clears cached card identity
	void unpower_card();

	// Polls reader status briefly without reconnecting; checks whether a contactless card is currently present
	bool is_card_present();

	// Returns true when the opened reader was identified as an Identiv uTrust / CLOUD 370x F / 470x F reader
	bool is_identiv() const noexcept;

	// Returns true when Polling (0x00) over felica_pass_thru produces a definitive RF/lock result
	// (Identiv hardware, FeliCa Lite Auth1 RF lock, or generic reader with active PCSC3-SUP2 FF C2).
	bool has_definitive_felica_poll();

	// Returns true when an active FeliCa Lite-S / Lite session is locked by Authentication1 (0x10)
	bool is_felica_lite_auth_locked() const noexcept;

	// Returns true when the contactless RF field is logically switched off
	bool is_rf_field_off() const noexcept;

	// Switches logical contactless RF field state (unpowering the card on off; recovers hardware RF-OFF if needed)
	bool set_rf_field(bool on);

	// Synchronizes Identiv CNTLESS_CONTROL_RETRIES (Escape 0xA7) with PN533/RC-S620/S MaxRtyCOM (fast no-op when unchanged)
	void set_rf_retries(bool enabled);

	// Returns scalar card presence and protocol flags without copying vector fields.
	// When verify_presence is false, returns the validated active session cache without re-polling PC/SC.
	card_status get_card_status(bool verify_presence = true);

	// Returns cached scalar card status only when an active handle and validated cache already exist (never cold-connects).
	card_status get_cached_card_status() const;

	// Verifies live target presence and UID match against expected_uid without allocating/copying caller buffers.
	bool verify_active_target_uid(std::span<const u8> expected_uid);

	// Returns card presence and identity information (UID, ATR, FeliCa/MIFARE type).
	// Reuses out_info vector capacity without heap reallocations on hot paths.
	bool get_card_info(card_info& out_info, bool require_felica_pmm = true, bool require_ats = true,
		u8 max_passive_retries = 0xFF, card_tech_filter tech_filter = card_tech_filter::any, abort_token abort = {});

	// Validates a 4-byte (CL1/CL2) MIFARE Classic Auth UID against cached identity (falling back to live presence if uncached) without heap allocations.
	// Returns false if disconnected/absent or if auth_uid mismatches CL1 (4B) or CL2 UID3..UID6 (4B).
	bool check_mifare_auth_uid(std::span<const u8> auth_uid);

	// High-level NFC operations translated from RC-S620/S & PN533:

	enum class mifare_value_result : u8
	{
		success = 0,
		rejected = 1,    // Card or reader security/format check rejected the operation, or card removed
		unsupported = 2, // Reader firmware does not support native value block APDUs (FF F0 / FF C2 00 03)
	};

	// FeliCa raw RF frame pass-through (used for CommunicateThruEX 0xA0)
	// Uses Identiv FeliCa Pseudo-APDUs (FF 40..4A) or CNTLESS_FELICA_PASS_THRU (Escape 0xF3)
	bool felica_pass_thru(std::span<const u8> felica_cmd, std::vector<u8>& felica_resp, bool* out_retryable = nullptr);

	// Mifare Classic Authentication (Load Keys FF 82 + General Authenticate FF 86)
	bool mifare_authenticate(u8 block, bool key_a, std::span<const u8, 6> key);

	// Mifare Classic / Ultralight Read Binary (PAPDU_MIFARE_READ_BINARY: FF B0, or cached FF B1 sector read)
	bool mifare_read_block(u8 block, std::span<u8, 16> block_out);

	// Mifare Classic / Ultralight Update Binary (PAPDU_MIFARE_UPDATE_BINARY: FF D6)
	bool mifare_write(u8 block, std::span<const u8> block_data, bool* out_reader_unsupported = nullptr);

	// Mifare Ultralight 2-Phase COMPATIBILITY WRITE (MF0ULX1 §10.5: 0xA0 <Pg> -> 0x0A -> 16B -> 0x0A)
	bool ultralight_comp_write(u8 page, std::span<const u8> data);

	// Probes Phase 1 of Mifare Ultralight 2-Phase COMPATIBILITY WRITE (0xA0 <Pg>) and exits Phase 2 cleanly
	bool ultralight_comp_write_check(u8 page, bool* out_got_nak = nullptr);

	// Mifare Classic Value Block Increment / Decrement (Identiv FF F0 / PC/SC Part 3 AMD1 FF C2 00 03)
	mifare_value_result mifare_value_op(bool is_increment, u8 block, s32 operand);

	// ISO/IEC 14443-3 Pass-Through (PAPDU_ISO14443_PART3_PASS_THRU: FF EF 01 00 Lc ...)
	bool part3_pass_thru(std::span<const u8> data, std::vector<u8>& response, bool* out_retryable = nullptr, bool* out_got_nak = nullptr);

	// ISO14443-4 T=CL Pass-Through (PAPDU_TCL_PASS_THRU: FF FE 00 00 Lc ...)
	// Sends APDU/raw data to card via T=CL and receives card response (including card SW1/SW2)
	bool tcl_pass_thru(std::span<const u8> data, std::vector<u8>& response);

	struct impl;
	const std::unique_ptr<impl> m_impl;

	// Clears cached card identity information (caller holds or acquires m_impl->m_mutex)
	void invalidate_card_cache();

	// Disconnects from the current card
	void disconnect_card(bool reset = false);

	// Probes whether the active reader is an Identiv uTrust/CLOUD device via Escape 0x12 (caller holds m_impl->m_mutex)
	bool is_identiv_locked();

	// Populates and validates m_impl->m_cached_card_info while holding m_impl->m_mutex
	bool ensure_card_info_locked(bool verify_presence, bool require_felica_pmm = false, bool require_ats = true, bool require_event_counter_check = true,
		u8 max_passive_retries = 0xFF, card_tech_filter tech_filter = card_tech_filter::any, abort_token abort = {});

	// Populates ATS / historical bytes for activated ISO 14443-4 T=CL cards (caller holds m_impl->m_mutex)
	void populate_iso14443_4_ats_locked(card_info& info, std::span<const u8> atr, bool is_type_a, bool is_pcsc_storage, bool allow_reset_recovery);

	// Queries FeliCa PMm and System Code via FF 40 REQC when not yet cached (caller holds m_impl->m_mutex)
	bool populate_felica_pmm_locked(card_info& info, bool allow_le_retry);

	// Configures reader hardware parameters (e.g. FeliCa polling on Identiv uTrust 370xF)
	void configure_reader_if_needed();

	// Synchronizes Identiv CNTLESS_CONTROL_RETRIES (Escape 0xA7) while holding m_impl->m_mutex
	void sync_rf_retries_locked();

	enum class disconnect_disposition : u8
	{
		leave,
		reset_card,
		unpower_card,
	};

	enum class live_handle_status : u8
	{
		alive,
		swapped_or_absent,
		reader_disconnected,
	};

	// Opens a DIRECT handle for reader-level escape IOCTLs while holding m_impl->m_mutex
	bool connect_direct_locked(bool retry_on_sharing = false);

	// Validates an already open T=0/T=1 handle via a single SCardStatus call (detects removal, ATR change, and comm errors)
	live_handle_status probe_live_card_handle_locked(u8* out_atr = nullptr, usz* out_atr_len = nullptr);

	// Connects to the card, optionally returning live SCardStatus ATR data
	bool connect_card_locked(u8* out_atr = nullptr, usz* out_atr_len = nullptr, bool* out_status_queried = nullptr, u8 max_passive_retries = 0xFF);

	// Disconnects the active PC/SC card handle without clearing cached card identity (caller holds m_impl->m_mutex)
	void disconnect_handle_locked(disconnect_disposition disp);

	// Invalidates cached card state and unpowers any active PC/SC card handle (caller holds m_impl->m_mutex)
	void unpower_card_locked();

	// Reconnects the active card handle in-place via SCardReconnect (reset_card or unpower_card)
	bool reconnect_card_locked(disconnect_disposition disp);

	// Reconnects with RESET_CARD or falls back to a fresh card connection if not disconnected
	bool reconnect_or_connect_locked();

	// Loads a 6-byte MIFARE key into the reader volatile slot (caller holds m_impl->m_mutex)
	bool load_volatile_key_locked(std::span<const u8, 6> key, u8 key_type, bool is_utrust, u8& out_slot, u8 forced_slot = 0xFF);

	// Verifies manufacturer block 0 UID consistency against m_cached_card_info (caller holds m_impl->m_mutex)
	bool verify_mifare_block0_uid_locked(std::span<const u8> block0);

	// Reads 48B of MIFARE Classic sector `sector` into m_sector_cache_data via FF B1 (caller holds m_impl->m_mutex)
	bool fetch_mifare_sector_to_cache_locked(u8 sector);

	// Releases any temporary idle DIRECT handle while holding m_impl->m_mutex
	void disconnect_direct_locked();

	// Ensures an active shared T=0/T=1 card connection while holding m_impl->m_mutex
	bool ensure_shared_card_locked();

	// Internal single-frame Part 3 Pass-Through (caller holds m_impl->m_mutex)
	struct part3_tx_opts
	{
		std::vector<u8>* response = nullptr;
		std::span<u8> rx_buf{};
		usz* rx_len = nullptr;
		bool allow_comp_write_phase1 = false;
		bool expect_4bit_ack = false;
		bool* did_reset = nullptr;
		bool* reader_unsupported = nullptr;
		bool* got_nak = nullptr;
	};
	bool part3_pass_thru_locked(std::span<const u8> data, const part3_tx_opts& opts);

	// Shared Phase-1 setup/transmit for Mifare Ultralight COMPATIBILITY WRITE (caller holds m_impl->m_mutex)
	bool ultralight_comp_write_phase1_locked(u8 page, bool* out_got_nak = nullptr);

	// Stack-buffered / status-only internal transport helpers (caller holds m_impl->m_mutex)
	bool transmit_apdu_raw_locked(std::span<const u8> apdu, std::span<u8> rx_buf, usz& rx_len);
	bool transmit_apdu_buf(std::span<const u8> apdu, std::span<u8> rx_buf, usz& rx_len);
	bool transmit_apdu_locked(std::span<const u8> apdu, std::vector<u8>& response);
	u16 transmit_apdu_le_retry_locked(std::span<u8> cmd_buf, usz apdu_len, std::span<u8> rx_buf, usz& rx_len, bool retry_on_6700 = true);
	u16 transmit_apdu_sw(std::span<const u8> apdu);

	// PC/SC Part 3 Supplemental v2.01 (FF C2 00 00/01/02) helpers (caller holds m_impl->m_mutex)
	struct c2_tlv_result
	{
		bool has_c0 = false;
		u8 c0_err_obj = 0;
		u16 inner_sw = 0;
		bool rx_rf_error = false;
		std::span<const u8> rx_data;
		std::span<const u8> switch_data;

		constexpr bool is_c0_ok() const noexcept
		{
			return !has_c0 || inner_sw == 0 || (c0_err_obj == 0 && inner_sw == 0x9000);
		}
	};
	static bool parse_c2_tlv_response(std::span<const u8> body, c2_tlv_result& out);
	bool send_c2_control_tlv_locked(u8 p2, std::span<const u8> tlv_payload, u16* out_sw = nullptr, u16* out_inner_sw = nullptr);
	bool transmit_c2_apdu_locked(u8 p2, std::span<const u8> tlv_payload, std::span<u8> rx_buf, usz& rx_len, u16& out_sw, c2_tlv_result* out_tlv = nullptr);
	bool ensure_transparent_session_locked(u8 target_proto);
	void end_transparent_session_locked();
	bool transceive_transparent_locked(u8 target_proto, std::span<const u8> tx_data, std::span<u8> rx_buf, usz& rx_len, bool expect_4bit_ack = false, bool* out_rf_error = nullptr);

	bool control_buf(u32 control_code, std::span<const u8> in_data, std::span<u8> rx_buf, usz& rx_len, s64* out_ret = nullptr);
	bool send_escape_ioctl_buf(std::span<const u8> escape_data, std::span<u8> rx_buf, usz& rx_len);
	bool send_escape_buf(std::span<const u8> escape_data, std::span<u8> rx_buf, usz& rx_len);
	bool set_rf_field_locked(bool on, bool wait_for_presence = true);
	bool rf_power_cycle_locked();
	void finish_rf_on_locked(std::chrono::milliseconds wait_budget, bool wait_for_presence = true);

	// Marks the reader as temporarily unavailable/disconnected while keeping the driver open for auto-reconnect
	void mark_reader_disconnected(s64 ret);
};
