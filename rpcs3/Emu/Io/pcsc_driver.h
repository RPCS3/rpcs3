#pragma once

#include "util/types.hpp"

#include <chrono>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Presence and protocol flags for a detected card (scalar-only snapshot, zero heap allocations)
struct pcsc_card_status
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

	constexpr pcsc_card_status status_snapshot() const noexcept
	{
		return {present, is_felica, felica_speed, is_mifare, is_iso14443_4, is_type_b, sak, sak_valid};
	}

	constexpr void copy_status(const pcsc_card_status& s) noexcept
	{
		present = s.present;
		is_felica = s.is_felica;
		felica_speed = s.felica_speed;
		is_mifare = s.is_mifare;
		is_iso14443_4 = s.is_iso14443_4;
		is_type_b = s.is_type_b;
		sak = s.sak;
		sak_valid = s.sak_valid;
	}
};

// Information about a detected card in a PC/SC reader
struct pcsc_card_info : pcsc_card_status
{
	std::vector<u8> atr;
	std::vector<u8> uid;
	std::vector<u8> pmm;
	u16 system_code = 0xFFFF;
	u16 atqa = 0x0000;
	std::vector<u8> historical_bytes;
	std::vector<u8> ats;

	void clear() noexcept;
};

// Cross-platform PC/SC smartcard / NFC reader driver
class pcsc_driver
{
public:
	static constexpr std::string_view fake_reader_name = "Fake";

	pcsc_driver();
	~pcsc_driver();

	pcsc_driver(const pcsc_driver&) = delete;
	pcsc_driver& operator=(const pcsc_driver&) = delete;
	pcsc_driver(pcsc_driver&&) noexcept;
	pcsc_driver& operator=(pcsc_driver&&) noexcept;

	// Enumerates all available PC/SC smartcard / NFC readers on the system
	static std::vector<std::string> list_readers();

	// Opens connection to a specific reader by name
	bool open(std::string_view reader_name);

	// Closes the reader and releases handles
	void close();

	// Cancels any blocking PC/SC wait (such as SCardGetStatusChange) without acquiring m_impl->m_mutex
	void cancel_io();

	// Returns true if open on a valid reader
	bool is_open() const;

	// Releases target session (resets auth in-place via reconnect / exits Part 3 mode, keeping cached identity until removal)
	void release_target(bool reset_auth = false);

	// Returns true when the opened reader was identified as an Identiv uTrust / CLOUD 370x F / 470x F reader
	bool is_identiv() const;

	// Returns true when the contactless RF field is currently switched off via Escape 0x96
	bool is_rf_field_off() const;

	// Ensures or switches contactless RF field on/off via Identiv Escape 0x96 (fast no-op when already in the requested state)
	bool set_rf_field(bool on);

	// Returns scalar card presence and protocol flags without copying vector fields.
	// When verify_presence is false, returns the validated active session cache without re-polling PC/SC.
	pcsc_card_status get_card_status(bool verify_presence = true);

	// Returns card presence and identity information (UID, ATR, FeliCa/MIFARE type).
	// Reuses out_info vector capacity without heap reallocations on hot paths.
	bool get_card_info(pcsc_card_info& out_info, bool require_felica_pmm = true);

	// Validates a 4-byte (CL1/CL2) MIFARE Classic Auth UID against cached card UID without heap allocations.
	// Returns true when no cached UID is available or when auth_uid matches CL1 (4B) or CL2 UID3..UID6 (4B).
	bool check_mifare_auth_uid(std::span<const u8> auth_uid) const;

	// High-level NFC operations translated from PN532 / RC-S620/S:

	enum class mifare_value_result : u8
	{
		success = 0,
		rejected = 1,    // Card or reader security/format check rejected the operation, or card removed
		unsupported = 2, // Reader firmware does not support native value block APDUs (FF F0 / FF C2 00 03)
	};

	// FeliCa raw RF frame pass-through (used for CommunicateThruEX 0xA0)
	// Uses Identiv FeliCa Pseudo-APDUs (FF 40..4A) or CNTLESS_FELICA_PASS_THRU (Escape 0xF3)
	bool felica_pass_thru(std::span<const u8> felica_cmd, std::vector<u8>& felica_resp);

	// Mifare Classic Authentication (Load Keys FF 82 + General Authenticate FF 86)
	bool mifare_authenticate(u8 block, bool key_a, std::span<const u8, 6> key, bool* out_can_prefetch = nullptr);

	// Post-response worker-idle hints on Identiv uTrust readers (zero added response latency):
	// Re-warms volatile slot 0x01 with the UID-bound proven key after 4A/InAutoPoll, and
	// prefetches a proven read-first sector via FF B1 after successful MIFARE Auth.
	bool preload_proven_mifare_key();
	bool prefetch_proven_mifare_sector(u8 block);

	// Mifare Classic / Ultralight Read Binary (PAPDU_MIFARE_READ_BINARY: FF B0, or cached FF B1 sector read)
	bool mifare_read_block(u8 block, std::span<u8, 16> block_out);

	// Mifare Classic / Ultralight Update Binary (PAPDU_MIFARE_UPDATE_BINARY: FF D6)
	bool mifare_write(u8 block, std::span<const u8> block_data);

	// Mifare Ultralight 2-Phase COMPATIBILITY WRITE (MF0ULX1 §10.5: 0xA0 <Pg> -> 0x0A -> 16B -> 0x0A)
	bool ultralight_comp_write(u8 page, std::span<const u8> data);

	// Mifare Classic Value Block Increment / Decrement (Identiv FF F0 / PC/SC Part 3 AMD1 FF C2 00 03)
	mifare_value_result mifare_value_op(bool is_increment, u8 block, s32 operand);

	// ISO/IEC 14443-3 Pass-Through (PAPDU_ISO14443_PART3_PASS_THRU: FF EF 01 00 Lc ...)
	bool part3_pass_thru(std::span<const u8> data, std::vector<u8>& response);

	// ISO14443-4 T=CL Pass-Through (PAPDU_TCL_PASS_THRU: FF FE 00 00 Lc ...)
	// Sends APDU/raw data to card via T=CL and receives card response (including card SW1/SW2)
	bool tcl_pass_thru(std::span<const u8> data, std::vector<u8>& response);

private:
	struct impl;
	std::unique_ptr<impl> m_impl;

	// Clears cached card identity information (caller holds or acquires m_impl->m_mutex)
	void invalidate_card_cache();

	// Polls reader status; checks whether a contactless card is currently present in the RF field
	bool is_card_present();

	// Disconnects from the current card
	void disconnect_card(bool reset = false);

	// Probes whether the active reader is an Identiv uTrust/CLOUD device via Escape 0x12 (caller holds m_impl->m_mutex)
	bool is_identiv_locked();

	// Populates and validates m_impl->m_cached_card_info while holding m_impl->m_mutex
	bool ensure_card_info_locked(bool verify_presence, bool require_felica_pmm = false);

	// Queries FeliCa PMm and System Code via FF 40 REQC when not yet cached (caller holds m_impl->m_mutex)
	bool populate_felica_pmm_locked(pcsc_card_info& info, bool allow_le_retry);

	// Configures reader hardware parameters (e.g. FeliCa polling on Identiv uTrust 370xF)
	void configure_reader_if_needed();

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

	// Connects to the card (using shared mode), optionally returning live SCardStatus ATR data
	bool connect_card_locked(u8* out_atr = nullptr, usz* out_atr_len = nullptr, bool* out_status_queried = nullptr);

	// Disconnects the active PC/SC card handle without clearing cached card identity (caller holds m_impl->m_mutex)
	void disconnect_handle_locked(disconnect_disposition disp);

	// Reconnects the active card handle in-place via SCardReconnect (reset_card or unpower_card)
	bool reconnect_card_locked(disconnect_disposition disp);

	// Reconnects with RESET_CARD or falls back to a fresh shared connection if not disconnected
	bool reconnect_or_connect_locked();

	// Loads a 6-byte MIFARE key into the reader volatile slot (caller holds m_impl->m_mutex)
	bool load_volatile_key_locked(std::span<const u8, 6> key, u8 key_type, bool is_utrust, u8& out_slot);

	// Reads 48B of MIFARE Classic sector `sector` into m_sector_cache_data via FF B1 (caller holds m_impl->m_mutex)
	bool fetch_mifare_sector_to_cache_locked(u8 sector);

	// Releases any temporary idle DIRECT handle while holding m_impl->m_mutex
	void disconnect_direct_locked();

	// Ensures an active shared T=0/T=1 card connection while holding m_impl->m_mutex
	bool ensure_shared_card_locked();

	// Internal single-frame Part 3 Pass-Through (caller holds m_impl->m_mutex)
	bool part3_pass_thru_locked(std::span<const u8> data, std::vector<u8>* response, bool allow_comp_write_phase1, bool* did_reset);

	// Stack-buffered / status-only internal transport helpers (caller holds m_impl->m_mutex)
	bool transmit_apdu_buf(std::span<const u8> apdu, std::span<u8> rx_buf, usz& rx_len);
	bool transmit_apdu_locked(std::span<const u8> apdu, std::vector<u8>& response);
	u16 transmit_apdu_le_retry_locked(std::span<u8> cmd_buf, usz apdu_len, std::span<u8> rx_buf, usz& rx_len, bool retry_on_6700 = true);
	u16 transmit_apdu_sw(std::span<const u8> apdu);
	bool control_buf(u32 control_code, std::span<const u8> in_data, std::span<u8> rx_buf, usz& rx_len);
	bool send_escape_ioctl_buf(std::span<const u8> escape_data, std::span<u8> rx_buf, usz& rx_len);
	bool send_escape_buf(std::span<const u8> escape_data, std::span<u8> rx_buf, usz& rx_len);
	bool set_rf_field_locked(bool on, bool wait_for_presence = true);
	bool rf_power_cycle_locked();
	void finish_rf_on_locked(std::chrono::milliseconds wait_budget, bool wait_for_presence = true);

	// Marks the reader as temporarily unavailable/disconnected while keeping the driver open for auto-reconnect
	void mark_reader_disconnected(s64 ret);
};
