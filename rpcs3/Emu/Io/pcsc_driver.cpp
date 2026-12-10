#include "stdafx.h"
#include "pcsc_driver.h"
#include "util/logs.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <utility>

LOG_CHANNEL(nfc_log, "NFC");

#if defined(_WIN32)

#include <windows.h>
#include <winscard.h>

#if defined(_MSC_VER)
#pragma comment(lib, "winscard.lib")
#endif

#ifndef SCARD_CTL_CODE
#define SCARD_CTL_CODE(code) CTL_CODE(FILE_DEVICE_SMARTCARD, (code), METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

// When UNICODE is defined in RPCS3, standard SCard functions map to wide-char (W).
// Redirect them to ANSI (A) so all call sites can use clean, non-suffixed SCard* names across all platforms.
#undef SCardListReaders
#undef SCardConnect
#undef SCardStatus
#undef SCardGetStatusChange
#define SCardListReaders SCardListReadersA
#define SCardConnect SCardConnectA
#define SCardStatus SCardStatusA
#define SCardGetStatusChange SCardGetStatusChangeA

namespace
{
	using pcsc_reader_state_t = SCARD_READERSTATEA;
	constexpr DWORD CCID_ESCAPE_CTL = SCARD_CTL_CODE(3500);
}

#elif defined(__APPLE__)

#include <PCSC/winscard.h>
#include <PCSC/wintypes.h>

namespace
{
	using pcsc_reader_state_t = SCARD_READERSTATE;
	constexpr DWORD CCID_ESCAPE_CTL = (0x42000000 + 3500);
}

#endif

#if defined(_WIN32) || defined(__APPLE__)

namespace
{
	using pcsc_context_t = SCARDCONTEXT;
	using pcsc_handle_t = SCARDHANDLE;
	using pcsc_dword_t = DWORD;
	using pcsc_long_t = LONG;
	using pcsc_io_request_t = SCARD_IO_REQUEST;

	constexpr pcsc_dword_t C_SCOPE_USER = SCARD_SCOPE_USER;
	constexpr pcsc_dword_t C_SCOPE_SYSTEM = SCARD_SCOPE_SYSTEM;
	constexpr pcsc_dword_t C_SHARE_SHARED = SCARD_SHARE_SHARED;
	constexpr pcsc_dword_t C_SHARE_DIRECT = SCARD_SHARE_DIRECT;
	constexpr pcsc_dword_t C_PROTO_UNDEFINED = SCARD_PROTOCOL_UNDEFINED;
	constexpr pcsc_dword_t C_PROTO_T0 = SCARD_PROTOCOL_T0;
	constexpr pcsc_dword_t C_PROTO_T1 = SCARD_PROTOCOL_T1;
	constexpr pcsc_dword_t C_LEAVE_CARD = SCARD_LEAVE_CARD;
	constexpr pcsc_dword_t C_RESET_CARD = SCARD_RESET_CARD;
	constexpr pcsc_dword_t C_UNPOWER_CARD = SCARD_UNPOWER_CARD;
	constexpr pcsc_dword_t C_STATE_UNAWARE = SCARD_STATE_UNAWARE;
	constexpr pcsc_dword_t C_STATE_CHANGED = SCARD_STATE_CHANGED;
	constexpr pcsc_dword_t C_STATE_UNKNOWN = SCARD_STATE_UNKNOWN;
	constexpr pcsc_dword_t C_STATE_UNAVAILABLE = SCARD_STATE_UNAVAILABLE;
	constexpr pcsc_dword_t C_STATE_PRESENT = SCARD_STATE_PRESENT;
	constexpr pcsc_dword_t C_STATUS_ABSENT = SCARD_ABSENT;
	constexpr pcsc_long_t C_SUCCESS = SCARD_S_SUCCESS;

	inline const SCARD_IO_REQUEST* get_pci(pcsc_dword_t proto)
	{
		return (proto == SCARD_PROTOCOL_T0) ? SCARD_PCI_T0 : SCARD_PCI_T1;
	}
} // namespace

#else // Linux / BSD: dynamically load libpcsclite

#include <dlfcn.h>

namespace
{
	using pcsc_context_t = std::intptr_t;
	using pcsc_handle_t = std::intptr_t;
	using pcsc_dword_t = ulong;
	using pcsc_long_t = long;

	struct pcsc_io_request_t
	{
		pcsc_dword_t dwProtocol;
		pcsc_dword_t cbPciLength;
	};

	struct pcsc_reader_state_t
	{
		const char* szReader;
		void* pvUserData;
		pcsc_dword_t dwCurrentState;
		pcsc_dword_t dwEventState;
		pcsc_dword_t cbAtr;
		u8 rgbAtr[33];
	};

	constexpr pcsc_dword_t C_SCOPE_USER = 0;
	constexpr pcsc_dword_t C_SCOPE_SYSTEM = 2;
	constexpr pcsc_dword_t C_SHARE_SHARED = 2;
	constexpr pcsc_dword_t C_SHARE_DIRECT = 3;
	constexpr pcsc_dword_t C_PROTO_UNDEFINED = 0;
	constexpr pcsc_dword_t C_PROTO_T0 = 1;
	constexpr pcsc_dword_t C_PROTO_T1 = 2;
	constexpr pcsc_dword_t C_LEAVE_CARD = 0;
	constexpr pcsc_dword_t C_RESET_CARD = 1;
	constexpr pcsc_dword_t C_UNPOWER_CARD = 2;
	constexpr pcsc_dword_t C_STATE_UNAWARE = 0;
	constexpr pcsc_dword_t C_STATE_CHANGED = 0x00000002;
	constexpr pcsc_dword_t C_STATE_UNKNOWN = 0x00000004;
	constexpr pcsc_dword_t C_STATE_UNAVAILABLE = 0x00000008;
	constexpr pcsc_dword_t C_STATE_PRESENT = 0x00000020;
	constexpr pcsc_dword_t C_STATUS_ABSENT = 2; // pcsc-lite SCARD_ABSENT bitmask (Windows uses enum value 1 via winscard.h)
	constexpr pcsc_long_t C_SUCCESS = 0;
	constexpr pcsc_dword_t CCID_ESCAPE_CTL = (0x42000000 + 3500);

	// Dynamic API loader for libpcsclite on Linux / BSD systems.
	// Loaded lazily to avoid static initialization / destruction overhead or crashes when PCSC is not installed.
	struct pcsc_dyn_api
	{
		void* handle = nullptr;
		pcsc_long_t (*establish_context)(pcsc_dword_t, const void*, const void*, pcsc_context_t*) = nullptr;
		pcsc_long_t (*release_context)(pcsc_context_t) = nullptr;
		pcsc_long_t (*list_readers)(pcsc_context_t, const char*, char*, pcsc_dword_t*) = nullptr;
		pcsc_long_t (*connect)(pcsc_context_t, const char*, pcsc_dword_t, pcsc_dword_t, pcsc_handle_t*, pcsc_dword_t*) = nullptr;
		pcsc_long_t (*reconnect)(pcsc_handle_t, pcsc_dword_t, pcsc_dword_t, pcsc_dword_t, pcsc_dword_t*) = nullptr;
		pcsc_long_t (*disconnect)(pcsc_handle_t, pcsc_dword_t) = nullptr;
		pcsc_long_t (*status)(pcsc_handle_t, char*, pcsc_dword_t*, pcsc_dword_t*, pcsc_dword_t*, u8*, pcsc_dword_t*) = nullptr;
		pcsc_long_t (*get_status_change)(pcsc_context_t, pcsc_dword_t, pcsc_reader_state_t*, pcsc_dword_t) = nullptr;
		pcsc_long_t (*cancel)(pcsc_context_t) = nullptr;
		pcsc_long_t (*control)(pcsc_handle_t, pcsc_dword_t, const void*, pcsc_dword_t, void*, pcsc_dword_t, pcsc_dword_t*) = nullptr;
		pcsc_long_t (*transmit)(pcsc_handle_t, const pcsc_io_request_t*, const u8*, pcsc_dword_t, pcsc_io_request_t*, u8*, pcsc_dword_t*) = nullptr;
		pcsc_io_request_t* pci_t0 = nullptr;
		pcsc_io_request_t* pci_t1 = nullptr;

		std::once_flag init_flag;
		bool init_success = false;

		~pcsc_dyn_api()
		{
			// dlclose(nullptr) causes SIGSEGV on glibc; only close if a library was actually loaded
			if (handle)
			{
				dlclose(handle);
				handle = nullptr;
			}
		}

		template <typename T>
		T get_sym(const char* name) const
		{
			return reinterpret_cast<T>(dlsym(handle, name));
		}

		bool init()
		{
			std::call_once(init_flag, [this]()
			{
				handle = dlopen("libpcsclite.so.1", RTLD_LAZY);
				if (!handle)
				{
					handle = dlopen("libpcsclite.so", RTLD_LAZY);
				}
				if (!handle)
				{
					init_success = false;
					return;
				}

				establish_context = get_sym<decltype(establish_context)>("SCardEstablishContext");
				release_context   = get_sym<decltype(release_context)>("SCardReleaseContext");
				list_readers      = get_sym<decltype(list_readers)>("SCardListReaders");
				connect           = get_sym<decltype(connect)>("SCardConnect");
				reconnect         = get_sym<decltype(reconnect)>("SCardReconnect");
				disconnect        = get_sym<decltype(disconnect)>("SCardDisconnect");
				status            = get_sym<decltype(status)>("SCardStatus");
				get_status_change = get_sym<decltype(get_status_change)>("SCardGetStatusChange");
				cancel            = get_sym<decltype(cancel)>("SCardCancel");
				control           = get_sym<decltype(control)>("SCardControl");
				transmit          = get_sym<decltype(transmit)>("SCardTransmit");
				pci_t0            = get_sym<pcsc_io_request_t*>("g_rgSCardT0Pci");
				pci_t1            = get_sym<pcsc_io_request_t*>("g_rgSCardT1Pci");

				init_success = establish_context && release_context && list_readers && connect && disconnect && transmit;
			});

			return init_success;
		}
	};

	inline pcsc_dyn_api& get_pcsc_dyn()
	{
		static pcsc_dyn_api s_instance;
		return s_instance;
	}

	template <typename FnPtr, typename... Args>
	inline pcsc_long_t call_pcsc_dyn(FnPtr pcsc_dyn_api::* member, Args&&... args)
	{
		auto& api = get_pcsc_dyn();
		if (!api.init())
		{
			return static_cast<pcsc_long_t>(0x8010001D);
		}
		const auto fn = api.*member;
		return fn ? fn(std::forward<Args>(args)...) : static_cast<pcsc_long_t>(0x8010001D);
	}

	inline pcsc_long_t SCardEstablishContext(pcsc_dword_t scope, const void* r1, const void* r2, pcsc_context_t* ctx)
	{
		return call_pcsc_dyn(&pcsc_dyn_api::establish_context, scope, r1, r2, ctx);
	}

	inline pcsc_long_t SCardReleaseContext(pcsc_context_t ctx)
	{
		return call_pcsc_dyn(&pcsc_dyn_api::release_context, ctx);
	}

	inline pcsc_long_t SCardListReaders(pcsc_context_t ctx, const char* grp, char* readers, pcsc_dword_t* len)
	{
		return call_pcsc_dyn(&pcsc_dyn_api::list_readers, ctx, grp, readers, len);
	}

	inline pcsc_long_t SCardConnect(pcsc_context_t ctx, const char* reader, pcsc_dword_t share, pcsc_dword_t pref, pcsc_handle_t* card, pcsc_dword_t* active)
	{
		return call_pcsc_dyn(&pcsc_dyn_api::connect, ctx, reader, share, pref, card, active);
	}

	inline pcsc_long_t SCardReconnect(pcsc_handle_t card, pcsc_dword_t share, pcsc_dword_t pref, pcsc_dword_t init, pcsc_dword_t* active)
	{
		return call_pcsc_dyn(&pcsc_dyn_api::reconnect, card, share, pref, init, active);
	}

	inline pcsc_long_t SCardDisconnect(pcsc_handle_t card, pcsc_dword_t disp)
	{
		return call_pcsc_dyn(&pcsc_dyn_api::disconnect, card, disp);
	}

	inline pcsc_long_t SCardStatus(pcsc_handle_t card, char* reader, pcsc_dword_t* rlen, pcsc_dword_t* state, pcsc_dword_t* proto, u8* atr, pcsc_dword_t* atrlen)
	{
		return call_pcsc_dyn(&pcsc_dyn_api::status, card, reader, rlen, state, proto, atr, atrlen);
	}

	inline pcsc_long_t SCardGetStatusChange(pcsc_context_t ctx, pcsc_dword_t timeout, pcsc_reader_state_t* states, pcsc_dword_t count)
	{
		return call_pcsc_dyn(&pcsc_dyn_api::get_status_change, ctx, timeout, states, count);
	}

	inline pcsc_long_t SCardCancel(pcsc_context_t ctx)
	{
		return call_pcsc_dyn(&pcsc_dyn_api::cancel, ctx);
	}

	inline pcsc_long_t SCardControl(pcsc_handle_t card, pcsc_dword_t code, const void* in_buf, pcsc_dword_t in_len, void* out_buf, pcsc_dword_t out_len, pcsc_dword_t* ret_len)
	{
		return call_pcsc_dyn(&pcsc_dyn_api::control, card, code, in_buf, in_len, out_buf, out_len, ret_len);
	}

	inline pcsc_long_t SCardTransmit(pcsc_handle_t card, const pcsc_io_request_t* pci, const u8* s_buf, pcsc_dword_t s_len, pcsc_io_request_t* r_pci, u8* r_buf, pcsc_dword_t* r_len)
	{
		return call_pcsc_dyn(&pcsc_dyn_api::transmit, card, pci, s_buf, s_len, r_pci, r_buf, r_len);
	}

	inline const pcsc_io_request_t* get_pci(pcsc_dword_t proto)
	{
		auto& api = get_pcsc_dyn();
		api.init();
		static const pcsc_io_request_t fallback_t0 = {C_PROTO_T0, static_cast<pcsc_dword_t>(sizeof(pcsc_io_request_t))};
		static const pcsc_io_request_t fallback_t1 = {C_PROTO_T1, static_cast<pcsc_dword_t>(sizeof(pcsc_io_request_t))};
		if (proto == C_PROTO_T0)
		{
			return api.pci_t0 ? api.pci_t0 : &fallback_t0;
		}
		return api.pci_t1 ? api.pci_t1 : &fallback_t1;
	}
} // namespace

#endif

namespace
{
	inline bool establish_pcsc_context(pcsc_context_t& ctx)
	{
		pcsc_long_t ret = SCardEstablishContext(C_SCOPE_USER, nullptr, nullptr, &ctx);
		if (ret != C_SUCCESS)
		{
			ret = SCardEstablishContext(C_SCOPE_SYSTEM, nullptr, nullptr, &ctx);
		}
		if (ret != C_SUCCESS || ctx == 0)
		{
			ctx = 0;
			return false;
		}
		return true;
	}

	inline std::span<const u8> build_short_apdu(std::span<u8> buf, u8 cla, u8 ins, u8 p1, u8 p2, std::span<const u8> data)
	{
		if (buf.size() < 5 + data.size())
		{
			return {};
		}
		buf[0] = cla;
		buf[1] = ins;
		buf[2] = p1;
		buf[3] = p2;
		buf[4] = static_cast<u8>(data.size());
		if (!data.empty())
		{
			std::memcpy(buf.data() + 5, data.data(), data.size());
		}
		return {buf.data(), 5 + data.size()};
	}

	constexpr u16 extract_sw(std::span<const u8> rapdu)
	{
		return rapdu.size() >= 2 ? static_cast<u16>((rapdu[rapdu.size() - 2] << 8) | rapdu.back()) : 0;
	}

	constexpr bool is_reader_unsupported_sw(u16 sw)
	{
		return sw == 0x6700 || sw == 0x6800 || sw == 0x6A81 || sw == 0x6B00 ||
		       sw == 0x6D00 || sw == 0x6E00 || sw == 0x6F00 || (sw & 0xFF00) == 0x6C00;
	}

	constexpr std::array<u8, 2> esc_rf_off{0x96, 0x00};
	constexpr std::array<u8, 2> esc_rf_on{0x96, 0x01};
	constexpr std::array<std::vector<u8> pcsc_card_info::*, 5> card_info_vec_fields = {
		&pcsc_card_info::atr,
		&pcsc_card_info::uid,
		&pcsc_card_info::pmm,
		&pcsc_card_info::historical_bytes,
		&pcsc_card_info::ats,
	};

	// Host WinSCard / CCID timing and backoff bounds
	constexpr std::chrono::milliseconds open_unavailable_wait{150};       // Transient DIRECT teardown wait during open()
	constexpr std::chrono::milliseconds transient_unavailable_wait{40};   // First-tick OS settle wait on listed reader DIRECT teardown
	constexpr std::chrono::milliseconds direct_sharing_retry_budget{120}; // Bounded deadline for C_SHARING_VIOLATION retries
	constexpr std::chrono::milliseconds retry_backoff_init{2};            // Initial retry delay (doubles up to per-path max)
	constexpr std::chrono::milliseconds direct_sharing_backoff_max{12};
	constexpr std::chrono::milliseconds reconnect_throttle_interval{500}; // Cooldown between disconnected hotplug checks
	constexpr std::chrono::milliseconds unavailable_grace_period{1000};   // Grace period before marking listed reader disconnected
	constexpr std::chrono::milliseconds rf_reconnect_backoff_max{8};      // Max SCardReconnect poll step after RF ON (2->4->8 ms)
	constexpr std::chrono::milliseconds rf_reconnect_min_wait{25};        // Minimum RF-ON presence wait budget
	constexpr std::chrono::milliseconds rf_reconnect_default_wait{110};   // Default / open / power-cycle RF-ON reconnect budget
	constexpr std::chrono::milliseconds rf_on_total_budget{155};          // Total RF-ON escape + reconnect budget
	constexpr std::chrono::milliseconds rf_power_cycle_off_dwell{20};     // RF-OFF discharge dwell for PICC POR before RF ON
	constexpr std::chrono::milliseconds volatile_key_rf_off_expiry{850};  // Margin below Windows CCID 1000 ms idle power-down incl. Escape 0x96 IPC slack
	constexpr std::chrono::milliseconds retry_ipc_pace_threshold{4};      // Skip extra sleep when a failing WinSCard call already blocked >= 4 ms

	inline std::chrono::milliseconds remaining_ms(std::chrono::steady_clock::time_point deadline, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now())
	{
		return std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
	}

	constexpr bool is_pcsc_contactless_atr(std::span<const u8> atr)
	{
		return atr.size() >= 4 && atr[0] == 0x3B && (atr[1] & 0xF0) == 0x80 && atr[2] == 0x80 && atr[3] == 0x01;
	}

	constexpr u16 deduce_mifare_atqa_from_sak(u8 sak)
	{
		// NXP AN10833 Table 4 / ISO 14443-3 §6.3.2
		if (sak == 0x18 || sak == 0x38)
		{
			return 0x0002; // MIFARE Classic 4K / dual-interface 4K + T=CL
		}
		if (sak == 0x00)
		{
			return 0x0044; // MIFARE Ultralight / NTAG
		}
		return 0x0004; // MIFARE Classic 1K / Mini
	}

	constexpr pcsc_long_t C_E_CANCELLED = static_cast<pcsc_long_t>(0x80100002);
	constexpr pcsc_long_t C_E_INVALID_HANDLE = static_cast<pcsc_long_t>(0x80100003);
	constexpr pcsc_long_t C_E_INSUFFICIENT_BUFFER = static_cast<pcsc_long_t>(0x80100008);
	constexpr pcsc_long_t C_E_UNKNOWN_READER = static_cast<pcsc_long_t>(0x80100009);
	constexpr pcsc_long_t C_E_TIMEOUT = static_cast<pcsc_long_t>(0x8010000A);
	constexpr pcsc_long_t C_SHARING_VIOLATION = static_cast<pcsc_long_t>(0x8010000B);
	constexpr pcsc_long_t C_E_NO_SMARTCARD = static_cast<pcsc_long_t>(0x8010000C);
	constexpr pcsc_long_t C_E_PROTO_MISMATCH = static_cast<pcsc_long_t>(0x8010000F);
	constexpr pcsc_long_t C_E_NOT_READY = static_cast<pcsc_long_t>(0x80100010);
	constexpr pcsc_long_t C_E_NOT_TRANSACTED = static_cast<pcsc_long_t>(0x80100016);
	constexpr pcsc_long_t C_E_READER_UNAVAILABLE = static_cast<pcsc_long_t>(0x80100017);
	constexpr pcsc_long_t C_E_NO_SERVICE = static_cast<pcsc_long_t>(0x8010001D);
	constexpr pcsc_long_t C_E_SERVICE_STOPPED = static_cast<pcsc_long_t>(0x8010001E);
	constexpr pcsc_long_t C_NO_READERS = static_cast<pcsc_long_t>(0x8010002E);
	constexpr pcsc_long_t C_E_COMM_DATA_LOST = static_cast<pcsc_long_t>(0x8010002F);
	constexpr pcsc_long_t C_W_UNRESPONSIVE_CARD = static_cast<pcsc_long_t>(0x80100066);
	constexpr pcsc_long_t C_W_UNPOWERED_CARD = static_cast<pcsc_long_t>(0x80100067);
	constexpr pcsc_long_t C_W_RESET_CARD = static_cast<pcsc_long_t>(0x80100068);
	constexpr pcsc_long_t C_W_REMOVED_CARD = static_cast<pcsc_long_t>(0x80100069);
	constexpr pcsc_long_t C_ERROR_OPERATION_ABORTED = static_cast<pcsc_long_t>(0x000003E3);

	constexpr bool is_recoverable_comm_error(pcsc_long_t ret)
	{
		return ret == C_E_UNKNOWN_READER ||
			ret == C_E_READER_UNAVAILABLE ||
			ret == C_E_NO_SERVICE ||
			ret == C_E_SERVICE_STOPPED ||
			ret == C_NO_READERS ||
			ret == C_E_INVALID_HANDLE ||
			ret == C_E_COMM_DATA_LOST;
	}

	template <typename Func>
	void scan_pcsc_readers(pcsc_context_t ctx, pcsc_long_t& out_ret, Func&& fn)
	{
		std::array<char, 1024> stack_buf{};
		std::vector<char> heap_buf;
		char* buf_ptr = stack_buf.data();
		pcsc_dword_t buf_cap = static_cast<pcsc_dword_t>(stack_buf.size());

		out_ret = SCardListReaders(ctx, nullptr, buf_ptr, &buf_cap);
		if (out_ret == C_E_INSUFFICIENT_BUFFER)
		{
			if (buf_cap <= stack_buf.size())
			{
				buf_cap = 0;
				out_ret = SCardListReaders(ctx, nullptr, nullptr, &buf_cap);
			}
			if ((out_ret == C_SUCCESS || out_ret == C_E_INSUFFICIENT_BUFFER) &&
				buf_cap > stack_buf.size() && buf_cap <= 65536)
			{
				heap_buf.resize(buf_cap);
				buf_ptr = heap_buf.data();
				out_ret = SCardListReaders(ctx, nullptr, buf_ptr, &buf_cap);
			}
		}

		if (out_ret != C_SUCCESS || buf_cap == 0)
		{
			return;
		}

		const usz buf_len = std::min<usz>(buf_cap, heap_buf.empty() ? stack_buf.size() : heap_buf.size());
		const char* ptr = buf_ptr;
		const char* const end = buf_ptr + buf_len;
		while (ptr < end && *ptr != '\0')
		{
			const usz len = strnlen(ptr, static_cast<usz>(end - ptr));
			if (len > 0 && !fn(std::string_view(ptr, len)))
			{
				return;
			}
			ptr += len + 1;
		}
	}
} // namespace

struct pcsc_driver::impl
{
	pcsc_context_t m_context = 0;
	pcsc_handle_t m_card = 0;
	pcsc_dword_t m_active_protocol = C_PROTO_UNDEFINED;
	std::string m_reader_name;
	std::recursive_mutex m_mutex;
	std::mutex m_cancel_mutex; // Protects m_context publish/clear transitions and cancel waits
	std::condition_variable m_cancel_cv;
	bool m_io_cancelled = false;
	std::atomic<bool> m_blocking_status_wait{false};
	std::atomic<bool> m_is_open{false};
	bool m_reader_disconnected = false;
	std::chrono::steady_clock::time_point m_last_reconnect_attempt{};
	std::optional<std::chrono::steady_clock::time_point> m_unavailable_since;
	bool m_card_info_cached = false;
	pcsc_card_info m_cached_card_info{};
	pcsc_card_info m_info_scratch{};
	pcsc_dword_t m_last_event_state = 0;
	pcsc_dword_t m_cached_event_state = 0;
	std::array<u8, 36> m_last_event_atr{};
	usz m_last_event_atr_len = 0;
	bool m_mifare_session_active = false;
	bool m_rf_on_fresh_handle = false;
	bool m_pending_auth_reset = false;
	bool m_suppress_auth_reset_flush = false;
	bool m_reset_before_rf_off = false;

	struct scoped_auth_reset_suppressor
	{
		bool& m_flag;
		bool m_prev;
		explicit scoped_auth_reset_suppressor(bool& flag) noexcept : m_flag(flag), m_prev(flag) { m_flag = true; }
		~scoped_auth_reset_suppressor() { m_flag = m_prev; }
		scoped_auth_reset_suppressor(const scoped_auth_reset_suppressor&) = delete;
		scoped_auth_reset_suppressor& operator=(const scoped_auth_reset_suppressor&) = delete;
		scoped_auth_reset_suppressor(scoped_auth_reset_suppressor&&) = delete;
		scoped_auth_reset_suppressor& operator=(scoped_auth_reset_suppressor&&) = delete;
	};
	std::optional<std::chrono::steady_clock::time_point> m_rf_off_since;
	pcsc_long_t m_last_transmit_ret = C_SUCCESS;
	bool m_reader_configured = false;
	bool m_reader_config_attempted_direct = false;
	bool m_reader_config_attempted_shared = false;
	bool m_ioctl_escape_supported = false;
	bool m_ioctl_escape_blocked = false;
	bool m_rf_switch_supported = false;
	std::atomic<bool> m_rf_field_off{false};
	bool m_rf_power_cycling = false;
	bool m_is_identiv = false;
	bool m_identiv_checked = false;
	bool m_felica_lite_auth_locked = false;
	// Identiv uTrust 3700F supports 1 volatile MIFARE card key slot (Manual §6.2.3/§6.2.4, KeyNum 0x01)
	bool m_volatile_key_valid = false;
	u8 m_volatile_key_slot = 0x01;
	std::array<u8, 6> m_volatile_key{};
	// Single-sector 48-byte read cache populated by PAPDU_MIFARE_READ_SECTOR (FF B1, Manual §6.2.5)
	// Bits 0..2 track per-block validity for data blocks 0..2 of m_sector_cache_sector.
	u8 m_sector_cache_valid_mask = 0;
	u8 m_sector_cache_sector = 0;
	std::array<u8, 48> m_sector_cache_data{};
	// Bounded 2-slot MRU cache of proven MIFARE Classic keys + read-first sector bitmask (1 active 3700F PICC + 1 swap card, zero heap allocs)
	static constexpr usz max_proven_uid_cache = 2;
	struct proven_uid_entry
	{
		bool valid = false;
		bool has_key = false;
		bool key_is_a = false;
		u8 uid_len = 0;
		std::array<u8, 10> uid{};
		std::array<u8, 6> key{};
		u64 read_first_mask = 0; // Bit (sector * 2 + (key_a ? 0 : 1)) for sectors 0..31

		bool matches_uid(std::span<const u8> other) const noexcept
		{
			return uid_len > 0 && uid_len <= uid.size() && other.size() == uid_len &&
				std::memcmp(uid.data(), other.data(), uid_len) == 0;
		}

		void clear() noexcept
		{
			valid = false;
			has_key = false;
			key_is_a = false;
			uid_len = 0;
			std::memset(uid.data(), 0, uid.size());
			std::memset(key.data(), 0, key.size());
			read_first_mask = 0;
		}
	};
	std::array<proven_uid_entry, max_proven_uid_cache> m_proven_uid_ring{};
	bool m_has_active_proven_uid = false;
	bool m_awaiting_first_op_after_auth = false;
	bool m_last_auth_key_a = true;

	static constexpr u64 sector_key_bit(u8 sector, bool key_a) noexcept
	{
		return (sector < 32) ? (u64{1} << (static_cast<u32>(sector) * 2u + (key_a ? 0u : 1u))) : 0;
	}

	void set_shared_protocol(pcsc_dword_t active)
	{
		m_active_protocol = active;
		m_mifare_session_active = false;
	}

	void invalidate_volatile_key_cache()
	{
		m_volatile_key_valid = false;
		m_volatile_key_slot = 0x01;
		std::memset(m_volatile_key.data(), 0, m_volatile_key.size());
	}

	void invalidate_sector_read_cache()
	{
		m_sector_cache_valid_mask = 0;
		m_sector_cache_sector = 0;
		std::memset(m_sector_cache_data.data(), 0, m_sector_cache_data.size());
	}

	void invalidate_sector_block_on_write(u8 block, bool allow_sibling_preserve)
	{
		const u8 sector = block / 4;
		if (!allow_sibling_preserve || block >= 128 || (block % 4) == 3 || m_sector_cache_sector != sector)
		{
			invalidate_sector_read_cache();
			return;
		}
		if (m_sector_cache_valid_mask != 0)
		{
			const usz sector_off = static_cast<usz>(block % 4) * 16u;
			std::memset(m_sector_cache_data.data() + sector_off, 0, 16);
			m_sector_cache_valid_mask &= static_cast<u8>(~(1u << (block % 4)));
			if (m_sector_cache_valid_mask == 0)
			{
				m_sector_cache_sector = 0;
			}
		}
	}

	void invalidate_proven_key_state()
	{
		m_has_active_proven_uid = false;
		m_awaiting_first_op_after_auth = false;
		for (auto& entry : m_proven_uid_ring)
		{
			entry.clear();
		}
	}

	void reset_config_state()
	{
		m_reader_configured = false;
		m_reader_config_attempted_direct = false;
		m_reader_config_attempted_shared = false;
	}

	void clear_event_cache()
	{
		m_cached_event_state = 0;
		if (m_last_event_atr_len > 0)
		{
			std::memset(m_last_event_atr.data(), 0, m_last_event_atr_len);
			m_last_event_atr_len = 0;
		}
	}

	bool atr_changed_from_cached(std::span<const u8> atr) const
	{
		return !atr.empty() && !m_cached_card_info.atr.empty() &&
			(atr.size() != m_cached_card_info.atr.size() ||
			 std::memcmp(atr.data(), m_cached_card_info.atr.data(), atr.size()) != 0);
	}

	proven_uid_entry* active_proven_entry()
	{
		if (!m_has_active_proven_uid)
		{
			return nullptr;
		}
		auto& entry = m_proven_uid_ring[0];
		if (!entry.valid || !m_card_info_cached || !m_cached_card_info.present ||
			!m_cached_card_info.is_mifare || m_cached_card_info.is_ultralight() || !entry.matches_uid(m_cached_card_info.uid))
		{
			return nullptr;
		}
		return &entry;
	}

	void sync_proven_uid_slot(const pcsc_card_info& info)
	{
		m_awaiting_first_op_after_auth = false;
		m_has_active_proven_uid = false;
		if (info.is_felica || info.is_type_b || !info.is_mifare || info.is_ultralight() ||
			info.uid.empty() || info.uid.size() > 10)
		{
			return;
		}
		for (usz i = 0; i < m_proven_uid_ring.size(); ++i)
		{
			if (m_proven_uid_ring[i].valid && m_proven_uid_ring[i].matches_uid(info.uid))
			{
				if (i != 0)
				{
					std::swap(m_proven_uid_ring[0], m_proven_uid_ring[i]);
				}
				m_has_active_proven_uid = true;
				return;
			}
		}
	}

	void record_proven_mifare_auth(bool key_a, std::span<const u8, 6> key)
	{
		m_awaiting_first_op_after_auth = true;
		m_last_auth_key_a = key_a;
		if (!m_card_info_cached || !m_cached_card_info.is_mifare ||
			m_cached_card_info.is_ultralight() || m_cached_card_info.uid.empty() || m_cached_card_info.uid.size() > 10)
		{
			return;
		}

		// Promote matching UID or insert at MRU slot 0 (shifting previous slot 0 -> slot 1)
		usz match_idx = m_proven_uid_ring.size();
		for (usz i = 0; i < m_proven_uid_ring.size(); ++i)
		{
			if (m_proven_uid_ring[i].valid && m_proven_uid_ring[i].matches_uid(m_cached_card_info.uid))
			{
				match_idx = i;
				break;
			}
		}

		if (match_idx == 1)
		{
			std::swap(m_proven_uid_ring[0], m_proven_uid_ring[1]);
		}
		else if (match_idx >= m_proven_uid_ring.size())
		{
			m_proven_uid_ring[1] = m_proven_uid_ring[0];
			auto& entry = m_proven_uid_ring[0];
			entry.clear();
			entry.uid_len = static_cast<u8>(m_cached_card_info.uid.size());
			std::memcpy(entry.uid.data(), m_cached_card_info.uid.data(), entry.uid_len);
			entry.valid = true;
		}

		// Preserve an already-proven Key A as the primary preload key when alternating Key A / Key B;
		// still allow Key B-only cards to preload/restore Key B cleanly.
		auto& active = m_proven_uid_ring[0];
		if (key_a || !active.has_key || !active.key_is_a)
		{
			std::memcpy(active.key.data(), key.data(), active.key.size());
			active.has_key = true;
			active.key_is_a = key_a;
		}
		m_has_active_proven_uid = true;
	}

	void note_first_op_after_auth(bool is_read, u8 block)
	{
		if (!m_awaiting_first_op_after_auth)
		{
			return;
		}
		m_awaiting_first_op_after_auth = false;
		const u8 sector = block / 4;
		auto* entry = active_proven_entry();
		if (!entry || block >= 128)
		{
			return;
		}
		const u64 bit = sector_key_bit(sector, m_last_auth_key_a);
		if (is_read)
		{
			entry->read_first_mask |= bit;
		}
		else
		{
			entry->read_first_mask &= ~bit;
		}
	}

	bool has_card_protocol() const
	{
		return m_card != 0 && (m_active_protocol == C_PROTO_T0 || m_active_protocol == C_PROTO_T1);
	}

	bool is_cancelled()
	{
		std::lock_guard cancel_lock(m_cancel_mutex);
		return m_io_cancelled;
	}

	void reset_cancel_flag()
	{
		std::lock_guard cancel_lock(m_cancel_mutex);
		m_io_cancelled = false;
	}

	bool sleep_cancellable(std::chrono::milliseconds duration)
	{
		if (duration <= std::chrono::milliseconds::zero())
		{
			return !is_cancelled();
		}
		std::unique_lock cancel_lock(m_cancel_mutex);
		return !m_cancel_cv.wait_for(cancel_lock, duration, [this]() { return m_io_cancelled; });
	}

	bool wait_while_unavailable(pcsc_reader_state_t& state, std::chrono::milliseconds wait_budget, pcsc_long_t& out_ret)
	{
		const auto wait_deadline = std::chrono::steady_clock::now() + wait_budget;
		while ((state.dwEventState & C_STATE_UNAVAILABLE) != 0)
		{
			const auto rem = remaining_ms(wait_deadline);
			if (rem <= std::chrono::milliseconds::zero())
			{
				break;
			}
			m_blocking_status_wait.store(true, std::memory_order_release);
			const bool cancelled = is_cancelled();
			if (!cancelled)
			{
				state.dwCurrentState = state.dwEventState & ~C_STATE_CHANGED;
				out_ret = SCardGetStatusChange(m_context, static_cast<pcsc_dword_t>(rem.count()), &state, 1);
			}
			m_blocking_status_wait.store(false, std::memory_order_release);
			if (cancelled || out_ret == C_E_CANCELLED)
			{
				return false;
			}
			if (out_ret == C_E_TIMEOUT)
			{
				out_ret = C_SUCCESS;
				break;
			}
			if (out_ret != C_SUCCESS || (state.dwEventState & C_STATE_UNKNOWN) != 0)
			{
				break;
			}
		}
		return true;
	}

	bool wait_retry_step(std::chrono::steady_clock::time_point attempt_start, std::chrono::steady_clock::time_point deadline, std::chrono::milliseconds& backoff, std::chrono::milliseconds max_backoff)
	{
		const auto now = std::chrono::steady_clock::now();
		const auto rem = remaining_ms(deadline, now);
		if (rem <= std::chrono::milliseconds::zero() || is_cancelled())
		{
			return false;
		}
		if (now - attempt_start < retry_ipc_pace_threshold)
		{
			if (!sleep_cancellable(std::min(rem, backoff)))
			{
				return false;
			}
			backoff = std::min(backoff * 2, max_backoff);
		}
		return true;
	}

	bool ensure_context()
	{
		if (m_context != 0)
		{
			return true;
		}
		pcsc_context_t ctx = 0;
		if (!establish_pcsc_context(ctx))
		{
			return false;
		}
		std::lock_guard cancel_lock(m_cancel_mutex);
		m_context = ctx;
		return true;
	}

	void release_context()
	{
		pcsc_context_t ctx = 0;
		{
			std::lock_guard cancel_lock(m_cancel_mutex);
			ctx = std::exchange(m_context, 0);
		}
		if (ctx != 0)
		{
			SCardReleaseContext(ctx);
		}
		reset_config_state();
		m_ioctl_escape_supported = false;
		m_ioctl_escape_blocked = false;
		m_rf_switch_supported = false;
		m_rf_field_off.store(false, std::memory_order_release);
		m_rf_power_cycling = false;
		m_is_identiv = false;
		m_identiv_checked = false;
		m_last_transmit_ret = C_SUCCESS;
		invalidate_volatile_key_cache();
		m_unavailable_since.reset();
		clear_event_cache();
	}
};

void pcsc_card_info::clear() noexcept
{
	static_cast<pcsc_card_status&>(*this) = {};
	system_code = 0xFFFF;
	atqa = 0x0000;
	for (const auto member : card_info_vec_fields)
	{
		auto& vec = this->*member;
		if (!vec.empty())
		{
			std::memset(vec.data(), 0, vec.size());
			vec.clear();
		}
	}
}

namespace
{
	std::mutex s_claimed_readers_mutex;
	std::unordered_map<std::string, const void*> s_claimed_readers;
}

pcsc_driver::pcsc_driver()
	: m_impl(std::make_unique<impl>())
{
}

pcsc_driver::~pcsc_driver()
{
	close();
}

pcsc_driver::pcsc_driver(pcsc_driver&&) noexcept = default;

pcsc_driver& pcsc_driver::operator=(pcsc_driver&& other) noexcept
{
	if (this != &other)
	{
		close();
		m_impl = std::move(other.m_impl);
	}
	return *this;
}

std::vector<std::string> pcsc_driver::list_readers()
{
	std::vector<std::string> readers;

	pcsc_context_t ctx = 0;
	if (!establish_pcsc_context(ctx))
	{
		return readers;
	}

	pcsc_long_t dummy_ret = C_SUCCESS;
	scan_pcsc_readers(ctx, dummy_ret, [&](std::string_view name)
	{
		readers.emplace_back(name);
		return true;
	});

	SCardReleaseContext(ctx);
	return readers;
}

bool pcsc_driver::open(std::string_view reader_name)
{
	if (!m_impl)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);

	if (reader_name.empty() || reader_name == fake_reader_name)
	{
		close();
		return false;
	}

	if (m_impl->m_reader_name == reader_name && is_open() && (m_impl->m_context != 0 || m_impl->m_reader_disconnected))
	{
		return true;
	}

	// Release any prior reader claim by this instance before atomically claiming the new reader
	close();
	m_impl->reset_cancel_flag();

	{
		std::lock_guard claim_lock(s_claimed_readers_mutex);
		const auto [it, inserted] = s_claimed_readers.try_emplace(std::string(reader_name), m_impl.get());
		if (!inserted && it->second != m_impl.get())
		{
			nfc_log.error("PC/SC: Reader '%s' is already claimed; falling back to '%s'",
				reader_name, fake_reader_name);
			return false;
		}
	}

	m_impl->m_reader_name = reader_name;

	const auto enter_hotplug_wait = [&]()
	{
		disconnect_card(false);
		m_impl->release_context();
		m_impl->m_last_event_state = 0;
		m_impl->m_reader_disconnected = true;
		m_impl->m_last_reconnect_attempt = std::chrono::steady_clock::now();
		m_impl->m_is_open.store(true, std::memory_order_release);
		nfc_log.error("PC/SC: Reader '%s' is not connected; waiting for hotplug", reader_name);
		return true;
	};

	if (!m_impl->ensure_context())
	{
		return enter_hotplug_wait();
	}

	// Probe reader availability before attempting card/direct connection
	pcsc_reader_state_t probe_state{};
	probe_state.szReader = m_impl->m_reader_name.c_str();
	probe_state.dwCurrentState = C_STATE_UNAWARE;
	pcsc_long_t probe_ret = SCardGetStatusChange(m_impl->m_context, 0, &probe_state, 1);
	if (probe_ret == C_SUCCESS && (probe_state.dwEventState & (C_STATE_UNKNOWN | C_STATE_UNAVAILABLE)) == C_STATE_UNAVAILABLE)
	{
		// Wait briefly in case a transient DIRECT handle is tearing down; persistent UNAVAILABLE (incl. phantom slots) enters hotplug wait
		m_impl->wait_while_unavailable(probe_state, open_unavailable_wait, probe_ret);
	}
	if (probe_ret == C_E_CANCELLED || m_impl->is_cancelled())
	{
		close();
		return false;
	}
	if (probe_ret != C_SUCCESS || (probe_state.dwEventState & (C_STATE_UNKNOWN | C_STATE_UNAVAILABLE)) != 0)
	{
		if (probe_ret == C_SUCCESS || is_recoverable_comm_error(probe_ret))
		{
			return enter_hotplug_wait();
		}

		nfc_log.error("PC/SC: Failed to query reader '%s' (0x%08X)", reader_name, static_cast<u32>(probe_ret));
		close();
		return false;
	}

	m_impl->m_last_event_state = probe_state.dwEventState;
	const usz probe_atr_len = std::min<usz>({probe_state.cbAtr, sizeof(probe_state.rgbAtr), m_impl->m_last_event_atr.size()});
	if (probe_atr_len > 0)
	{
		std::memcpy(m_impl->m_last_event_atr.data(), probe_state.rgbAtr, probe_atr_len);
	}
	m_impl->m_last_event_atr_len = probe_atr_len;
	const bool card_present = (probe_state.dwEventState & C_STATE_PRESENT) != 0;

	// Try shared card connection if present, else direct connection for reader-level escape config
	if (!card_present || !connect_card_locked())
	{
		if (!m_impl->is_cancelled() && !m_impl->m_reader_disconnected)
		{
			connect_direct_locked(true);
		}
		if (m_impl->is_cancelled())
		{
			close();
			return false;
		}
		if (m_impl->m_reader_disconnected)
		{
			m_impl->m_is_open.store(true, std::memory_order_release);
			return true;
		}
	}

	m_impl->m_is_open.store(true, std::memory_order_release);
	configure_reader_if_needed();
	// Never retain an idle DIRECT handle after configuration: Windows SCardGetStatusChange
	// reports SCARD_STATE_UNAVAILABLE whenever a DIRECT handle is held on an empty reader.
	disconnect_direct_locked();

	if (card_present && !m_impl->m_reader_disconnected && m_impl->has_card_protocol())
	{
		// Preserve open()'s fresh SHARED handle across the first ensure_card_info_locked call
		m_impl->m_rf_on_fresh_handle = true;
	}

	if (m_impl->m_reader_disconnected)
	{
		return true;
	}
	if (m_impl->m_context == 0)
	{
		return enter_hotplug_wait();
	}

	nfc_log.success("PC/SC: Opened reader '%s'", reader_name);
	return true;
}

bool pcsc_driver::connect_direct_locked(bool retry_on_sharing)
{
	if (!m_impl || m_impl->m_reader_name.empty() || m_impl->m_reader_disconnected || !m_impl->ensure_context())
	{
		return false;
	}

	pcsc_dword_t proto = C_PROTO_UNDEFINED;
	pcsc_long_t ret = C_SUCCESS;
	const auto deadline = retry_on_sharing
		? (std::chrono::steady_clock::now() + direct_sharing_retry_budget)
		: std::chrono::steady_clock::time_point{};
	auto backoff = retry_backoff_init;
	while (true)
	{
		const auto attempt_start = std::chrono::steady_clock::now();
		ret = SCardConnect(
			m_impl->m_context,
			m_impl->m_reader_name.c_str(),
			C_SHARE_DIRECT,
			C_PROTO_UNDEFINED,
			&m_impl->m_card,
			&proto);
		if (ret == C_SUCCESS)
		{
			// Windows SCardConnect(DIRECT) may populate proto with the active T=0/T=1 card protocol when a card
			// is present; keep C_PROTO_UNDEFINED so this handle is always recognized and closed as DIRECT.
			m_impl->m_active_protocol = C_PROTO_UNDEFINED;
			return true;
		}
		if (!retry_on_sharing || ret != C_SHARING_VIOLATION || !m_impl->wait_retry_step(attempt_start, deadline, backoff, direct_sharing_backoff_max))
		{
			break;
		}
	}

	m_impl->m_card = 0;
	m_impl->m_active_protocol = C_PROTO_UNDEFINED;
	if (is_recoverable_comm_error(ret))
	{
		mark_reader_disconnected(ret);
	}
	return false;
}

void pcsc_driver::disconnect_handle_locked(disconnect_disposition disp)
{
	m_impl->set_shared_protocol(C_PROTO_UNDEFINED);
	m_impl->m_rf_on_fresh_handle = false;
	m_impl->m_pending_auth_reset = false;
	m_impl->m_reset_before_rf_off = false;
	m_impl->m_last_transmit_ret = C_SUCCESS;
	m_impl->invalidate_sector_read_cache();
	if (m_impl->m_card != 0)
	{
		pcsc_dword_t scard_disp = C_LEAVE_CARD;
		if (disp == disconnect_disposition::unpower_card)
		{
			m_impl->invalidate_volatile_key_cache();
			scard_disp = C_UNPOWER_CARD;
		}
		else if (disp == disconnect_disposition::reset_card)
		{
			// Warm reset resets the PICC link/Crypto1 state without wiping 3700F volatile RAM key slot 0x01
			scard_disp = C_RESET_CARD;
		}
		const pcsc_long_t ret = SCardDisconnect(m_impl->m_card, scard_disp);
		m_impl->m_card = 0;
		if (disp != disconnect_disposition::leave && ret != C_SUCCESS && ret != C_W_REMOVED_CARD && !m_impl->m_reader_disconnected)
		{
			if (is_recoverable_comm_error(ret))
			{
				mark_reader_disconnected(ret);
			}
			else
			{
				rf_power_cycle_locked();
			}
		}
	}
}

bool pcsc_driver::reconnect_card_locked(disconnect_disposition disp)
{
	const bool is_unpower = (disp == disconnect_disposition::unpower_card);
	m_impl->invalidate_sector_read_cache();
	if (is_unpower)
	{
		m_impl->invalidate_volatile_key_cache();
	}
	if (!m_impl->has_card_protocol())
	{
		return false;
	}

	// RESET_CARD clears link/session while keeping volatile RAM slot 0x01; UNPOWER_CARD physically clears Crypto1 auth
	pcsc_dword_t active = C_PROTO_UNDEFINED;
	const pcsc_long_t ret = SCardReconnect(
		m_impl->m_card,
		C_SHARE_SHARED,
		C_PROTO_T0 | C_PROTO_T1,
		is_unpower ? C_UNPOWER_CARD : C_RESET_CARD,
		&active);
	if (ret == C_SUCCESS && (active == C_PROTO_T0 || active == C_PROTO_T1))
	{
		m_impl->set_shared_protocol(active);
		m_impl->m_pending_auth_reset = false;
		m_impl->m_reset_before_rf_off = !is_unpower;
		return true;
	}

	if (is_recoverable_comm_error(ret))
	{
		mark_reader_disconnected(ret);
	}
	else if (is_unpower)
	{
		invalidate_card_cache();
		disconnect_handle_locked(disconnect_disposition::unpower_card);
	}
	else
	{
		disconnect_card(true);
	}
	return false;
}

bool pcsc_driver::reconnect_or_connect_locked()
{
	return reconnect_card_locked(disconnect_disposition::reset_card) ||
		(!m_impl->m_reader_disconnected && connect_card_locked());
}

void pcsc_driver::disconnect_direct_locked()
{
	if (m_impl && m_impl->m_card != 0 && m_impl->m_active_protocol == C_PROTO_UNDEFINED)
	{
		disconnect_handle_locked(disconnect_disposition::leave);
	}
}

bool pcsc_driver::is_identiv_locked()
{
	if (m_impl->m_identiv_checked)
	{
		return m_impl->m_is_identiv;
	}

	if (m_impl->m_reader_name.empty())
	{
		return false;
	}

	// Hardware capability probe (no vendor/PnP string matching): READER_GET_IFDTYPE (Escape 0x12, uTrust Manual §6.3.3.3)
	if (m_impl->m_card != 0)
	{
		static constexpr std::array<u8, 1> ifd_cmd{0x12};
		std::array<u8, 16> ifd_resp{};
		usz ifd_len = 0;
		if (send_escape_buf(ifd_cmd, ifd_resp, ifd_len) && ifd_len == 2)
		{
			const u16 pid = static_cast<u16>(ifd_resp[0] | (static_cast<u16>(ifd_resp[1]) << 8));
			const bool looks_like_raw_sw =
				(ifd_resp[0] >= 0x60 && ifd_resp[0] <= 0x6F &&
					(ifd_resp[1] == 0x00 || ifd_resp[1] == 0x81 || ifd_resp[1] == 0x82 || ifd_resp[1] == 0x86)) ||
				(ifd_resp[0] == 0x90 && ifd_resp[1] == 0x00);
			if (pid != 0x0000 && pid != 0xFFFF && !looks_like_raw_sw)
			{
				m_impl->m_is_identiv = true;
				m_impl->m_identiv_checked = true;
				return true;
			}
		}
	}

	if (m_impl->has_card_protocol())
	{
		m_impl->m_identiv_checked = true;
	}

	return false;
}

void pcsc_driver::configure_reader_if_needed()
{
	if (m_impl->m_reader_configured || m_impl->m_reader_name.empty())
	{
		return;
	}

	// Check if reader is Identiv uTrust / CLOUD 370x F / 470x F
	if (is_identiv_locked())
	{
		const bool is_shared = m_impl->has_card_protocol();
		if (is_shared)
		{
			if (m_impl->m_reader_config_attempted_shared)
			{
				return;
			}
			m_impl->m_reader_config_attempted_shared = true;
		}
		else
		{
			if (m_impl->m_reader_config_attempted_direct)
			{
				return;
			}
			m_impl->m_reader_config_attempted_direct = true;
		}

		// Enable FeliCa (212/424 kbps) polling alongside default Type A + Type B (uTrust Manual Section 6.3.4.4)
		// Bitmask 0x63 = Type A (0x01) | Type B (0x02) | FeliCa 212 (0x20) | FeliCa 424 (0x40)
		static constexpr std::array<u8, 3> cmd_set_type{0x95, 0xFF, 0x63};
		std::array<u8, 8> resp{};
		usz resp_len = 0;
		if (send_escape_buf(cmd_set_type, resp, resp_len))
		{
			m_impl->m_reader_configured = true;
		}
		else if (is_shared)
		{
#if defined(_WIN32)
			nfc_log.error("PC/SC: Failed to configure FeliCa polling for '%s' (Escape 0x95); ensure EscapeCommandEnable=1 if using Windows CCID driver",
				m_impl->m_reader_name);
#elif defined(__linux__)
			nfc_log.error("PC/SC: Failed to configure FeliCa polling for '%s' (Escape 0x95); ensure ifdDriverOptions includes 0x0001 in libccid Info.plist and restart pcscd",
				m_impl->m_reader_name);
#else
			nfc_log.error("PC/SC: Failed to configure FeliCa polling for '%s' (Escape 0x95); ensure CCID Escape commands are enabled in the driver",
				m_impl->m_reader_name);
#endif
		}
		if (!m_impl->m_ioctl_escape_blocked && m_impl->m_ioctl_escape_supported && is_open())
		{
			// Query CNTLESS_RF_SWITCH (Escape 0x96 FF -> 0x00=ON, 0x01=OFF) and recover prior RF-OFF state (uTrust §6.3.4.5)
			static constexpr std::array<u8, 2> cmd_rf_query{0x96, 0xFF};
			resp_len = 0;
			if (send_escape_ioctl_buf(cmd_rf_query, resp, resp_len) && resp_len >= 1 && resp[0] <= 0x01)
			{
				m_impl->m_rf_switch_supported = true;
				if (resp[0] == 0x01)
				{
					usz on_len = 0;
					if (send_escape_ioctl_buf(esc_rf_on, resp, on_len))
					{
						finish_rf_on_locked(rf_reconnect_default_wait);
					}
				}
				else
				{
					m_impl->m_rf_field_off.store(false, std::memory_order_release);
				}
			}
		}
	}
	else if (m_impl->has_card_protocol())
	{
		m_impl->m_reader_configured = true;
	}
}

void pcsc_driver::mark_reader_disconnected(s64 ret)
{
	if (!m_impl)
	{
		return;
	}

	std::lock_guard lock(m_impl->m_mutex);
	const bool was_disconnected = std::exchange(m_impl->m_reader_disconnected, true);
	m_impl->m_last_event_state = 0;
	disconnect_card(false);
	m_impl->release_context();

	if (!was_disconnected)
	{
		nfc_log.error("PC/SC: Reader '%s' disconnected (0x%08X); waiting for reconnect",
			m_impl->m_reader_name, static_cast<u32>(ret));
	}

	m_impl->m_last_reconnect_attempt = std::chrono::steady_clock::now();
}

void pcsc_driver::close()
{
	if (!m_impl)
	{
		return;
	}

	std::lock_guard lock(m_impl->m_mutex);
	// Restore contactless RF field before marking closed so SCardControl helpers remain allowed
	if (m_impl->m_rf_field_off.load(std::memory_order_acquire) && is_open())
	{
		set_rf_field_locked(true, false);
	}
	m_impl->m_is_open.store(false, std::memory_order_release);
	if (!m_impl->m_reader_name.empty())
	{
		std::lock_guard claim_lock(s_claimed_readers_mutex);
		const auto it = s_claimed_readers.find(m_impl->m_reader_name);
		if (it != s_claimed_readers.end() && it->second == m_impl.get())
		{
			s_claimed_readers.erase(it);
		}
	}
	if (m_impl->m_mifare_session_active || m_impl->m_pending_auth_reset)
	{
		invalidate_card_cache();
		disconnect_handle_locked(disconnect_disposition::unpower_card);
	}
	else
	{
		disconnect_card(false);
	}
	m_impl->invalidate_proven_key_state();
	m_impl->m_info_scratch.clear();
	m_impl->m_rf_off_since.reset();
	m_impl->m_reader_disconnected = false;
	m_impl->m_last_reconnect_attempt = {};
	m_impl->m_last_event_state = 0;
	m_impl->release_context();
	m_impl->m_reader_name.clear();
}

void pcsc_driver::cancel_io()
{
	if (!m_impl)
	{
		return;
	}

	std::lock_guard cancel_lock(m_impl->m_cancel_mutex);
	m_impl->m_io_cancelled = true;
	m_impl->m_cancel_cv.notify_all();
	if (m_impl->m_context != 0 && m_impl->m_blocking_status_wait.load(std::memory_order_acquire))
	{
		SCardCancel(m_impl->m_context);
	}
}

bool pcsc_driver::is_open() const
{
	return m_impl && m_impl->m_is_open.load(std::memory_order_acquire);
}

bool pcsc_driver::is_card_present()
{
	if (!m_impl)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!is_open() || m_impl->m_reader_name.empty())
	{
		return false;
	}

	pcsc_reader_state_t state{};
	state.szReader = m_impl->m_reader_name.c_str();
	state.dwCurrentState = C_STATE_UNAWARE;
	pcsc_long_t ret = C_SUCCESS;

	if (m_impl->m_reader_disconnected)
	{
		const auto now = std::chrono::steady_clock::now();
		if (now - m_impl->m_last_reconnect_attempt < reconnect_throttle_interval)
		{
			return false;
		}
		m_impl->m_last_reconnect_attempt = now;

		if (!m_impl->ensure_context())
		{
			return false;
		}

		ret = SCardGetStatusChange(m_impl->m_context, 0, &state, 1);
		if (ret != C_SUCCESS || (state.dwEventState & (C_STATE_UNKNOWN | C_STATE_UNAVAILABLE)) != 0)
		{
			m_impl->release_context();
			return false;
		}

		m_impl->m_reader_disconnected = false;
		m_impl->m_unavailable_since.reset();
		m_impl->reset_config_state();
		nfc_log.success("PC/SC: Reconnected to reader '%s'", m_impl->m_reader_name);
	}
	else
	{
		if (!m_impl->ensure_context())
		{
			mark_reader_disconnected(static_cast<s64>(C_E_NO_SERVICE));
			return false;
		}

		ret = SCardGetStatusChange(m_impl->m_context, 0, &state, 1);
	}

	const auto reset_stale_card = [&]()
	{
		if (m_impl->m_active_protocol != C_PROTO_UNDEFINED)
		{
			disconnect_card(false);
		}
		else
		{
			invalidate_card_cache();
		}
	};

	if (ret == C_SUCCESS)
	{
		if ((state.dwEventState & C_STATE_UNAVAILABLE) != 0)
		{
			// Windows reports SCARD_STATE_UNAVAILABLE transiently during DIRECT / UNPOWER teardown
			// on a listed reader, or persistently if a reader disappears leaving a zombie OS interface.
			const auto now = std::chrono::steady_clock::now();
			pcsc_long_t list_ret = C_SUCCESS;
			bool reader_listed = false;
			scan_pcsc_readers(m_impl->m_context, list_ret, [&](std::string_view name)
			{
				if (name == m_impl->m_reader_name)
				{
					reader_listed = true;
					return false;
				}
				return true;
			});
			if (reader_listed && !m_impl->m_unavailable_since && m_impl->m_card == 0 &&
				!m_impl->wait_while_unavailable(state, transient_unavailable_wait, ret))
			{
				return false;
			}
			if (ret == C_SUCCESS && (state.dwEventState & C_STATE_UNAVAILABLE) != 0)
			{
				if (!reader_listed ||
					(m_impl->m_unavailable_since && now - *m_impl->m_unavailable_since >= unavailable_grace_period))
				{
					const s64 disc_err = (list_ret != C_SUCCESS && is_recoverable_comm_error(list_ret))
						? static_cast<s64>(list_ret)
						: static_cast<s64>(C_E_READER_UNAVAILABLE);
					mark_reader_disconnected(disc_err);
				}
				else
				{
					if (!m_impl->m_unavailable_since)
					{
						m_impl->m_unavailable_since = now;
					}
					reset_stale_card();
				}
				return false;
			}
		}
	}

	if (ret == C_SUCCESS)
	{
		if ((state.dwEventState & C_STATE_UNKNOWN) != 0)
		{
			mark_reader_disconnected(static_cast<s64>(C_E_READER_UNAVAILABLE));
			return false;
		}
		m_impl->m_unavailable_since.reset();

		m_impl->m_last_event_state = state.dwEventState;
		const usz atr_len = std::min<usz>({state.cbAtr, sizeof(state.rgbAtr), m_impl->m_last_event_atr.size()});
		if (m_impl->m_last_event_atr_len > atr_len)
		{
			std::memset(m_impl->m_last_event_atr.data() + atr_len, 0, m_impl->m_last_event_atr_len - atr_len);
		}
		if (atr_len > 0)
		{
			std::memcpy(m_impl->m_last_event_atr.data(), state.rgbAtr, atr_len);
		}
		m_impl->m_last_event_atr_len = atr_len;

		const bool present = (state.dwEventState & C_STATE_PRESENT) != 0;
		if (!present)
		{
			reset_stale_card();

			if (!m_impl->m_reader_configured && !m_impl->m_reader_config_attempted_direct && m_impl->m_card == 0)
			{
				if (connect_direct_locked())
				{
					configure_reader_if_needed();
					// Never retain an idle DIRECT handle across status polls
					disconnect_direct_locked();
				}
				if (m_impl->m_reader_disconnected)
				{
					return false;
				}
				m_impl->m_reader_config_attempted_direct = true;
			}
		}
		else if (m_impl->m_card_info_cached)
		{
			// Invalidate cached card info immediately if the OS event counter or ATR indicates a quick card swap
			const bool counter_changed = (m_impl->m_cached_event_state & 0xFFFF0000u) != 0 &&
				(state.dwEventState & 0xFFFF0000u) != (m_impl->m_cached_event_state & 0xFFFF0000u);
			const bool atr_changed = m_impl->atr_changed_from_cached(
				std::span<const u8>(m_impl->m_last_event_atr.data(), m_impl->m_last_event_atr_len));
			if (counter_changed || atr_changed)
			{
				disconnect_card(false);
			}
		}
		return present;
	}

	// Reader may have been unplugged or USB communication disrupted
	m_impl->m_last_event_state = 0;
	disconnect_card(false);

	if (is_recoverable_comm_error(ret))
	{
		mark_reader_disconnected(ret);
	}

	return false;
}

pcsc_driver::live_handle_status pcsc_driver::probe_live_card_handle_locked(u8* out_atr, usz* out_atr_len)
{
	if (out_atr_len)
	{
		*out_atr_len = 0;
	}
	if (!m_impl || !m_impl->has_card_protocol())
	{
		return live_handle_status::swapped_or_absent;
	}

	std::array<char, 128> rname{};
	pcsc_dword_t rlen = static_cast<pcsc_dword_t>(rname.size());
	pcsc_dword_t state = 0;
	pcsc_dword_t proto = 0;
	std::array<u8, 36> atr{};
	pcsc_dword_t atrlen = static_cast<pcsc_dword_t>(atr.size());
	const pcsc_long_t status_ret = SCardStatus(m_impl->m_card, rname.data(), &rlen, &state, &proto, atr.data(), &atrlen);
#if defined(_WIN32)
	const bool status_absent = (state == 0 || state == C_STATUS_ABSENT);
#else
	// pcsc-lite reports SCardStatus state as a bitmask (SCARD_UNKNOWN=0x01, SCARD_ABSENT=0x02)
	const bool status_absent = (state <= 0x0001 || (state & C_STATUS_ABSENT) != 0);
#endif
	if (status_ret == C_SUCCESS && !status_absent)
	{
		const usz safe_atrlen = std::min<usz>(atrlen, atr.size());
		if (!m_impl->atr_changed_from_cached(std::span<const u8>(atr.data(), safe_atrlen)))
		{
			if (proto == C_PROTO_T0 || proto == C_PROTO_T1)
			{
				m_impl->m_active_protocol = proto;
			}
			if (out_atr && out_atr_len && safe_atrlen > 0)
			{
				std::memcpy(out_atr, atr.data(), safe_atrlen);
				*out_atr_len = safe_atrlen;
			}
			return live_handle_status::alive;
		}
	}

	if (status_ret == C_W_UNPOWERED_CARD)
	{
		m_impl->invalidate_volatile_key_cache();
	}
	m_impl->m_last_event_state = 0;
	disconnect_card(false);
	if (status_ret != C_SUCCESS && is_recoverable_comm_error(status_ret))
	{
		mark_reader_disconnected(status_ret);
		return live_handle_status::reader_disconnected;
	}
	return live_handle_status::swapped_or_absent;
}

bool pcsc_driver::connect_card_locked(u8* out_atr, usz* out_atr_len, bool* out_status_queried)
{
	if (out_atr_len)
	{
		*out_atr_len = 0;
	}
	if (out_status_queried)
	{
		*out_status_queried = false;
	}
	if (!m_impl || m_impl->m_reader_name.empty() || m_impl->m_reader_disconnected || !m_impl->ensure_context())
	{
		return false;
	}

	// If already connected with active protocol T0 or T1, verify it's still alive via a single SCardStatus call
	if (m_impl->has_card_protocol())
	{
		const live_handle_status live = probe_live_card_handle_locked(out_atr, out_atr_len);
		if (live == live_handle_status::alive)
		{
			if (out_status_queried)
			{
				*out_status_queried = true;
			}
			return true;
		}
		if (live == live_handle_status::reader_disconnected)
		{
			return false;
		}
	}

	// If connected in direct mode, disconnect before connecting to card protocol
	disconnect_direct_locked();

	const auto finish_connect = [&](pcsc_dword_t active_proto) -> bool
	{
		m_impl->set_shared_protocol(active_proto);
		return true;
	};
	const auto fail_connect = [&](pcsc_long_t err_ret) -> bool
	{
		m_impl->m_card = 0;
		m_impl->set_shared_protocol(C_PROTO_UNDEFINED);
		if (is_recoverable_comm_error(err_ret))
		{
			mark_reader_disconnected(err_ret);
		}
		return false;
	};

	const auto try_connect_shared = [&](pcsc_dword_t& out_active, pcsc_long_t& out_ret) -> bool
	{
		const auto deadline = std::chrono::steady_clock::now() + direct_sharing_retry_budget;
		auto backoff = retry_backoff_init;
		while (true)
		{
			const auto attempt_start = std::chrono::steady_clock::now();
			out_active = C_PROTO_UNDEFINED;
			out_ret = SCardConnect(
				m_impl->m_context,
				m_impl->m_reader_name.c_str(),
				C_SHARE_SHARED,
				C_PROTO_T0 | C_PROTO_T1,
				&m_impl->m_card,
				&out_active);
			if (out_ret == C_SUCCESS)
			{
				return true;
			}
			if (out_ret != C_SHARING_VIOLATION || !m_impl->wait_retry_step(attempt_start, deadline, backoff, direct_sharing_backoff_max))
			{
				return false;
			}
		}
	};

	pcsc_dword_t active = C_PROTO_UNDEFINED;
	pcsc_long_t ret = C_SUCCESS;
	if (try_connect_shared(active, ret))
	{
		return finish_connect(active);
	}

	// Last-resort forced RF power cycle when a wedged card fails to negotiate/respond during SCardConnect
	if (!m_impl->m_rf_field_off.load(std::memory_order_acquire) && !m_impl->m_rf_power_cycling &&
		(ret == C_W_UNRESPONSIVE_CARD || ret == C_W_RESET_CARD || ret == C_E_NOT_TRANSACTED) &&
		is_card_present() && rf_power_cycle_locked())
	{
		if (m_impl->has_card_protocol())
		{
			return finish_connect(m_impl->m_active_protocol);
		}
		if (try_connect_shared(active, ret))
		{
			return finish_connect(active);
		}
		return fail_connect(ret);
	}

	return fail_connect(ret);
}

void pcsc_driver::disconnect_card(bool reset)
{
	if (!m_impl)
	{
		return;
	}

	std::lock_guard lock(m_impl->m_mutex);
	invalidate_card_cache();
	const auto disp = reset
		? disconnect_disposition::reset_card
		: (m_impl->m_pending_auth_reset ? disconnect_disposition::unpower_card : disconnect_disposition::leave);
	disconnect_handle_locked(disp);
}

void pcsc_driver::release_target(bool reset_auth)
{
	if (!m_impl)
	{
		return;
	}

	std::lock_guard lock(m_impl->m_mutex);
	m_impl->invalidate_sector_read_cache();
	m_impl->m_awaiting_first_op_after_auth = false;
	if (m_impl->m_card == 0)
	{
		m_impl->m_mifare_session_active = false;
		m_impl->m_pending_auth_reset = false;
		return;
	}

	if (reset_auth)
	{
		// Defer hardware Crypto1 unpower until a non-RF-off card command actually executes:
		// when RF OFF (0x96 00) follows InRelease, physical RF power-off already clears PICC Crypto1,
		// avoids a redundant SCardReconnect, and avoids triggering 3700F slot 0x01 clearing (SW 6984).
		m_impl->m_mifare_session_active = false;
		m_impl->m_pending_auth_reset = true;
	}
}

void pcsc_driver::invalidate_card_cache()
{
	if (!m_impl)
	{
		return;
	}

	std::lock_guard lock(m_impl->m_mutex);
	m_impl->invalidate_sector_read_cache();
	m_impl->m_felica_lite_auth_locked = false;
	m_impl->m_card_info_cached = false;
	m_impl->m_cached_card_info.clear();
	m_impl->m_info_scratch.clear();
	m_impl->clear_event_cache();
}

pcsc_card_status pcsc_driver::get_card_status(bool verify_presence)
{
	if (!m_impl)
	{
		return {};
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!is_open() || !ensure_card_info_locked(verify_presence))
	{
		return {};
	}
	return m_impl->m_cached_card_info.status_snapshot();
}

bool pcsc_driver::get_card_info(pcsc_card_info& out_info, bool require_felica_pmm)
{
	if (!m_impl)
	{
		out_info.clear();
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!is_open() || !ensure_card_info_locked(true, require_felica_pmm))
	{
		out_info.clear();
		return false;
	}

	pcsc_card_info& src = m_impl->m_cached_card_info;
	if (require_felica_pmm && src.is_felica && src.pmm.empty())
	{
		populate_felica_pmm_locked(src, !is_identiv_locked());
	}
	out_info.copy_status(src.status_snapshot());
	out_info.system_code = src.system_code;
	out_info.atqa = src.atqa;
	for (const auto member : card_info_vec_fields)
	{
		auto& dst = out_info.*member;
		const auto& svec = src.*member;
		if (dst.size() > svec.size())
		{
			std::memset(dst.data() + svec.size(), 0, dst.size() - svec.size());
		}
		dst.assign(svec.begin(), svec.end());
	}
	return true;
}

bool pcsc_driver::check_mifare_auth_uid(std::span<const u8> auth_uid) const
{
	if (!m_impl)
	{
		return true;
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!m_impl->m_card_info_cached || m_impl->m_cached_card_info.uid.size() < 4)
	{
		return true;
	}

	if (auth_uid.size() != 4)
	{
		return false;
	}

	const auto& uid = m_impl->m_cached_card_info.uid;
	const usz uid_off = (uid.size() >= 7) ? 3u : 0u;
	return std::memcmp(auth_uid.data(), uid.data() + uid_off, 4) == 0;
}

bool pcsc_driver::populate_felica_pmm_locked(pcsc_card_info& info, bool allow_le_retry)
{
	// Pseudo-APDU PAPDU_FELICA_REQC (FF 40 00 00 04 FF FF 01 00, uTrust §6.2.13)
	std::array<u8, 10> reqc_apdu = {0xFF, 0x40, 0x00, 0x00, 0x04, 0xFF, 0xFF, 0x01, 0x00, 0x00};
	std::array<u8, 32> reqc_resp{};
	usz reqc_len = 0;
	const u16 reqc_sw = transmit_apdu_le_retry_locked(reqc_apdu, 9, reqc_resp, reqc_len, allow_le_retry);
	if (reqc_sw == 0x9000 && reqc_len >= 18)
	{
		info.uid.assign(reqc_resp.begin(), reqc_resp.begin() + 8);
		info.pmm.assign(reqc_resp.begin() + 8, reqc_resp.begin() + 16);
		if (reqc_len >= 20)
		{
			info.system_code = static_cast<u16>((reqc_resp[16] << 8) | reqc_resp[17]);
		}
		return true;
	}
	return false;
}

bool pcsc_driver::ensure_card_info_locked(bool verify_presence, bool require_felica_pmm)
{
	if (!m_impl || m_impl->is_cancelled())
	{
		return false;
	}

	// Fast path for active data exchanges immediately following InListPassiveTarget / InAutoPoll:
	// avoids redundant SCardGetStatusChange/SCardStatus IPC stalls while a new card settles in OS PC/SC.
	if (!verify_presence && !m_impl->m_reader_disconnected &&
		m_impl->has_card_protocol() && m_impl->m_card_info_cached && m_impl->m_cached_card_info.present)
	{
		return true;
	}

	const impl::scoped_auth_reset_suppressor suppress_flush(m_impl->m_suppress_auth_reset_flush);
	const bool fresh_rf_handle = std::exchange(m_impl->m_rf_on_fresh_handle, false);

	std::array<u8, 36> atr_buf{};
	usz atr_len = 0;
	bool status_queried = false;
	bool skip_cold_status = false;

	if (fresh_rf_handle && !m_impl->m_reader_disconnected && m_impl->has_card_protocol() &&
		!m_impl->m_card_info_cached && is_identiv_locked())
	{
		// Skip SCardGetStatusChange(0) + SCardStatus after open()/SCardReconnect(SHARED) and query Escape 0xDA directly,
		// falling back to SCardStatus below only for T=CL / Type B ATR parsing or empty UID.
		skip_cold_status = true;
		status_queried = true;
		if (m_impl->m_last_event_atr_len > 0)
		{
			atr_len = std::min(m_impl->m_last_event_atr_len, atr_buf.size());
			std::memcpy(atr_buf.data(), m_impl->m_last_event_atr.data(), atr_len);
		}
	}

	if (!skip_cold_status)
	{
		// Single-roundtrip SCardStatus presence check on active SHARED handles when no OS event counter
		// is cached yet (e.g., second 4A poll immediately following RF-ON 0xDA bypass, or non-Windows PC/SC).
		if (!m_impl->m_reader_disconnected && m_impl->has_card_protocol() &&
			m_impl->m_card_info_cached && m_impl->m_cached_card_info.present &&
			(m_impl->m_cached_event_state & 0xFFFF0000u) == 0)
		{
			const live_handle_status live = probe_live_card_handle_locked(atr_buf.data(), &atr_len);
			if (live == live_handle_status::reader_disconnected)
			{
				return false;
			}
			if (live == live_handle_status::alive)
			{
				if (m_impl->m_cached_card_info.atr.empty() && atr_len > 0)
				{
					m_impl->m_cached_card_info.atr.assign(atr_buf.begin(), atr_buf.begin() + atr_len);
				}
				return true;
			}
		}

		if (!is_card_present())
		{
			disconnect_card(false);
			return false;
		}

		if (m_impl->m_card_info_cached && m_impl->m_cached_card_info.present && m_impl->has_card_protocol())
		{
			const bool event_counter_unchanged =
				(m_impl->m_last_event_state & 0xFFFF0000u) != 0 &&
				(m_impl->m_last_event_state & 0xFFFF0000u) == (m_impl->m_cached_event_state & 0xFFFF0000u);
			if (event_counter_unchanged)
			{
				return true;
			}
		}

		if (!connect_card_locked(atr_buf.data(), &atr_len, &status_queried))
		{
			return false;
		}
	}

	m_impl->m_info_scratch.clear();
	pcsc_card_info& info = m_impl->m_info_scratch;
	info.present = true;
	const auto scrub_and_fail_info = [&]() -> bool
	{
		info.clear();
		return false;
	};

	// If reader configuration previously failed in direct mode (e.g. SCardControl blocked by OS driver),
	// retry now in card mode where PAPDU_ESCAPE_CMD (FF CC 00 00 ...) can succeed via SCardTransmit
	if (!m_impl->m_reader_configured)
	{
		configure_reader_if_needed();
	}

	// Query Card ATR (reuses live SCardStatus query when already performed above)
	if (!status_queried)
	{
		std::array<char, 128> reader_buf{};
		pcsc_dword_t rlen = static_cast<pcsc_dword_t>(reader_buf.size());
		pcsc_dword_t state = 0;
		pcsc_dword_t proto = 0;
		pcsc_dword_t raw_atr_len = static_cast<pcsc_dword_t>(atr_buf.size());

		if (SCardStatus(m_impl->m_card, reader_buf.data(), &rlen, &state, &proto, atr_buf.data(), &raw_atr_len) == C_SUCCESS && raw_atr_len > 0)
		{
			atr_len = std::min<usz>(raw_atr_len, atr_buf.size());
		}
	}
	if (atr_len > 0)
	{
		info.atr.assign(atr_buf.begin(), atr_buf.begin() + atr_len);
	}

	bool is_type_a = true;
	const bool is_utrust = is_identiv_locked();

	if (is_utrust)
	{
		const auto apply_card_arch = [&](u8 arch)
		{
			if (arch == 0x00)
			{
				info.is_mifare = true;
			}
			else if (arch == 0x01 || arch == 0x02)
			{
				info.is_iso14443_4 = true;
			}
		};

		// Query Escape 0xDA FIRST: returns UID + Tech + Arch + SAK in 1 roundtrip (uTrust §6.3.4.12)
		static constexpr std::array<u8, 1> details_in = {0xDA};
		std::array<u8, 64> details_out{};
		usz details_len = 0;
		const bool got_details = send_escape_buf(details_in, details_out, details_len);

		if (got_details && details_len >= 3)
		{
			const u8 card_tech = details_out[0];
			const u8 card_arch = details_out[1];
			const u8 uid_len = details_out[2];
			const auto assign_details_uid = [&]()
			{
				if (uid_len >= 4 && uid_len <= 10 && details_len >= usz{3} + uid_len)
				{
					info.uid.assign(details_out.begin() + 3, details_out.begin() + 3 + uid_len);
				}
			};

			// Byte 0: 0x00=Type A, 0x01=Type B, 0x04=FeliCa 212, 0x08=FeliCa 424
			// Byte 1: 0x00=Memory card, 0x01=T-CL card, 0x02=Dual interface, 0x43=FeliCa
			if (card_tech == 0x04 || card_tech == 0x08 || card_arch == 0x43)
			{
				info.is_felica = true;
				info.felica_speed = (card_tech == 0x08) ? 2 : 1;
				if (uid_len == 8)
				{
					assign_details_uid();
				}
			}
			else if (card_tech == 0x00) // Type A
			{
				apply_card_arch(card_arch);
				assign_details_uid();

				if (details_len >= 20)
				{
					info.sak = details_out[19];
					info.sak_valid = true;
				}
			}
			else if (card_tech == 0x01) // Type B
			{
				is_type_a = false;
				info.is_type_b = true;
				apply_card_arch(card_arch);
				assign_details_uid();
			}
		}
		else if (!m_impl->m_reader_disconnected)
		{
			// Fallback: CNTLESS_GET_CARD_INFO Escape 0x11 (Byte0 == 0x01 indicates card present, uTrust §6.3.4.1)
			static constexpr std::array<u8, 1> info_in = {0x11};
			std::array<u8, 16> info_out{};
			usz info_len = 0;
			if (send_escape_buf(info_in, info_out, info_len) && info_len >= 3 && info_out[0] == 0x01)
			{
				const u8 card_type_info = info_out[2];
				const u8 lower = card_type_info & 0x0F;
				is_type_a = (lower == 0x00);
				if (lower == 0x01)
				{
					info.is_type_b = true;
				}
				apply_card_arch((card_type_info >> 4) & 0x0F);
			}

			if (m_impl->m_reader_disconnected || m_impl->m_card == 0)
			{
				return scrub_and_fail_info();
			}
		}
		else
		{
			return scrub_and_fail_info();
		}
	}

	if (skip_cold_status && (info.uid.empty() || (!info.is_mifare && !info.is_felica) || info.is_iso14443_4 || info.is_type_b))
	{
		if (probe_live_card_handle_locked(atr_buf.data(), &atr_len) != live_handle_status::alive)
		{
			return scrub_and_fail_info();
		}
		if (atr_len > 0)
		{
			info.atr.assign(atr_buf.begin(), atr_buf.begin() + atr_len);
		}
	}

	// Query UID using PAPDU_GET_UID (FF CA 00 00 00) if not already obtained from Identiv Escape 0xDA
	if (info.uid.empty())
	{
		std::array<u8, 5> get_uid_apdu = {0xFF, 0xCA, 0x00, 0x00, 0x00};
		std::array<u8, 32> uid_resp{};
		usz uid_len = 0;
		const u16 last_sw = transmit_apdu_le_retry_locked(get_uid_apdu, 5, uid_resp, uid_len, false);
		if (last_sw == 0x9000)
		{
			info.uid.assign(uid_resp.begin(), uid_resp.begin() + (uid_len - 2));
		}
		else if (last_sw == 0x6700)
		{
			// Fallback for readers rejecting Le=0x00 with SW 67 00 (Wrong length)
			for (u8 try_le : {u8{0x04}, u8{0x07}, u8{0x08}, u8{0x0A}})
			{
				get_uid_apdu[4] = try_le;
				if (transmit_apdu_buf(get_uid_apdu, uid_resp, uid_len) && uid_len >= 2 && extract_sw({uid_resp.data(), uid_len}) == 0x9000)
				{
					info.uid.assign(uid_resp.begin(), uid_resp.begin() + (uid_len - 2));
					break;
				}
			}
		}
	}

	// Parse ATR if technology is not yet definitively determined
	bool is_pcsc_storage = false;
	if (!info.atr.empty() && !info.is_felica)
	{
		// Contactless Storage Token ATR (PC/SC Part 3 Section 3.1.3.2.3 / uTrust Manual Section 5.3.3.1)
		// Standard ATR format: 3B 8x 80 01 [Historical Bytes...] [TCK]
		// Storage tokens contain COMPACT-TLV with tag 0x4F (AID) and PC/SC RID A0 00 00 03 06
		if (is_pcsc_contactless_atr(info.atr))
		{
			constexpr std::array<u8, 5> pcsc_rid = {0xA0, 0x00, 0x00, 0x03, 0x06};
			for (usz i = 4; i + pcsc_rid.size() + 3 <= info.atr.size(); ++i)
			{
				if (std::memcmp(&info.atr[i], pcsc_rid.data(), pcsc_rid.size()) != 0)
				{
					continue;
				}

				is_pcsc_storage = true;
				const u8 standard = info.atr[i + pcsc_rid.size()];
				if (standard == 0x11) // FeliCa standard (PC/SC Part 3 Section 3.1.3.2.3)
				{
					info.is_felica = true;
				}
				else if (standard >= 0x04 && standard <= 0x09) // ISO 14443 Type B standard (PC/SC Part 3 Supplemental Table 2)
				{
					is_type_a = false;
					info.is_type_b = true;
				}
				else if (standard >= 0x01 && standard <= 0x03) // ISO 14443 Type A standard (Parts 1, 2, 3)
				{
					is_type_a = true;
				}

				const usz nn_offset = i + pcsc_rid.size() + 1;
				if (nn_offset + 1 >= info.atr.size())
				{
					break;
				}

				const u16 card_name = static_cast<u16>((info.atr[nn_offset] << 8) | info.atr[nn_offset + 1]);

				switch (card_name)
				{
				case 0x0001: // MIFARE Classic 1K
					info.is_mifare = true;
					info.sak = 0x08;
					info.atqa = deduce_mifare_atqa_from_sak(0x08);
					info.sak_valid = true;
					break;
				case 0x0002: // MIFARE Classic 4K
					info.is_mifare = true;
					info.sak = 0x18;
					info.atqa = deduce_mifare_atqa_from_sak(0x18);
					info.sak_valid = true;
					break;
				case 0x0003: // MIFARE Ultralight
				case 0x003A: // MIFARE Ultralight C (PC/SC Part 3 Section 3.1.3.2.3)
					info.is_mifare = true;
					info.sak = 0x00;
					info.atqa = deduce_mifare_atqa_from_sak(0x00);
					info.sak_valid = true;
					break;
				case 0x0026: // MIFARE Mini
					info.is_mifare = true;
					info.sak = 0x09;
					info.atqa = deduce_mifare_atqa_from_sak(0x09);
					info.sak_valid = true;
					break;
				case 0x003B: // FeliCa
					info.is_felica = true;
					break;
				default:
					if (!info.is_felica && is_type_a)
					{
						info.is_mifare = true;
					}
					break;
				}
				break; // Only process the first RID match
			}
		}
	}

	if (is_pcsc_storage)
	{
		// Storage tokens (MIFARE Classic, Ultralight, FeliCa) are not ISO 14443-4 T=CL cards
		info.is_iso14443_4 = false;
	}
	else if (!info.is_mifare && !info.is_felica)
	{
		if (info.sak_valid && !info.is_type_b)
		{
			if ((info.sak & 0x20) != 0)
			{
				info.is_iso14443_4 = true;
			}
			// MIFARE Ultralight (0x00 w/ 7B UID), Mini (0x09), Classic 4K/dual (0x18/0x38), or 1K/compat/dual ((sak & 0x08) != 0)
			if ((info.sak == 0x00 && info.uid.size() == 7) ||
				info.sak == 0x09 || info.sak == 0x18 || info.sak == 0x38 || (info.sak & 0x08) != 0)
			{
				info.is_mifare = true;
				info.atqa = deduce_mifare_atqa_from_sak(info.sak);
			}
		}
		else if (!info.atr.empty())
		{
			// Non-storage card ATR (no PC/SC storage RID A0 00 00 03 06).
			// Per PC/SC Part 3 Section 3.1.3.2 and uTrust Manual Section 5.3.3.2,
			// an activated non-storage card with T=1 / ATS mapping is an ISO 14443-4 T=CL card.
			info.is_iso14443_4 = true;
			if (is_type_a)
			{
				info.sak = 0x20;
				info.sak_valid = true;
			}
			else
			{
				info.sak_valid = false;
			}
		}

		// Populate ISO/IEC 14443-3 ATQA for pure Type A T=CL cards (SAK 0x20) regardless of whether SAK came from 0xDA or ATR fallback
		if (info.is_iso14443_4 && !info.is_mifare && !info.is_type_b && is_type_a && info.atqa == 0x0000)
		{
			info.atqa = (info.uid.size() == 7) ? 0x0344 : (info.uid.size() == 10) ? 0x0384 : 0x0304;
		}
	}

	// Ensure ATQA and SAK are properly populated for MIFARE cards
	if (info.is_mifare)
	{
		if (!info.sak_valid)
		{
			info.sak = (info.uid.size() == 7) ? 0x00 : 0x08;
			info.sak_valid = true;
			info.atqa = deduce_mifare_atqa_from_sak(info.sak);
		}
		else if (info.atqa == 0x0000)
		{
			info.atqa = deduce_mifare_atqa_from_sak(info.sak);
		}

		// Ensure ISO 14443-3 double-size 7-byte UID bit (bit 6 -> 0x0044 / 0x0042) per MF1S50YYX Table 11
		if (info.uid.size() == 7 && info.atqa != 0)
		{
			info.atqa |= 0x0040;
		}
	}

	// If 8-byte UID is present and not explicitly MIFARE or Type B, treat as FeliCa NFCID2
	if (info.uid.size() == 8 && !info.is_mifare && !info.is_type_b)
	{
		info.is_felica = true;
	}

	// Retrieve Historical Bytes / ATS for ISO 14443-4 T=CL cards
	if (info.is_iso14443_4)
	{
		// Method 1: uTrust Escape 0x93 (CNTLESS_GET_ATS_ATQB) - uTrust Manual Section 6.3.4.2
		// Returns full ATS for Type A T=CL cards; preserve raw ATS and extract historical bytes
		if (is_utrust && is_type_a)
		{
			const auto try_escape_93 = [&]() -> bool
			{
				static constexpr std::array<u8, 1> ats_in = {0x93};
				std::array<u8, 128> ats_out{};
				usz ats_len = 0;
				if (!send_escape_buf(ats_in, ats_out, ats_len) || ats_len < 1 || ats_out[0] < 1 || ats_out[0] > ats_len)
				{
					return false;
				}

				const usz max_ats_len = static_cast<usz>(ats_out[0]);
				info.ats.assign(ats_out.begin(), ats_out.begin() + max_ats_len);

				if (max_ats_len >= 2)
				{
					const u8 t0 = ats_out[1];
					usz hb_offset = 2;
					if (t0 & 0x10)
					{
						hb_offset++; // TA(1) present
					}
					if (t0 & 0x20)
					{
						hb_offset++; // TB(1) present
					}
					if (t0 & 0x40)
					{
						hb_offset++; // TC(1) present
					}
					if (hb_offset < max_ats_len)
					{
						info.historical_bytes.assign(ats_out.begin() + hb_offset, ats_out.begin() + max_ats_len);
					}
				}
				return true;
			};

			// Recover via card reset if a prior session left a dual-interface card in MIFARE Part 3 mode
			if (!try_escape_93())
			{
				reconnect_or_connect_locked();
				if (m_impl->has_card_protocol())
				{
					try_escape_93();
				}
			}
		}

		// Method 2: Parse directly from ATR (uTrust Manual Section 5.3.3.2 / PC/SC Part 3 Section 3.1.3.2.3)
		if (info.historical_bytes.empty() && is_pcsc_contactless_atr(info.atr))
		{
			const u8 num_hb = info.atr[1] & 0x0F;
			if (num_hb > 0 && info.atr.size() >= usz{4} + num_hb)
			{
				info.historical_bytes.assign(info.atr.begin() + 4, info.atr.begin() + 4 + num_hb);
			}
		}
	}

	// Query FeliCa PMm / System Code immediately only when UID is still missing or caller explicitly requested PMm
	if (info.is_felica && (info.uid.empty() || (require_felica_pmm && info.pmm.empty())))
	{
		populate_felica_pmm_locked(info, !is_utrust);
	}

	// Per PN532 / uTrust 370xF semantics (UM0701-02 §7.3.5 / §7.3.13, uTrust §6.1.2 / §6.3.4.12),
	// a target cannot be selected without retrieving a valid UID / PUPI / NFCID2t from the card.
	const usz min_uid_size = info.is_felica ? 8 : 4;
	if (m_impl->m_reader_disconnected || m_impl->m_card == 0 || info.uid.size() < min_uid_size)
	{
		disconnect_card(false);
		return scrub_and_fail_info();
	}

	m_impl->sync_proven_uid_slot(info);

	std::swap(m_impl->m_cached_card_info, m_impl->m_info_scratch);
	m_impl->m_info_scratch.clear();
	m_impl->m_cached_event_state = m_impl->m_last_event_state;
	m_impl->m_card_info_cached = true;
	return true;
}

bool pcsc_driver::ensure_shared_card_locked()
{
	if (!m_impl || !is_open())
	{
		return false;
	}

	if (m_impl->m_pending_auth_reset && !m_impl->m_suppress_auth_reset_flush)
	{
		m_impl->m_pending_auth_reset = false;
		if (m_impl->has_card_protocol())
		{
			reconnect_card_locked(disconnect_disposition::unpower_card);
		}
	}
	if (m_impl->has_card_protocol())
	{
		return true;
	}

	return connect_card_locked();
}

bool pcsc_driver::transmit_apdu_buf(std::span<const u8> apdu, std::span<u8> rx_buf, usz& rx_len)
{
	rx_len = 0;
	if (!m_impl || apdu.empty() || rx_buf.empty() || !ensure_shared_card_locked())
	{
		return false;
	}

	const auto* pci = get_pci(m_impl->m_active_protocol);
	if (!pci)
	{
		return false;
	}

	pcsc_dword_t recv_len = static_cast<pcsc_dword_t>(rx_buf.size());
	const pcsc_long_t ret = SCardTransmit(
		m_impl->m_card,
		pci,
		apdu.data(),
		static_cast<pcsc_dword_t>(apdu.size()),
		nullptr,
		rx_buf.data(),
		&recv_len);
	m_impl->m_last_transmit_ret = ret;

	if (ret == C_SUCCESS && recv_len > 0)
	{
		rx_len = std::min<usz>(recv_len, rx_buf.size());
		return true;
	}

	// Reset card handle upon card removal/unresponsive card, or enter hotplug recovery on reader/comm errors
	if (ret == C_W_REMOVED_CARD ||
		ret == C_W_RESET_CARD ||
		ret == C_W_UNRESPONSIVE_CARD ||
		ret == C_W_UNPOWERED_CARD ||
		ret == C_E_CANCELLED ||
		ret == C_ERROR_OPERATION_ABORTED)
	{
		if (ret == C_W_UNPOWERED_CARD)
		{
			m_impl->invalidate_volatile_key_cache();
		}
		disconnect_card(false);
	}
	else if (is_recoverable_comm_error(ret))
	{
		mark_reader_disconnected(ret);
	}

	return false;
}

u16 pcsc_driver::transmit_apdu_sw(std::span<const u8> apdu)
{
	std::array<u8, 64> rx_buf{};
	usz rx_len = 0;
	const bool ok = transmit_apdu_buf(apdu, rx_buf, rx_len) && rx_len >= 2;
	const u16 sw = ok ? extract_sw({rx_buf.data(), rx_len}) : 0;
	if (rx_len > 0)
	{
		std::memset(rx_buf.data(), 0, std::min(rx_len, rx_buf.size()));
	}
	return sw;
}

u16 pcsc_driver::transmit_apdu_le_retry_locked(std::span<u8> cmd_buf, usz apdu_len, std::span<u8> rx_buf, usz& rx_len, bool retry_on_6700)
{
	if (!transmit_apdu_buf(std::span<const u8>(cmd_buf.data(), apdu_len), rx_buf, rx_len) || rx_len < 2)
	{
		return 0;
	}
	u16 sw = extract_sw(rx_buf.first(rx_len));
	if (sw == 0x9000)
	{
		return sw;
	}
	const bool retry_67 = retry_on_6700 && sw == 0x6700 && apdu_len < cmd_buf.size();
	const bool retry_6c = (sw & 0xFF00) == 0x6C00 && (apdu_len == 5 || apdu_len < cmd_buf.size());
	if (retry_67 || retry_6c)
	{
		const u8 corrected_le = (sw & 0xFF00) == 0x6C00 ? static_cast<u8>(sw & 0xFF) : 0x00;
		usz retry_len = apdu_len;
		if (retry_len == 5)
		{
			// Replace existing Le on Case 2 short APDUs instead of turning them into 6-byte headers
			cmd_buf[4] = corrected_le;
		}
		else
		{
			cmd_buf[retry_len++] = corrected_le;
		}
		if (!transmit_apdu_buf(std::span<const u8>(cmd_buf.data(), retry_len), rx_buf, rx_len) || rx_len < 2)
		{
			return 0;
		}
		sw = extract_sw(rx_buf.first(rx_len));
	}
	return sw;
}

bool pcsc_driver::transmit_apdu_locked(std::span<const u8> apdu, std::vector<u8>& response)
{
	std::array<u8, 2048> recv_buf{};
	usz rx_len = 0;
	const bool ok = transmit_apdu_buf(apdu, recv_buf, rx_len);
	if (ok)
	{
		response.assign(recv_buf.begin(), recv_buf.begin() + rx_len);
	}
	if (rx_len > 0)
	{
		std::memset(recv_buf.data(), 0, std::min(rx_len, recv_buf.size()));
	}
	return ok;
}

bool pcsc_driver::control_buf(u32 control_code, std::span<const u8> in_data, std::span<u8> rx_buf, usz& rx_len)
{
	rx_len = 0;
	if (!m_impl || !is_open())
	{
		return false;
	}

	// SCardControl works on card handle in shared mode or direct mode
	bool opened_direct = false;
	if (m_impl->m_card == 0)
	{
		pcsc_reader_state_t st{};
		st.szReader = m_impl->m_reader_name.c_str();
		st.dwCurrentState = C_STATE_UNAWARE;
		const bool card_present = !m_impl->m_reader_disconnected && m_impl->ensure_context() &&
			SCardGetStatusChange(m_impl->m_context, 0, &st, 1) == C_SUCCESS &&
			(st.dwEventState & C_STATE_PRESENT) != 0;
		if (!card_present || !connect_card_locked())
		{
			opened_direct = connect_direct_locked(true);
		}
	}

	if (m_impl->m_card == 0)
	{
		return false;
	}

	const auto run_ioctl = [&](pcsc_long_t& out_ret) -> bool
	{
		pcsc_dword_t bytes_ret = 0;
		u8 dummy_rx = 0;
		out_ret = SCardControl(
			m_impl->m_card,
			control_code,
			in_data.data(),
			static_cast<pcsc_dword_t>(in_data.size()),
			rx_buf.empty() ? &dummy_rx : rx_buf.data(),
			static_cast<pcsc_dword_t>(rx_buf.size()),
			&bytes_ret);
		if (out_ret == C_SUCCESS)
		{
			rx_len = std::min<usz>(bytes_ret, rx_buf.size());
			return true;
		}
		return false;
	};

	pcsc_long_t ret = C_SUCCESS;
	bool ok = run_ioctl(ret);

	// Enter hotplug recovery on fatal communication failure, recover on timeout, or retry in DIRECT mode if card was removed/reset
	if (!ok)
	{
		if (is_recoverable_comm_error(ret))
		{
			mark_reader_disconnected(ret);
		}
		else if (ret == static_cast<pcsc_long_t>(0x00000079) /* ERROR_SEM_TIMEOUT */)
		{
			// CCID escape RF timeouts can wedge the underlying smartcard handle until unpowered
			invalidate_card_cache();
			disconnect_handle_locked(disconnect_disposition::unpower_card);
		}
		else if (ret == C_W_REMOVED_CARD || ret == C_W_RESET_CARD)
		{
			disconnect_card(false);
			if (connect_direct_locked(true))
			{
				opened_direct = true;
				ok = run_ioctl(ret);
				if (!ok && is_recoverable_comm_error(ret))
				{
					mark_reader_disconnected(ret);
				}
			}
		}
	}

	if (opened_direct)
	{
		disconnect_direct_locked();
	}
	return ok;
}

bool pcsc_driver::send_escape_ioctl_buf(std::span<const u8> escape_data, std::span<u8> rx_buf, usz& rx_len)
{
	rx_len = 0;
	if (!m_impl || escape_data.empty() || !is_open() || m_impl->m_ioctl_escape_blocked)
	{
		return false;
	}

	// Method 1: SCardControl via CCID_ESCAPE_CTL (uTrust Manual Section 6.3.1)
	if (control_buf(CCID_ESCAPE_CTL, escape_data, rx_buf, rx_len))
	{
		m_impl->m_ioctl_escape_supported = true;
		return true;
	}
#if !defined(_WIN32)
	// On Linux / macOS pcsc-lite, some CCID drivers map escape to SCARD_CTL_CODE(1)
	constexpr pcsc_dword_t CCID_ESCAPE_CTL_ALT = (0x42000000 + 1);
	if (control_buf(CCID_ESCAPE_CTL_ALT, escape_data, rx_buf, rx_len))
	{
		m_impl->m_ioctl_escape_supported = true;
		return true;
	}
#endif

	return false;
}

bool pcsc_driver::send_escape_buf(std::span<const u8> escape_data, std::span<u8> rx_buf, usz& rx_len)
{
	rx_len = 0;
	if (!m_impl || escape_data.empty() || !is_open())
	{
		return false;
	}

	if (!m_impl->m_ioctl_escape_blocked)
	{
		if (send_escape_ioctl_buf(escape_data, rx_buf, rx_len))
		{
			return true;
		}
		// Method 2 (FF CC PAPDU_ESCAPE_CMD) is only for OS drivers where SCardControl is blocked/unsupported;
		// if SCardControl already works and returned a firmware/RF failure, do not repeat it via FF CC.
		if (m_impl->m_ioctl_escape_supported)
		{
			return false;
		}
	}
	else if (m_impl->m_card == 0)
	{
		// Avoid retrying blocked SCardControl IOCTLs after a handle/context reset when a card connection works
		connect_card_locked();
	}

	// Method 2: Fallback to vendor-specific PAPDU_ESCAPE_CMD (uTrust Manual Section 6.1.3)
	// Note: SCardTransmit only works when connected to a card (uTrust Manual Section 6.3.1)
	if (m_impl->has_card_protocol() && escape_data.size() <= 255)
	{
		std::array<u8, 261> apdu_buf{};
		std::span<const u8> apdu = escape_data;
		if (!(escape_data.size() >= 5 && escape_data[0] == 0xFF && escape_data[1] == 0x70 && escape_data[2] == 0x04 && escape_data[3] == 0xE6))
		{
			apdu = build_short_apdu(apdu_buf, 0xFF, 0xCC, 0x00, 0x00, escape_data);
		}

		std::array<u8, 514> apdu_rx{};
		usz apdu_rx_len = 0;
		const bool tx_ok = transmit_apdu_buf(apdu, apdu_rx, apdu_rx_len);
		if (apdu.data() == apdu_buf.data())
		{
			std::memset(apdu_buf.data(), 0, apdu.size());
		}
		bool ok = false;
		if (tx_ok && apdu_rx_len >= 2 && extract_sw({apdu_rx.data(), apdu_rx_len}) == 0x9000)
		{
			m_impl->m_ioctl_escape_blocked = true;
			rx_len = std::min<usz>(apdu_rx_len - 2, rx_buf.size());
			if (rx_len > 0)
			{
				std::memcpy(rx_buf.data(), apdu_rx.data(), rx_len);
			}
			ok = true;
		}
		if (apdu_rx_len > 0)
		{
			std::memset(apdu_rx.data(), 0, std::min(apdu_rx_len, apdu_rx.size()));
		}
		return ok;
	}

	return false;
}

bool pcsc_driver::is_identiv() const
{
	if (!m_impl)
	{
		return false;
	}
	std::lock_guard lock(m_impl->m_mutex);
	return is_open() && m_impl->m_is_identiv;
}

bool pcsc_driver::is_rf_field_off() const
{
	return m_impl && m_impl->m_rf_field_off.load(std::memory_order_acquire);
}

void pcsc_driver::finish_rf_on_locked(std::chrono::milliseconds wait_budget, bool wait_for_presence)
{
	m_impl->m_rf_field_off.store(false, std::memory_order_release);
	m_impl->m_last_event_state = 0;
	m_impl->m_rf_off_since.reset();
	m_impl->m_felica_lite_auth_locked = false;
	m_impl->m_card_info_cached = false;
	if (!wait_for_presence || m_impl->m_card == 0 || m_impl->m_active_protocol != C_PROTO_UNDEFINED)
	{
		disconnect_direct_locked();
		return;
	}

	// Keep the DIRECT handle across Escape 0x96 01 and promote to SHARED via SCardReconnect (uTrust §5.3.3/§6.3.4.5)
	const auto deadline = std::chrono::steady_clock::now() + wait_budget;
	auto backoff = retry_backoff_init;
	while (!m_impl->is_cancelled())
	{
		const auto attempt_start = std::chrono::steady_clock::now();
		pcsc_dword_t active = C_PROTO_UNDEFINED;
		const pcsc_long_t ret = SCardReconnect(m_impl->m_card, C_SHARE_SHARED, C_PROTO_T0 | C_PROTO_T1, C_LEAVE_CARD, &active);
		if (ret == C_SUCCESS)
		{
			if (active == C_PROTO_T0 || active == C_PROTO_T1)
			{
				m_impl->set_shared_protocol(active);
				m_impl->m_rf_on_fresh_handle = true;
				return;
			}
			break;
		}

		if (is_recoverable_comm_error(ret))
		{
			disconnect_direct_locked();
			mark_reader_disconnected(ret);
			return;
		}

		const bool transient_not_ready =
			ret == C_SHARING_VIOLATION ||
			ret == C_W_REMOVED_CARD ||
			ret == C_W_RESET_CARD ||
			ret == C_W_UNRESPONSIVE_CARD ||
			ret == C_E_NO_SMARTCARD ||
			ret == C_E_NOT_READY ||
			ret == C_E_PROTO_MISMATCH;
		if (!transient_not_ready || !m_impl->wait_retry_step(attempt_start, deadline, backoff, rf_reconnect_backoff_max))
		{
			break;
		}
	}

	// Never retain an idle DIRECT handle when no card activated before deadline
	disconnect_direct_locked();
}

bool pcsc_driver::set_rf_field_locked(bool on, bool wait_for_presence)
{
	if (!m_impl || !is_open() || m_impl->m_reader_disconnected)
	{
		return false;
	}

	if ((!m_impl->m_rf_field_off.load(std::memory_order_acquire)) == on)
	{
		return true;
	}

	if (m_impl->m_ioctl_escape_blocked || !m_impl->m_rf_switch_supported)
	{
		return false;
	}

	const auto rf_on_start = on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
	if (on)
	{
		m_impl->m_pending_auth_reset = false;
		if (m_impl->has_card_protocol())
		{
			disconnect_handle_locked(disconnect_disposition::leave);
		}
		if (m_impl->m_card == 0 && !connect_direct_locked(wait_for_presence))
		{
			return false;
		}
	}
	else
	{
		m_impl->invalidate_sector_read_cache();
		// Send Escape 0x96 00 over an active card handle so subsequent card teardown avoids OS scardsvr stalls
		if (!m_impl->has_card_protocol())
		{
			disconnect_direct_locked();
			if (!(is_card_present() && connect_card_locked()) && !connect_direct_locked(true))
			{
				return false;
			}
		}
	}

	std::array<u8, 8> resp{};
	usz resp_len = 0;
	const bool ok = send_escape_ioctl_buf(on ? esc_rf_on : esc_rf_off, resp, resp_len);
	if (!ok)
	{
		if (on)
		{
			disconnect_direct_locked();
		}
		return false;
	}

	if (on)
	{
		const auto now = std::chrono::steady_clock::now();
		// Windows CCID idle power-down clears 3700F volatile slot 0x01 after long RF-OFF intervals
		const bool long_rf_off = !m_impl->m_rf_off_since ||
			(now - *m_impl->m_rf_off_since) >= volatile_key_rf_off_expiry;
		if (long_rf_off)
		{
			m_impl->invalidate_volatile_key_cache();
		}
		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(rf_on_total_budget - (now - rf_on_start));
		finish_rf_on_locked(std::clamp(remaining, rf_reconnect_min_wait, rf_reconnect_default_wait), wait_for_presence);
	}
	else
	{
		m_impl->m_pending_auth_reset = false;
		const bool reset_preceded_rf_off = std::exchange(m_impl->m_reset_before_rf_off, false);
		m_impl->m_rf_off_since = std::chrono::steady_clock::now();
		if (reset_preceded_rf_off)
		{
			// Cutting the RF field after a prior RESET_CARD clears 3700F volatile slot 0x01 (SW 6984),
			// whereas brief RF cuts without prior RESET_CARD preserve it.
			m_impl->invalidate_volatile_key_cache();
		}
		m_impl->m_rf_field_off.store(true, std::memory_order_release);
		m_impl->m_last_event_state = 0;
		disconnect_card(false);
	}
	return true;
}

bool pcsc_driver::rf_power_cycle_locked()
{
	if (!m_impl || !is_open() || m_impl->m_rf_power_cycling || m_impl->m_ioctl_escape_blocked || !m_impl->m_rf_switch_supported)
	{
		return false;
	}

	m_impl->m_rf_power_cycling = true;
	disconnect_card(false);

	bool ok = false;
	if (connect_direct_locked(true))
	{
		std::array<u8, 8> resp{};
		usz resp_len = 0;

		const bool off_ok = send_escape_ioctl_buf(esc_rf_off, resp, resp_len);
		bool cancelled = false;
		if (off_ok)
		{
			m_impl->m_rf_field_off.store(true, std::memory_order_release);
			m_impl->invalidate_volatile_key_cache();
			cancelled = !m_impl->sleep_cancellable(rf_power_cycle_off_dwell);
		}

		resp_len = 0;
		const bool on_ok = send_escape_ioctl_buf(esc_rf_on, resp, resp_len);
		if (on_ok)
		{
			finish_rf_on_locked(rf_reconnect_default_wait, !cancelled);
		}
		else
		{
			disconnect_direct_locked();
		}

		ok = off_ok && on_ok && !cancelled;
	}

	m_impl->m_rf_power_cycling = false;
	return ok;
}

bool pcsc_driver::set_rf_field(bool on)
{
	if (!m_impl)
	{
		return false;
	}
	std::lock_guard lock(m_impl->m_mutex);
	return set_rf_field_locked(on);
}

bool pcsc_driver::felica_pass_thru(std::span<const u8> felica_cmd, std::vector<u8>& felica_resp)
{
	felica_resp.clear();
	// Both PN532 (§7.3.8/§7.3.9) and Sony RC-S620/S (§8.2.11) require JIS X 6319-4 Length-prefixed FeliCa frames:
	// Byte 0 = total frame length (2..255), Byte 1 = FeliCa Command Code.
	if (!m_impl || felica_cmd.size() < 2 || felica_cmd.size() > 255 || felica_cmd[0] != felica_cmd.size())
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!ensure_shared_card_locked())
	{
		return false;
	}

	if ((!m_impl->m_card_info_cached && !ensure_card_info_locked(false)) || !m_impl->m_cached_card_info.is_felica)
	{
		return false;
	}

	const u8 fcmd = felica_cmd[1];
	auto& cached_info = m_impl->m_cached_card_info;
	const auto is_felica_lite_ic = [&]() noexcept
	{
		return cached_info.pmm.size() >= 2 &&
			cached_info.pmm[0] == 0x00 && (cached_info.pmm[1] == 0xF0 || cached_info.pmm[1] == 0xF1);
	};

	// Per FeliCa Lite-S User's Manual §2.3.2, Authentication1 (0x10) locks 0x00/0x06/0x08 until RF power off
	if (m_impl->m_felica_lite_auth_locked && (fcmd == 0x00 || fcmd == 0x06 || fcmd == 0x08))
	{
		return false;
	}

	// Standard JIS X 6319-4 card-addressed commands carry the 8-byte target IDm right after fcmd.
	// Since native uTrust FF 42..4A pseudo-APDUs implicitly target the active card's IDm, reject
	// truncated or mismatched target IDms before forwarding to FF 4x / Escape 0xF3.
	const bool has_target_idm = (fcmd == 0x02 || fcmd == 0x04 || fcmd == 0x06 || fcmd == 0x08 ||
		fcmd == 0x0A || fcmd == 0x0C || (fcmd >= 0x10 && fcmd <= 0x4E));
	if (has_target_idm)
	{
		if (felica_cmd.size() < 10)
		{
			return false;
		}
		if (cached_info.uid.size() == 8 &&
			std::memcmp(felica_cmd.data() + 2, cached_info.uid.data(), 8) != 0)
		{
			return false;
		}
		// Once PMm identifies FeliCa Lite / Lite-S (00 F0 / 00 F1), unsupported opcodes (only 00/06/08/10 exist)
		// never respond on RF and can fail immediately without waiting on reader FWT or hanging Escape 0xF3.
		if (is_felica_lite_ic() && fcmd != 0x06 && fcmd != 0x08 && fcmd != 0x10)
		{
			return false;
		}
	}

	std::array<u8, 264> cmd_buf{};
	std::array<u8, 260> rx_buf{};
	const bool is_utrust = is_identiv_locked();

	const auto try_escape_f3 = [&](usz raw_cmd_len) -> bool
	{
		cmd_buf[0] = 0xF3;
		std::memcpy(cmd_buf.data() + 1, felica_cmd.data() + 1, raw_cmd_len);
		usz rx_len = 0;
		if (!send_escape_buf(std::span<const u8>(cmd_buf.data(), 1 + raw_cmd_len), rx_buf, rx_len))
		{
			return false;
		}
		// uTrust Manual §6.3.4.15: Escape 0xF3 outputs [Len][RespCode][...], plus SW 90 00 over SCardControl
		if (rx_len >= 2 && rx_buf[0] >= 2 && rx_buf[1] == static_cast<u8>(fcmd + 1))
		{
			const bool exact_raw = (rx_len == rx_buf[0]);
			const bool exact_with_sw = (rx_len == static_cast<usz>(rx_buf[0]) + 2 && extract_sw({rx_buf.data(), rx_len}) == 0x9000);
			if (exact_raw || exact_with_sw)
			{
				felica_resp.assign(rx_buf.data(), rx_buf.data() + rx_buf[0]);
				return true;
			}
		}
		return false;
	};

	// Transmit a FeliCa pseudo-APDU in cmd_buf (Identiv §6.2.13-6.2.18 have no Le; retry 6700->Le=00 only on non-Identiv)
	bool card_rejected = false;
	const auto finish_pseudo_apdu = [&](usz apdu_len, usz min_resp_len) -> bool
	{
		usz rx_len = 0;
		const u16 sw = transmit_apdu_le_retry_locked(cmd_buf, apdu_len, rx_buf, rx_len, !is_utrust);
		if (sw != 0)
		{
			if (sw == 0x9000 && rx_len >= min_resp_len)
			{
				const usz body_len = rx_len - 2;
				if (2 + body_len > 255)
				{
					card_rejected = true;
					return false;
				}
				felica_resp.resize(2 + body_len);
				felica_resp[0] = static_cast<u8>(2 + body_len);
				felica_resp[1] = static_cast<u8>(fcmd + 1);
				if (body_len > 0)
				{
					std::memcpy(felica_resp.data() + 2, rx_buf.data(), body_len);
				}
				return true;
			}
			if (is_utrust || (sw != 0x6D00 && sw != 0x6E00 && sw != 0x6881))
			{
				// Reader handled the FeliCa command cleanly and card timed out/rejected (do not stall on Escape 0xF3)
				card_rejected = true;
			}
		}
		return false;
	};

	const auto calc_block_list_len = [&](usz blk_offset, u8 num_blocks) -> std::optional<usz>
	{
		usz blk_len = 0;
		usz scan = blk_offset;
		for (u8 b = 0; b < num_blocks; ++b)
		{
			if (scan >= felica_cmd.size())
			{
				return std::nullopt;
			}
			// JIS X 6319-4 Section 8.2.7: Bit 7 = 1 is 2-byte element, Bit 7 = 0 is 3-byte element
			const usz elem_sz = (felica_cmd[scan] & 0x80) ? 2 : 3;
			if (elem_sz > felica_cmd.size() - scan)
			{
				return std::nullopt;
			}
			blk_len += elem_sz;
			scan += elem_sz;
		}
		return blk_len;
	};

	const auto try_pseudo_apdu = [&]() -> bool
	{
		const auto reject_malformed = [&]() -> bool
		{
			card_rejected = true;
			return false;
		};

		cmd_buf[0] = 0xFF;
		switch (fcmd)
		{
		case 0x00: // Polling (fls_usmnl_1.4e Table 4-1: strictly 5 command bytes -> 6B with Len)
		{
			if (felica_cmd.size() != 6)
			{
				return reject_malformed();
			}
			const u8 req_code = felica_cmd[4];
			const u8 tsn = felica_cmd[5];
			cmd_buf[1] = 0x40;
			cmd_buf[2] = 0x00;
			cmd_buf[3] = 0x00;
			cmd_buf[4] = 0x04;
			cmd_buf[5] = felica_cmd[2];
			cmd_buf[6] = felica_cmd[3];
			if (req_code <= 0x02 && tsn <= 0x01)
			{
				cmd_buf[7] = req_code;
				cmd_buf[8] = tsn;
				return finish_pseudo_apdu(9, 18);
			}
			if (is_utrust)
			{
				// Precheck the FeliCa System Code via FF 40 so unmatched codes fail fast instead of stalling Escape 0xF3;
				// uTrust FF 40 rejects TSN > 1 or ReqCode > 2 with SW 6982, so once SC matches we forward exact POL_REQ via Escape 0xF3.
				cmd_buf[7] = 0x01;
				cmd_buf[8] = 0x00;
				usz pre_len = 0;
				if (transmit_apdu_le_retry_locked(cmd_buf, 9, rx_buf, pre_len, false) == 0x9000)
				{
					if (try_escape_f3(5))
					{
						return true;
					}
				}
				card_rejected = true;
			}
			return false;
		}
		case 0x02: // Request Service
		{
			if (felica_cmd.size() < 11)
			{
				return reject_malformed();
			}
			const u8 num_services = felica_cmd[10];
			constexpr usz srv_offset = 11;
			const usz srv_len = static_cast<usz>(num_services) * 2;
			// JIS X 6319-4 Request Service supports 1..32 services; Read/Write Without Encryption support 1..16
			if (num_services == 0 || num_services > 32 || felica_cmd.size() != srv_offset + srv_len)
			{
				return reject_malformed();
			}
			cmd_buf[1] = 0x42;
			cmd_buf[2] = num_services;
			cmd_buf[3] = 0x00;
			cmd_buf[4] = static_cast<u8>(srv_len);
			std::memcpy(cmd_buf.data() + 5, felica_cmd.data() + srv_offset, srv_len);
			return finish_pseudo_apdu(5 + srv_len, 11 + srv_len);
		}
		case 0x04: // Request Response
		case 0x0C: // Request System Code
		{
			if (felica_cmd.size() != 10)
			{
				return reject_malformed();
			}
			cmd_buf[1] = (fcmd == 0x04) ? 0x44 : 0x4A;
			cmd_buf[2] = 0x00;
			cmd_buf[3] = 0x00;
			cmd_buf[4] = 0x00;
			return finish_pseudo_apdu(5, 11);
		}
		case 0x06: // Read Without Encryption
		case 0x08: // Write Without Encryption
		{
			if (felica_cmd.size() < 12)
			{
				return reject_malformed();
			}
			const u8 num_services = felica_cmd[10];
			constexpr usz srv_offset = 11;
			const usz srv_len = static_cast<usz>(num_services) * 2;
			if (num_services == 0 || num_services > 16 || felica_cmd.size() <= srv_offset + srv_len)
			{
				return reject_malformed();
			}
			const u8 num_blocks = felica_cmd[srv_offset + srv_len];
			if (num_blocks == 0)
			{
				return reject_malformed();
			}
			const usz blk_offset = srv_offset + srv_len + 1;
			const auto blk_len = calc_block_list_len(blk_offset, num_blocks);
			if (!blk_len)
			{
				return reject_malformed();
			}
			const usz data_len = (fcmd == 0x08) ? static_cast<usz>(num_blocks) * 16 : 0;
			if (felica_cmd.size() != blk_offset + *blk_len + data_len)
			{
				return reject_malformed();
			}
			const usz payload_len = srv_len + *blk_len + data_len;
			if (payload_len > 255)
			{
				return reject_malformed();
			}
			if (*blk_len == static_cast<usz>(num_blocks) * 2)
			{
				cmd_buf[1] = (fcmd == 0x06) ? 0x46 : 0x48;
				cmd_buf[2] = num_services;
				cmd_buf[3] = num_blocks;
				cmd_buf[4] = static_cast<u8>(payload_len);
				std::memcpy(cmd_buf.data() + 5, felica_cmd.data() + srv_offset, srv_len);
				std::memcpy(cmd_buf.data() + 5 + srv_len, felica_cmd.data() + blk_offset, *blk_len + data_len);
				return finish_pseudo_apdu(5 + payload_len, 12);
			}
			return false;
		}
		default:
			return false;
		}
	};

	bool ok = try_pseudo_apdu();
	if (!ok && !card_rejected && !m_impl->m_felica_lite_auth_locked && is_open())
	{
		// Identiv CNTLESS_FELICA_PASS_THRU (Escape Code 0xF3, uTrust Manual §6.3.4.15):
		// Input starts with 0xF3 followed by >=1 FeliCa command bytes (without leading Len byte; max 254 bytes so 1+raw_len <= 255).
		const usz raw_len = felica_cmd.size() - 1;
		bool allow_escape_f3 = is_utrust && raw_len >= 9 && raw_len <= 254 &&
			(fcmd == 0x06 || fcmd == 0x08 || fcmd == 0x0A || (fcmd >= 0x10 && fcmd <= 0x3E && (fcmd & 1) == 0));
		if (allow_escape_f3)
		{
			// Fetch FeliCa PMm once on demand if deferred at card activation to guard FeliCa Lite / Lite-S hardware limits
			if (cached_info.pmm.empty())
			{
				populate_felica_pmm_locked(cached_info, false);
			}
			if (is_felica_lite_ic())
			{
				// FeliCa Lite / Lite-S (IC 00 F0 / 00 F1) only implements 0x00/0x06/0x08/0x10 and hangs Escape 0xF3
				// (~5.5s ERROR_SEM_TIMEOUT + handle unpower) on unsupported commands (0x0A, 0x12..0x3E) or >77B frames.
				const bool lite_cmd_ok = (fcmd == 0x06 || fcmd == 0x08) || (fcmd == 0x10 && felica_cmd.size() >= 20);
				allow_escape_f3 = lite_cmd_ok && felica_cmd.size() <= 77;
			}
		}
		if (allow_escape_f3)
		{
			ok = try_escape_f3(raw_len);
		}
	}

	if (ok)
	{
		if (fcmd == 0x00 && felica_resp.size() >= 18 && felica_resp[1] == 0x01)
		{
			// Opportunistically cache PMm & System Code from Polling response to avoid extra FF 40 calls
			cached_info.pmm.assign(felica_resp.begin() + 10, felica_resp.begin() + 18);
			if (felica_cmd.size() == 6 && felica_cmd[4] == 0x01 && felica_resp.size() >= 20)
			{
				cached_info.system_code = static_cast<u16>((felica_resp[18] << 8) | felica_resp[19]);
			}
		}
		else if (fcmd == 0x10 && is_felica_lite_ic())
		{
			m_impl->m_felica_lite_auth_locked = true;
		}
	}

	std::memset(cmd_buf.data(), 0, cmd_buf.size());
	std::memset(rx_buf.data(), 0, rx_buf.size());
	return ok;
}

bool pcsc_driver::load_volatile_key_locked(std::span<const u8, 6> key, u8 key_type, bool is_utrust, u8& out_slot)
{
	// Load Keys APDU (Identiv 3700F uses a single volatile slot 0x01 per §6.2.4 B4=0x01; generic PC/SC uses 0x00)
	m_impl->invalidate_volatile_key_cache();
	std::array<u8, 11> load_key_apdu = {0xFF, 0x82, 0x00, 0x00, 0x06, key[0], key[1], key[2], key[3], key[4], key[5]};
	const std::array<u8, 3> load_slots = {0x01, 0x00, key_type};
	const std::span<const u8> try_slots = is_utrust ? std::span<const u8>(load_slots) : std::span<const u8>(load_slots).subspan(1);
	out_slot = 0xFF;
	for (const u8 slot : try_slots)
	{
		load_key_apdu[3] = slot;
		if (transmit_apdu_sw(load_key_apdu) == 0x9000)
		{
			out_slot = slot;
			break;
		}
	}
	std::memset(load_key_apdu.data(), 0, load_key_apdu.size());
	if (out_slot == 0xFF)
	{
		return false;
	}
	if (is_utrust)
	{
		m_impl->m_volatile_key_valid = true;
		m_impl->m_volatile_key_slot = out_slot;
		std::memcpy(m_impl->m_volatile_key.data(), key.data(), m_impl->m_volatile_key.size());
	}
	return true;
}

bool pcsc_driver::fetch_mifare_sector_to_cache_locked(u8 sector)
{
	if (sector >= 32)
	{
		return false;
	}

	std::array<u8, 260> rx_buf{};
	std::array<u8, 5> read_sec_apdu = {0xFF, 0xB1, 0x00, sector, 0x00};
	usz sec_len = 0;
	const u16 sec_sw = transmit_apdu_le_retry_locked(read_sec_apdu, 5, rx_buf, sec_len, false);
	const bool ok = (sec_sw == 0x9000 && sec_len >= 50);
	if (ok)
	{
		std::memcpy(m_impl->m_sector_cache_data.data(), rx_buf.data(), 48);
		m_impl->m_sector_cache_sector = sector;
		m_impl->m_sector_cache_valid_mask = 0x07;
	}
	if (sec_len > 0)
	{
		std::memset(rx_buf.data(), 0, std::min(sec_len, rx_buf.size()));
	}
	return ok;
}

bool pcsc_driver::preload_proven_mifare_key()
{
	if (!m_impl)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	const auto* entry = (is_open() && !m_impl->m_rf_field_off.load(std::memory_order_relaxed) &&
		is_identiv_locked() && m_impl->has_card_protocol())
		? m_impl->active_proven_entry()
		: nullptr;
	if (!entry || !entry->has_key)
	{
		return false;
	}

	if (m_impl->m_volatile_key_valid &&
		std::equal(m_impl->m_volatile_key.begin(), m_impl->m_volatile_key.end(), entry->key.begin()))
	{
		return true;
	}

	// Only writes reader volatile RAM (slot 0x01); preserve any deferred InRelease PICC unpower guard
	const impl::scoped_auth_reset_suppressor suppress_flush(m_impl->m_suppress_auth_reset_flush);
	u8 slot = 0xFF;
	return load_volatile_key_locked(entry->key, entry->key_is_a ? 0x60 : 0x61, true, slot);
}

bool pcsc_driver::prefetch_proven_mifare_sector(u8 block)
{
	if (!m_impl || block >= 128)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	auto* entry = (is_open() && !m_impl->m_rf_field_off.load(std::memory_order_relaxed) &&
		is_identiv_locked() && m_impl->has_card_protocol() &&
		m_impl->m_mifare_session_active && !m_impl->m_pending_auth_reset && m_impl->m_sector_cache_valid_mask == 0)
		? m_impl->active_proven_entry()
		: nullptr;
	if (!entry)
	{
		return false;
	}

	const u8 sector = block / 4;
	const u64 key_bit = impl::sector_key_bit(sector, m_impl->m_last_auth_key_a);
	if (key_bit == 0 || (entry->read_first_mask & key_bit) == 0)
	{
		return false;
	}

	if (!fetch_mifare_sector_to_cache_locked(sector))
	{
		entry->read_first_mask &= ~key_bit;
		return false;
	}
	return true;
}

bool pcsc_driver::mifare_authenticate(u8 block, bool key_a, std::span<const u8, 6> key, bool* out_can_prefetch)
{
	if (out_can_prefetch)
	{
		*out_can_prefetch = false;
	}
	if (!m_impl)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	m_impl->invalidate_sector_read_cache();
	m_impl->m_awaiting_first_op_after_auth = false;
	const impl::scoped_auth_reset_suppressor suppress_flush(m_impl->m_suppress_auth_reset_flush);
	if (!ensure_shared_card_locked())
	{
		return false;
	}

	const u8 key_type = key_a ? 0x60 : 0x61;

	m_impl->m_mifare_session_active = true;
	const bool is_utrust = is_identiv_locked();

	u8 load_slot = 0xFF;
	bool used_cached_key = false;
	if (is_utrust && m_impl->m_volatile_key_valid &&
		std::equal(key.begin(), key.end(), m_impl->m_volatile_key.begin()))
	{
		load_slot = m_impl->m_volatile_key_slot;
		used_cached_key = true;
	}
	else if (!load_volatile_key_locked(key, key_type, is_utrust, load_slot))
	{
		return false;
	}

	// Wrong-key / blocked-sector card rejections vs reader volatile-slot invalidation (0x6984)
	const auto is_card_auth_rejected_sw = [](u16 sw) -> bool
	{
		return sw == 0x6300 || sw == 0x6982 || sw == 0x6983 || sw == 0x6985 || (sw & 0xFFF0) == 0x63C0;
	};
	const auto finish_auth_success = [&]() -> bool
	{
		m_impl->m_pending_auth_reset = false;
		m_impl->record_proven_mifare_auth(key_a, key);
		if (out_can_prefetch && is_utrust && block < 128)
		{
			const auto* entry = m_impl->active_proven_entry();
			const u64 bit = entry ? impl::sector_key_bit(block / 4, key_a) : 0;
			*out_can_prefetch = bit != 0 && (entry->read_first_mask & bit) != 0;
		}
		return true;
	};

	// Authenticate APDU (uTrust §6.2.4 B4=0x01; PC/SC Part 3 uses loaded slot)
	std::array<u8, 10> auth_apdu = {0xFF, 0x86, 0x00, 0x00, 0x05, 0x01, 0x00, block, key_type, load_slot};
	if (is_utrust)
	{
		u16 sw = transmit_apdu_sw(auth_apdu);
		if (sw == 0x9000)
		{
			return finish_auth_success();
		}
		if (sw == 0)
		{
			m_impl->invalidate_volatile_key_cache();
			// Only reconnect-and-retry if an external shared handle unpowered/reset the card while cached;
			// skip reconnect retries when the card was removed or unresponsive in RF.
			const bool external_reset =
				m_impl->m_last_transmit_ret == C_W_UNPOWERED_CARD ||
				m_impl->m_last_transmit_ret == C_W_RESET_CARD;
			if (!used_cached_key || !external_reset || !is_card_present() || !ensure_shared_card_locked())
			{
				return false;
			}
		}
		else if (is_card_auth_rejected_sw(sw) || !used_cached_key)
		{
			return false;
		}

		// Recover if external SCARD_UNPOWER_CARD / reset cleared the reader's volatile key (SW 6984 or handle reset)
		if (load_volatile_key_locked(key, key_type, true, load_slot))
		{
			auth_apdu[9] = load_slot;
			sw = transmit_apdu_sw(auth_apdu);
			if (sw == 0x9000)
			{
				return finish_auth_success();
			}
			if (sw == 0)
			{
				m_impl->invalidate_volatile_key_cache();
			}
		}
		return false;
	}

	std::array<u8, 4> tried_slots{};
	usz tried_count = 0;
	for (const u8 slot : {load_slot, u8{0x01}, key_type, u8{0x00}})
	{
		if (std::find(tried_slots.begin(), tried_slots.begin() + tried_count, slot) != tried_slots.begin() + tried_count)
		{
			continue;
		}
		tried_slots[tried_count++] = slot;
		auth_apdu[9] = slot;
		const u16 sw = transmit_apdu_sw(auth_apdu);
		if (sw == 0)
		{
			return false;
		}
		if (sw == 0x9000)
		{
			return finish_auth_success();
		}
		if (is_card_auth_rejected_sw(sw) || sw == 0x6984)
		{
			// Card rejected the key or slot invalid; do not waste RF time retrying alternate slots
			return false;
		}
	}

	return false;
}

bool pcsc_driver::mifare_read_block(u8 block, std::span<u8, 16> block_out)
{
	std::fill(block_out.begin(), block_out.end(), u8{0});
	if (!m_impl)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!ensure_shared_card_locked())
	{
		return false;
	}

	// Cache all 3 data blocks (48B) of a 4-block MIFARE Classic sector in one FF B1 read (uTrust Manual §6.2.5)
	const bool is_classic_data_blk = is_identiv_locked() && m_impl->m_mifare_session_active &&
		m_impl->m_card_info_cached && m_impl->m_cached_card_info.is_mifare &&
		!m_impl->m_cached_card_info.is_ultralight() &&
		block < 128 && (block % 4) < 3;
	const u8 classic_sector = static_cast<u8>(block / 4);
	const u8 classic_bit = static_cast<u8>(1u << (block % 4));
	const usz classic_off = static_cast<usz>(block % 4) * 16u;
	if (is_classic_data_blk)
	{
		const bool sector_matches = (m_impl->m_sector_cache_valid_mask != 0 && m_impl->m_sector_cache_sector == classic_sector);
		const bool block_hit = sector_matches && (m_impl->m_sector_cache_valid_mask & classic_bit) != 0;
		// When only this single written block was cleared out of an otherwise-cached sector,
		// refresh via single-block FF B0 (16ms vs 21ms FF B1) while keeping sibling blocks warm.
		const bool single_block_refresh = sector_matches && ((m_impl->m_sector_cache_valid_mask | classic_bit) == 0x07);
		if (block_hit || (!single_block_refresh && fetch_mifare_sector_to_cache_locked(classic_sector)))
		{
			m_impl->note_first_op_after_auth(true, block);
			std::memcpy(block_out.data(), m_impl->m_sector_cache_data.data() + classic_off, 16);
			return true;
		}
		if (m_impl->m_reader_disconnected || m_impl->m_card == 0)
		{
			return false;
		}
	}

	m_impl->m_awaiting_first_op_after_auth = false;

	std::array<u8, 260> rx_buf{};
	std::array<u8, 5> read_apdu = {0xFF, 0xB0, 0x00, block, 0x10};
	usz rx_len = 0;
	bool read_ok = false;

	for (u8 try_le : {u8{0x10}, u8{0x04}, u8{0x00}})
	{
		read_apdu[4] = try_le;
		const u16 last_sw = transmit_apdu_le_retry_locked(read_apdu, 5, rx_buf, rx_len, false);
		if (last_sw == 0)
		{
			break;
		}
		if (last_sw == 0x9000)
		{
			read_ok = true;
			break;
		}
		if (last_sw != 0x6700 && (last_sw & 0xFF00) != 0x6C00 && last_sw != 0x6282)
		{
			// Auth/card error rather than wrong Le; don't waste RF retries on alternate lengths
			break;
		}
	}

	if (!read_ok || rx_len < 2)
	{
		if (rx_len > 0)
		{
			std::memset(rx_buf.data(), 0, std::min(rx_len, rx_buf.size()));
		}
		return false;
	}

	const usz initial_len = std::min<usz>(rx_len - 2, block_out.size());
	std::memcpy(block_out.data(), rx_buf.data(), initial_len);
	std::memset(rx_buf.data(), 0, std::min(rx_len, rx_buf.size()));

	if (is_classic_data_blk && initial_len == 16 &&
		m_impl->m_sector_cache_valid_mask != 0 && m_impl->m_sector_cache_sector == classic_sector)
	{
		std::memcpy(m_impl->m_sector_cache_data.data() + classic_off, block_out.data(), 16);
		m_impl->m_sector_cache_valid_mask |= classic_bit;
	}

	// Assemble 16-byte buffer (4 pages) for 4-byte MIFARE Ultralight / UL EV1 / UL C blocks
	if (initial_len == 4)
	{
		std::array<u8, 16> page_rapdu{};
		usz assembled_len = 4;
		const u8 successful_le = read_apdu[4];
		u16 wrap_pages = 0;
		for (u8 next_block = 1; next_block < 4; ++next_block)
		{
			const u16 linear_page = static_cast<u16>(block) + next_block;
			const u16 target_page = wrap_pages ? (linear_page % wrap_pages) : linear_page;
			if (target_page > 255)
			{
				break;
			}

			const auto read_page = [&](u16 page) -> bool
			{
				const std::array<u8, 5> next_apdu = {0xFF, 0xB0, 0x00, static_cast<u8>(page), successful_le};
				usz page_len = 0;
				const bool page_ok = transmit_apdu_buf(next_apdu, page_rapdu, page_len) && page_len >= 6 && extract_sw({page_rapdu.data(), page_len}) == 0x9000;
				if (page_ok)
				{
					std::memcpy(block_out.data() + assembled_len, page_rapdu.data(), 4);
					assembled_len += 4;
				}
				if (page_len > 0)
				{
					std::memset(page_rapdu.data(), 0, std::min(page_len, page_rapdu.size()));
				}
				return page_ok;
			};

			if (read_page(target_page))
			{
				continue;
			}

			// Handle Ultralight page rollover at MF0ICU1 (16), MF0UL11 (20), MF0UL21 (41), or MF0ICU2 (48) boundary
			if (wrap_pages == 0 && block < target_page &&
				(target_page == 16 || target_page == 20 || target_page == 41 || target_page == 48))
			{
				wrap_pages = target_page;
				if (read_page(linear_page % wrap_pages))
				{
					continue;
				}
			}
			break;
		}
	}

	return true;
}

bool pcsc_driver::mifare_write(u8 block, std::span<const u8> block_data)
{
	if (!m_impl || block_data.empty() || block_data.size() > 255)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	m_impl->invalidate_sector_block_on_write(block, true);
	m_impl->note_first_op_after_auth(false, block);
	if (!ensure_shared_card_locked())
	{
		m_impl->invalidate_sector_read_cache();
		return false;
	}

	const bool known_ul = m_impl->m_card_info_cached && m_impl->m_cached_card_info.is_ultralight();
	const std::span<const u8> effective_data = (known_ul && block_data.size() == 16) ? block_data.first(4) : block_data;

	std::array<u8, 261> write_buf{};
	const auto write_apdu = build_short_apdu(write_buf, 0xFF, 0xD6, 0x00, block, effective_data);
	const u16 sw = transmit_apdu_sw(write_apdu);

	bool ok = (sw == 0x9000);
	// Ultralight fallback (4-byte page COMPATIBILITY WRITE per uTrust §6.2.2 when Lc=16 is rejected for length/param)
	if (!ok && effective_data.size() == 16 && (sw == 0x6700 || sw == 0x6A80))
	{
		ok = transmit_apdu_sw(build_short_apdu(write_buf, 0xFF, 0xD6, 0x00, block, block_data.first(4))) == 0x9000;
	}
	if (!ok)
	{
		m_impl->invalidate_sector_read_cache();
	}

	std::memset(write_buf.data(), 0, write_apdu.size());
	return ok;
}

pcsc_driver::mifare_value_result pcsc_driver::mifare_value_op(bool is_increment, u8 block, s32 operand)
{
	if (!m_impl || operand < 0)
	{
		return mifare_value_result::rejected;
	}

	std::lock_guard lock(m_impl->m_mutex);
	m_impl->invalidate_sector_block_on_write(block, true);
	m_impl->note_first_op_after_auth(false, block);
	if (!ensure_shared_card_locked())
	{
		m_impl->invalidate_sector_read_cache();
		return mifare_value_result::rejected;
	}

	m_impl->m_mifare_session_active = true;

	const u32 raw_val = static_cast<u32>(operand);
	const u8 v0 = static_cast<u8>(raw_val & 0xFF);
	const u8 v1 = static_cast<u8>((raw_val >> 8) & 0xFF);
	const u8 v2 = static_cast<u8>((raw_val >> 16) & 0xFF);
	const u8 v3 = static_cast<u8>((raw_val >> 24) & 0xFF);

	// uTrust Section 6.2.8: PAPDU_MIFARE_VALUE_BLK_OLD -> FF F0 00 <Blk> 06 <C0=Dec|C1=Inc> <Blk> <4B LE>
	const auto try_old_value_apdu = [&]() -> mifare_value_result
	{
		const std::array<u8, 11> apdu = {
			0xFF, 0xF0, 0x00, block, 0x06,
			static_cast<u8>(is_increment ? 0xC1 : 0xC0), block,
			v0, v1, v2, v3};
		const u16 sw = transmit_apdu_sw(apdu);
		if (sw == 0x9000)
		{
			return mifare_value_result::success;
		}
		if (sw == 0 || !is_reader_unsupported_sw(sw))
		{
			return mifare_value_result::rejected;
		}
		return mifare_value_result::unsupported;
	};

	// uTrust Section 6.2.9 / PC/SC Part 3 AMD1 Section 3.2.2.1.10: PAPDU_MIFARE_VALUE_BLK_NEW -> FF C2 00 03 ...
	const auto try_new_value_apdu = [&]() -> mifare_value_result
	{
		std::array<u8, 17> apdu_buf = {
			0xFF, 0xC2, 0x00, 0x03, 0x0B,
			static_cast<u8>(is_increment ? 0xA0 : 0xA1), 0x09,
			0x80, 0x01, block,
			0x81, 0x04, v0, v1, v2, v3,
			0x00};
		std::array<u8, 32> resp{};
		usz resp_len = 0;
		const auto tx_with_sw = [&](std::span<const u8> cmd, u16& out_sw) -> bool
		{
			const bool tx_ok = transmit_apdu_buf(cmd, resp, resp_len);
			out_sw = tx_ok ? extract_sw({resp.data(), resp_len}) : 0;
			return tx_ok;
		};

		u16 sw = 0;
		bool ok = tx_with_sw(apdu_buf, sw);
		if (ok && resp_len == 2 && sw == 0x6700)
		{
			ok = tx_with_sw(std::span<const u8>(apdu_buf.data(), 16), sw);
		}
		else if (ok && resp_len == 2 && (sw & 0xFF00) == 0x6C00)
		{
			apdu_buf[16] = static_cast<u8>(sw & 0xFF);
			ok = tx_with_sw(apdu_buf, sw);
		}

		if (!ok || resp_len < 2)
		{
			return mifare_value_result::rejected;
		}

		// Optional PCSC3-SUP2 status object: C0 03 <bad_obj> <inner_sw1> <inner_sw2>
		if (resp_len >= 7 && resp[0] == 0xC0 && resp[1] == 0x03)
		{
			const u16 inner_sw = static_cast<u16>((resp[3] << 8) | resp[4]);
			if (sw == 0x9000 && resp[2] == 0x00 && inner_sw == 0x9000)
			{
				return mifare_value_result::success;
			}
			if (inner_sw == 0x6A81)
			{
				return mifare_value_result::unsupported;
			}
			return mifare_value_result::rejected;
		}

		if (sw == 0x9000)
		{
			return mifare_value_result::success;
		}
		if (is_reader_unsupported_sw(sw))
		{
			return mifare_value_result::unsupported;
		}
		return mifare_value_result::rejected;
	};

	// Prefer PC/SC 2.0 / uTrust §6.2.9 PAPDU_MIFARE_VALUE_BLK_NEW (FF C2 00 03), which accurately reports
	// card/format errors via C0 03 TLV; fall back to §6.2.8 PAPDU_MIFARE_VALUE_BLK_OLD (FF F0) only if unsupported.
	const mifare_value_result res = try_new_value_apdu();
	const mifare_value_result final_res = (res == mifare_value_result::unsupported) ? try_old_value_apdu() : res;
	if (final_res != mifare_value_result::success)
	{
		m_impl->invalidate_sector_read_cache();
	}
	return final_res;
}

bool pcsc_driver::part3_pass_thru_locked(std::span<const u8> data, std::vector<u8>* response, bool allow_comp_write_phase1, bool* did_reset)
{
	if (response)
	{
		response->clear();
	}
	if (did_reset)
	{
		*did_reset = false;
	}
	if (data.empty() || data.size() > 255 || !ensure_shared_card_locked())
	{
		return false;
	}

	m_impl->m_mifare_session_active = true;
	m_impl->invalidate_sector_read_cache();
	const bool is_utrust = is_identiv_locked();

	// PAPDU_ISO14443_PART3_PASS_THRU (uTrust §6.2.11): FF EF P1(01=DiscardCRC) 00 Lc <Data>
	std::array<u8, 264> apdu_buf{};
	std::array<u8, 514> rx_buf{};

	const auto apdu = build_short_apdu(apdu_buf, 0xFF, 0xEF, 0x01, 0x00, data);
	usz rx_len = 0;
	const bool tx_ok = transmit_apdu_buf(apdu, rx_buf, rx_len);
	std::memset(apdu_buf.data(), 0, apdu.size());
	if (!tx_ok || rx_len == 0)
	{
		return false;
	}

	const std::span<const u8> rx_span(rx_buf.data(), rx_len);
	bool ok = false;

	// On Identiv uTrust, FF EF 01 00 returns raw PICC bytes directly without appending SW1 SW2
	// (e.g. 8B GET_VERSION, 16B READ, 1B 0x00 on card NAK, 0B / timeout on unsupported opcodes).
	if (is_utrust)
	{
		const u8 cmd = data[0];
		const bool allow_ul_ev1_1b = !m_impl->m_card_info_cached || m_impl->m_cached_card_info.is_ultralight();
		if (rx_len == 1)
		{
			const u8 byte0 = rx_buf[0];
			// Table 10 in MF0ULX1 §9.3 / ISO 14443-3: 4-bit NAK codes are 0x00, 0x01, 0x04, 0x05.
			const bool is_mifare_nak_nibble = (byte0 == 0x00 || byte0 == 0x01 || byte0 == 0x04 || byte0 == 0x05);
			// MF0ULX1 §10.10 / §10.11: CHECK_TEARING_EVENT (0x3E) returns 1B valid flag (0xBD);
			// VCSL (0x4B, 21B) returns 1B VCTID (default 0x05; 0x00/0x01 NAK if arg/CRC error).
			const bool is_valid_1b_reply = allow_ul_ev1_1b &&
			                               ((cmd == 0x3E && data.size() == 2 && data[1] <= 0x02 && !is_mifare_nak_nibble) ||
											   (cmd == 0x4B && data.size() == 21 && byte0 > 0x01));
			const bool is_two_phase_p1 = (data.size() == 2 && (cmd == 0xA0 || cmd == 0xC0 || cmd == 0xC1 || cmd == 0xC2));
			if (is_valid_1b_reply)
			{
				if (response)
				{
					response->assign(1, byte0);
				}
				ok = true;
			}
			else if (byte0 == 0x0A && (allow_comp_write_phase1 || !is_two_phase_p1))
			{
				ok = true; // 4-bit MIFARE ACK
			}
			else if (m_impl->m_card != 0)
			{
				// MF0ULX1 §8.4 Fig. 4: 4-bit NAK returns the PICC to IDLE/HALT; reset link so subsequent commands succeed.
				// Also reset if an incomplete 2-phase phase-1 (0xA0/0xC0/0xC1/0xC2 <Pg>) ACK leaves the PICC awaiting Phase-2 payload.
				reconnect_or_connect_locked();
				if (did_reset)
				{
					*did_reset = true;
				}
			}
		}
		else if (!(rx_len == 2 && is_reader_unsupported_sw(extract_sw(rx_span))))
		{
			if (response)
			{
				response->assign(rx_buf.begin(), rx_buf.begin() + rx_len);
			}
			ok = true;
		}
	}
	else if (extract_sw(rx_span) == 0x9000)
	{
		if (response && rx_len > 2)
		{
			response->assign(rx_buf.begin(), rx_buf.begin() + (rx_len - 2));
		}
		ok = true;
	}

	std::memset(rx_buf.data(), 0, std::min(rx_len, rx_buf.size()));
	return ok;
}

bool pcsc_driver::part3_pass_thru(std::span<const u8> data, std::vector<u8>& response)
{
	response.clear();
	if (!m_impl)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	return part3_pass_thru_locked(data, &response, false, nullptr);
}

bool pcsc_driver::ultralight_comp_write(u8 page, std::span<const u8> data)
{
	if (!m_impl || data.size() != 16)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!ensure_shared_card_locked() || !is_identiv_locked())
	{
		return false;
	}

	const std::array<u8, 2> phase1 = {0xA0, page};
	if (!part3_pass_thru_locked(phase1, nullptr, true, nullptr))
	{
		return false;
	}

	bool did_reset = false;
	if (part3_pass_thru_locked(data, nullptr, false, &did_reset))
	{
		return true;
	}

	// Ensure PICC exits Phase-2 if Phase-2 timed out without a 4-bit NAK reset
	if (!did_reset && m_impl->m_card != 0)
	{
		reconnect_or_connect_locked();
	}
	return false;
}

bool pcsc_driver::tcl_pass_thru(std::span<const u8> data, std::vector<u8>& response)
{
	response.clear();
	if (!m_impl || data.empty())
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	m_impl->invalidate_sector_read_cache();
	if (!ensure_shared_card_locked())
	{
		return false;
	}

	const bool is_utrust = is_identiv_locked();
	const auto clear_response = [&]() -> bool
	{
		if (!response.empty())
		{
			std::memset(response.data(), 0, response.size());
			response.clear();
		}
		return false;
	};

	const auto try_wrapped_tcl = [&]() -> bool
	{
		if (data.size() > 255)
		{
			return false;
		}
		std::array<u8, 261> apdu_buf{};
		const auto apdu = build_short_apdu(apdu_buf, 0xFF, 0xFE, 0x00, 0x00, data);
		const bool tx_ok = transmit_apdu_locked(apdu, response);
		std::memset(apdu_buf.data(), 0, apdu.size());
		if (tx_ok && !response.empty())
		{
			// Per uTrust §6.2.10 ("The card itself will send SW1, SW2"), return PICC status words directly
			// on Identiv without re-transmitting; only filter reader unsupported SW on unconfirmed readers.
			const bool is_reader_err = !is_utrust && data.size() >= 4 && response.size() == 2 && is_reader_unsupported_sw(extract_sw(response));
			if (!is_reader_err)
			{
				return true;
			}
		}
		return clear_response();
	};

	const auto try_direct_tcl = [&]() -> bool
	{
		if (data.size() >= 4 && transmit_apdu_locked(data, response) && response.size() >= 2)
		{
			return true;
		}
		return clear_response();
	};

	if (is_utrust)
	{
		return try_wrapped_tcl() || try_direct_tcl();
	}

	return try_direct_tcl() || try_wrapped_tcl();
}
