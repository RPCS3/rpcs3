#include "stdafx.h"
#include "pcsc_driver.h"
#include "util/endian.hpp"
#include "Utilities/StrUtil.h"
#include "Utilities/deferred_op.hpp"

#include <condition_variable>
#include <mutex>

LOG_CHANNEL(nfc_log, "NFC");

#if defined(_WIN32)

#ifndef NOMINMAX
#define NOMINMAX
#endif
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

#else // Linux / BSD: dynamically load libpcsclite

#include <dlfcn.h>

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
	constexpr pcsc_dword_t C_SHARE_EXCLUSIVE = SCARD_SHARE_EXCLUSIVE;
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

namespace
{
	using pcsc_context_t = long;
	using pcsc_handle_t = long;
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
	constexpr pcsc_dword_t C_SHARE_EXCLUSIVE = 1;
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
} // namespace

#endif

namespace
{
	constexpr pcsc_long_t C_E_CANCELLED = static_cast<pcsc_long_t>(0x80100002);
	constexpr pcsc_long_t C_E_INVALID_HANDLE = static_cast<pcsc_long_t>(0x80100003);
	constexpr pcsc_long_t C_E_INSUFFICIENT_BUFFER = static_cast<pcsc_long_t>(0x80100008);
	constexpr pcsc_long_t C_E_UNKNOWN_READER = static_cast<pcsc_long_t>(0x80100009);
	constexpr pcsc_long_t C_E_TIMEOUT = static_cast<pcsc_long_t>(0x8010000A);
	constexpr pcsc_long_t C_SHARING_VIOLATION = static_cast<pcsc_long_t>(0x8010000B);
	constexpr pcsc_long_t C_E_NO_SMARTCARD = static_cast<pcsc_long_t>(0x8010000C);
	constexpr pcsc_long_t C_E_PROTO_MISMATCH = static_cast<pcsc_long_t>(0x8010000F);
	constexpr pcsc_long_t C_E_NOT_READY = static_cast<pcsc_long_t>(0x80100010);
	constexpr pcsc_long_t C_E_SYSTEM_CANCELLED = static_cast<pcsc_long_t>(0x80100012);
	constexpr pcsc_long_t C_F_COMM_ERROR = static_cast<pcsc_long_t>(0x80100013);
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
	constexpr pcsc_long_t C_ERROR_DEVICE_NOT_CONNECTED = static_cast<pcsc_long_t>(0x0000048F);
	constexpr pcsc_long_t C_HRESULT_DEVICE_NOT_CONNECTED = static_cast<pcsc_long_t>(0x8007048F);

	constexpr bool is_recoverable_comm_error(pcsc_long_t ret)
	{
		return ret == C_E_UNKNOWN_READER ||
			ret == C_E_READER_UNAVAILABLE ||
			ret == C_E_SYSTEM_CANCELLED ||
			ret == C_F_COMM_ERROR ||
			ret == C_E_NO_SERVICE ||
			ret == C_E_SERVICE_STOPPED ||
			ret == C_NO_READERS ||
			ret == C_E_INVALID_HANDLE ||
			ret == C_E_COMM_DATA_LOST ||
			ret == C_ERROR_DEVICE_NOT_CONNECTED ||
			ret == C_HRESULT_DEVICE_NOT_CONNECTED;
	}
} // namespace

#if !defined(_WIN32) && !defined(__APPLE__)

namespace
{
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
			return C_E_NO_SERVICE;
		}
		const auto fn = api.*member;
		return fn ? fn(std::forward<Args>(args)...) : C_E_NO_SERVICE;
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
		if (data.size() > 255 || buf.size() < 5 + data.size())
		{
			return {};
		}
		buf[0] = cla;
		buf[1] = ins;
		buf[2] = p1;
		buf[3] = p2;
		buf[4] = ::narrow<u8>(data.size());
		if (!data.empty())
		{
			std::memcpy(buf.data() + 5, data.data(), data.size());
		}
		return {buf.data(), 5 + data.size()};
	}

	constexpr u16 extract_sw(std::span<const u8> rapdu)
	{
		return rapdu.size() >= 2 ? static_cast<u16>(read_from_ptr<be_t<u16>>(rapdu, rapdu.size() - 2)) : u16{0};
	}

	constexpr bool is_reader_unsupported_sw(u16 sw)
	{
		return sw == 0x6700 || sw == 0x6800 || sw == 0x6A81 || sw == 0x6B00 ||
		       sw == 0x6D00 || sw == 0x6E00 || sw == 0x6F00 || (sw & 0xFF00) == 0x6C00;
	}

	constexpr std::array<u8, 2> esc_rf_off{0x96, 0x00};
	constexpr std::array<u8, 2> esc_rf_on{0x96, 0x01};
	constexpr std::array<u8, 2> esc_rf_retries_on{0xA7, 0x00};  // uTrust Manual §6.3.4.9: Enable RNAK retries (reader default)
	constexpr std::array<u8, 2> esc_rf_retries_off{0xA7, 0x01}; // uTrust Manual §6.3.4.9: Disable RNAK retries (MaxRtyCOM == 0)
	constexpr u8 c2_proto_none = 0;
	constexpr u8 c2_proto_type_a_l3 = 1;
	constexpr u8 c2_proto_type_a_l4 = 2;
	constexpr u8 c2_proto_type_b_l4 = 3;
	constexpr u8 c2_proto_felica = 4;
	constexpr u8 c2_proto_type_a_l3_raw = 5;

	constexpr bool is_valid_felica_resp(std::span<const u8> resp, u8 expected_resp_code, usz min_len = 2) noexcept
	{
		return resp.size() >= min_len && resp[0] == resp.size() && resp[1] == expected_resp_code;
	}

	constexpr bool is_valid_felica_cmd_resp(std::span<const u8> cmd, std::span<const u8> resp) noexcept
	{
		if (cmd.size() < 2)
		{
			return false;
		}
		const u8 fcmd = cmd[1];
		usz min_len = 10; // JIS X 6319-4 minimum frame: Len(1) + RespCode(1) + IDm(8)
		switch (fcmd)
		{
		case 0x00:
			min_len = 18;
			break;
		case 0x02:
			min_len = (cmd.size() >= 11 && cmd[10] >= 1) ? (11 + static_cast<usz>(cmd[10]) * 2) : 11;
			break;
		case 0x04:
		case 0x0C:
			min_len = 11;
			break;
		case 0x06:
		case 0x08:
		case 0x0A:
			min_len = 12;
			break;
		case 0x10:
			min_len = 26;
			break;
		default:
			min_len = 10;
			break;
		}
		if (!is_valid_felica_resp(resp, static_cast<u8>(fcmd + 1), min_len))
		{
			return false;
		}
		switch (fcmd)
		{
		case 0x00:
			return resp.size() == 18 || resp.size() == 20;
		case 0x04:
			return resp.size() == 11;
		case 0x06:
			if (resp[10] == 0x00)
			{
				return resp.size() >= 13 && resp[12] >= 1 &&
					resp.size() == 13 + static_cast<usz>(resp[12]) * 16;
			}
			return resp.size() == 12;
		case 0x08:
			return resp.size() == 12;
		case 0x0C:
			return resp.size() == 11 + static_cast<usz>(resp[10]) * 2;
		default:
			return true;
		}
	}

	struct parsed_felica_rw
	{
		u8 num_services = 0;
		u8 num_blocks = 0;
		usz srv_offset = 0;
		usz srv_len = 0;
		usz blk_offset = 0;
		usz blk_len = 0;
		usz data_len = 0;
	};

	bool parse_felica_rw_frame(std::span<const u8> cmd, parsed_felica_rw& out) noexcept
	{
		if (cmd.size() < 12)
		{
			return false;
		}
		const u8 fcmd = cmd[1];
		const u8 num_services = cmd[10];
		constexpr usz srv_offset = 11;
		const usz srv_len = static_cast<usz>(num_services) * 2;
		if (num_services == 0 || num_services > 16 || cmd.size() <= srv_offset + srv_len)
		{
			return false;
		}
		const u8 num_blocks = cmd[srv_offset + srv_len];
		if (num_blocks == 0)
		{
			return false;
		}
		const usz blk_offset = srv_offset + srv_len + 1;
		usz blk_len = 0;
		usz scan = blk_offset;
		for (u8 b = 0; b < num_blocks; ++b)
		{
			if (scan >= cmd.size())
			{
				return false;
			}
			// JIS X 6319-4 Section 8.2.7: Bit 7 = 1 is 2-byte element, Bit 7 = 0 is 3-byte element
			const usz elem_sz = (cmd[scan] & 0x80) ? 2 : 3;
			if (elem_sz > cmd.size() - scan)
			{
				return false;
			}
			blk_len += elem_sz;
			scan += elem_sz;
		}
		const usz data_len = (fcmd == 0x08) ? static_cast<usz>(num_blocks) * 16 : 0;
		if (cmd.size() != blk_offset + blk_len + data_len)
		{
			return false;
		}
		out = {num_services, num_blocks, srv_offset, srv_len, blk_offset, blk_len, data_len};
		return true;
	}

	bool is_valid_felica_cmd_structure(std::span<const u8> cmd) noexcept
	{
		if (cmd.size() < 2)
		{
			return false;
		}
		switch (cmd[1])
		{
		case 0x00: // Polling (JIS X 6319-4: strictly 5 command bytes -> 6B with Len)
			return cmd.size() == 6;
		case 0x02: // Request Service (1..32 services)
		{
			if (cmd.size() < 11)
			{
				return false;
			}
			const u8 num_services = cmd[10];
			return num_services >= 1 && num_services <= 32 && cmd.size() == 11 + static_cast<usz>(num_services) * 2;
		}
		case 0x04: // Request Response
		case 0x0C: // Request System Code
			return cmd.size() == 10;
		case 0x06: // Read Without Encryption
		case 0x08: // Write Without Encryption
		{
			parsed_felica_rw parsed{};
			return parse_felica_rw_frame(cmd, parsed);
		}
		default:
			return true;
		}
	}

	inline usz append_ber_tlv(std::span<u8> dst, usz pos, u16 tag, std::span<const u8> val)
	{
		const usz tag_sz = (tag > 0xFF) ? 2u : 1u;
		const usz len_sz = (val.size() >= 0x80) ? 2u : 1u;
		if (val.size() > 255 || pos > dst.size() || tag_sz + len_sz + val.size() > dst.size() - pos)
		{
			return umax;
		}
		if (tag > 0xFF)
		{
			write_to_ptr<be_t<u16>>(dst, pos, tag);
			pos += 2;
		}
		else
		{
			dst[pos++] = static_cast<u8>(tag);
		}
		if (val.size() >= 0x80)
		{
			dst[pos++] = 0x81;
		}
		dst[pos++] = ::narrow<u8>(val.size());
		if (!val.empty())
		{
			std::memcpy(dst.data() + pos, val.data(), val.size());
			pos += val.size();
		}
		return pos;
	}

	// Host WinSCard / CCID timing and backoff bounds
	constexpr std::chrono::milliseconds open_unavailable_wait = 150ms;       // Transient DIRECT teardown wait during open()
	constexpr std::chrono::milliseconds transient_unavailable_wait = 40ms;   // First-tick OS settle wait on listed reader DIRECT teardown
	constexpr std::chrono::milliseconds direct_sharing_retry_budget = 120ms; // Bounded deadline for C_SHARING_VIOLATION retries
	constexpr std::chrono::milliseconds retry_backoff_init = 2ms;            // Initial retry delay (doubles up to per-path max)
	constexpr std::chrono::milliseconds direct_sharing_backoff_max = 12ms;
	constexpr std::chrono::milliseconds reconnect_throttle_interval = 500ms; // Cooldown between disconnected hotplug checks
	constexpr std::chrono::milliseconds unavailable_grace_period = 1000ms;   // Grace period before marking listed reader disconnected
	constexpr std::chrono::milliseconds rf_reconnect_backoff_max = 8ms;      // Max SCardReconnect poll step after RF ON (2->4->8 ms)
	constexpr std::chrono::milliseconds rf_reconnect_min_wait = 25ms;        // Minimum RF-ON presence wait budget
	constexpr std::chrono::milliseconds rf_reconnect_default_wait = 110ms;   // Default / open RF-ON reconnect budget
	constexpr std::chrono::milliseconds rf_power_cycle_wait = 85ms;          // Bounded RF-ON presence wait after power cycle
	constexpr std::chrono::milliseconds rf_on_total_budget = 155ms;          // Total RF-ON escape + reconnect budget
	constexpr std::chrono::milliseconds rf_power_cycle_off_dwell = 20ms;     // RF-OFF discharge dwell for PICC POR before RF ON
	constexpr std::chrono::milliseconds rf_power_cycle_cooldown = 800ms;     // Minimum interval between consecutive forced RF power cycles
	constexpr std::chrono::milliseconds failed_probe_backoff = 300ms;        // Debounce window suppressing duplicate failing cold probes on unchanged OS state
	constexpr std::chrono::milliseconds volatile_key_rf_off_expiry = 850ms;  // Margin below Windows CCID idle power-down timeout
	constexpr std::chrono::milliseconds retry_ipc_pace_threshold = 4ms;      // Skip extra sleep when a failing WinSCard call already blocked >= 4 ms

	inline std::chrono::milliseconds remaining_ms(steady_clock::time_point deadline, steady_clock::time_point now = steady_clock::now())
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

	struct pcsc_storage_atr_info
	{
		bool has_pcsc_rid = false;
		bool has_type_a = false;
		bool is_felica = false;
		bool is_type_b = false;
		bool is_mifare = false;
		bool set_iso14443_4 = false;
		bool sak_valid = false;
		u8 sak = 0x00;
		u16 atqa = 0x0000;
	};

	// Parses PC/SC Part 3 Contactless Storage Token ATR (3B 8x 80 01 ... RID A0 00 00 03 06 [Standard] [NN NN])
	pcsc_storage_atr_info parse_pcsc_storage_atr(std::span<const u8> atr, bool is_utrust)
	{
		pcsc_storage_atr_info out{};
		if (!is_pcsc_contactless_atr(atr))
		{
			return out;
		}

		static constexpr std::array<u8, 5> pcsc_rid = {0xA0, 0x00, 0x00, 0x03, 0x06};
		for (usz i = 4; i + pcsc_rid.size() + 3 <= atr.size(); ++i)
		{
			if (std::memcmp(&atr[i], pcsc_rid.data(), pcsc_rid.size()) != 0)
			{
				continue;
			}

			out.has_pcsc_rid = true;
			const u8 standard = atr[i + pcsc_rid.size()];
			if (standard == 0x11) // FeliCa standard (PC/SC Part 3 Section 3.1.3.2.3)
			{
				out.is_felica = true;
			}
			else if (standard >= 0x04 && standard <= 0x09) // ISO 14443 Type B standard (PC/SC Part 3 Supplemental Table 2)
			{
				out.is_type_b = true;
				if (!is_utrust && (standard == 0x06 || standard == 0x07 || standard == 0x09))
				{
					out.set_iso14443_4 = true;
				}
			}
			else if (standard >= 0x01 && standard <= 0x03) // ISO 14443 Type A standard (Parts 1, 2, 3)
			{
				out.has_type_a = true;
			}

			const usz nn_offset = i + pcsc_rid.size() + 1;
			if (nn_offset + 1 >= atr.size())
			{
				break;
			}

			const u16 card_name = read_from_ptr<be_t<u16>>(atr, nn_offset);
			switch (card_name)
			{
			case 0x0001: // MIFARE Classic 1K
				out.is_mifare = true;
				out.sak = 0x08;
				out.atqa = deduce_mifare_atqa_from_sak(0x08);
				out.sak_valid = true;
				break;
			case 0x0002: // MIFARE Classic 4K
				out.is_mifare = true;
				out.sak = 0x18;
				out.atqa = deduce_mifare_atqa_from_sak(0x18);
				out.sak_valid = true;
				break;
			case 0x0003: // MIFARE Ultralight
			case 0x003A: // MIFARE Ultralight C (PC/SC Part 3 Section 3.1.3.2.3)
				out.is_mifare = true;
				out.sak = 0x00;
				out.atqa = deduce_mifare_atqa_from_sak(0x00);
				out.sak_valid = true;
				break;
			case 0x0026: // MIFARE Mini
				out.is_mifare = true;
				out.sak = 0x09;
				out.atqa = deduce_mifare_atqa_from_sak(0x09);
				out.sak_valid = true;
				break;
			case 0x003B: // FeliCa
				out.is_felica = true;
				break;
			default:
				if (!out.is_felica && out.has_type_a)
				{
					out.is_mifare = true;
				}
				break;
			}
			break; // Only process the first RID match
		}
		return out;
	}

	inline void scrub_vec(std::vector<u8>& vec) noexcept
	{
		if (!vec.empty())
		{
			std::memset(vec.data(), 0, vec.size());
			vec.clear();
		}
	}

	template <typename Func>
	void scan_pcsc_readers(pcsc_context_t ctx, pcsc_long_t& out_ret, Func&& fn)
	{
		std::array<char, 1024> stack_buf{};
		std::vector<char> heap_buf;
		char* buf_ptr = stack_buf.data();
		pcsc_dword_t buf_cap = ::narrow<pcsc_dword_t>(stack_buf.size());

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
			const usz avail = static_cast<usz>(end - ptr);
			const usz nul = std::string_view(ptr, avail).find('\0');
			const usz len = (nul == std::string_view::npos) ? avail : nul;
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
	atomic_t<bool> m_blocking_status_wait{false};
	abort_token m_active_abort{};
	atomic_t<bool> m_is_open{false};
	bool m_reader_disconnected = false;
	steady_clock::time_point m_last_reconnect_attempt{};
	std::optional<steady_clock::time_point> m_unavailable_since;
	bool m_card_info_cached = false;
	card_info m_cached_card_info{};
	card_info m_info_scratch{};
	static constexpr std::array<std::vector<u8> card_info::*, 4> card_info_vec_fields = {
		&card_info::uid,
		&card_info::pmm,
		&card_info::historical_bytes,
		&card_info::ats,
	};
	std::array<u8, 36> m_cached_atr{};
	usz m_cached_atr_len = 0;
	std::array<u8, 36> m_scratch_atr{};
	usz m_scratch_atr_len = 0;
	pcsc_dword_t m_last_event_state = 0;
	pcsc_dword_t m_cached_event_state = 0;
	std::array<u8, 36> m_last_event_atr{};
	usz m_last_event_atr_len = 0;
	// Stationary OS card fingerprint preserved across SCARD_UNPOWER_CARD teardowns while the same physical card remains unmoved
	pcsc_dword_t m_last_known_event_counter = 0;
	std::array<u8, 36> m_last_known_atr{};
	usz m_last_known_atr_len = 0;
	bool m_last_known_proto_valid = false;
	bool m_last_known_is_felica = false;
	bool m_last_known_is_type_b = false;
	std::optional<steady_clock::time_point> m_last_failed_probe_time;
	std::optional<steady_clock::time_point> m_last_rf_power_cycle;
	bool m_mifare_session_active = false;
	bool m_rf_on_fresh_handle = false;
	bool m_pending_auth_reset = false;
	bool m_suppress_auth_reset_flush = false;
	bool m_reset_before_rf_off = false;
	std::optional<steady_clock::time_point> m_rf_off_since;
	std::optional<steady_clock::time_point> m_rf_on_deadline;
	pcsc_long_t m_last_transmit_ret = C_SUCCESS;
	bool m_reader_configured = false;
	bool m_reader_config_attempted_direct = false;
	bool m_reader_config_attempted_shared = false;
	bool m_ioctl_escape_supported = false;
	bool m_ioctl_escape_blocked = false;
	bool m_rf_switch_supported = false;
	bool m_rf_retries_enabled = false;
	std::optional<bool> m_rf_retries_applied;
	bool m_rf_retries_sync_attempted_direct = false;
	bool m_rf_retries_sync_attempted_shared = false;
	atomic_t<bool> m_rf_field_off{false};
	bool m_rf_power_cycling = false;
	atomic_t<bool> m_is_identiv{false};
	bool m_identiv_checked = false;
	atomic_t<bool> m_felica_lite_auth_locked{false};
	atomic_t<bool> m_session_uid_changed{false};
	enum class transparent_support : u8
	{
		unknown = 0,
		unsupported = 1,
		supported = 2,
	};
	transparent_support m_transparent_support = transparent_support::unknown;
	bool m_transparent_session_active = false;
	u8 m_transparent_proto = c2_proto_none;
	bool m_transparent_timer_before_le = false;
	bool m_ul_prefer_le4 = false;
	u8 m_generic_key_slot = 0xFF;
	// Volatile key state tracking currently loaded 3700F volatile RAM slot (bits 0..47: key, 48..55: slot, 56: valid),
	// plus the activation's initial key (m_preload_key_state) for preloading on InListPassiveTarget.
	static constexpr u64 volatile_key_payload_mask = 0x0000'FFFF'FFFF'FFFFULL;
	static constexpr u64 volatile_key_valid_bit = u64{1} << 56;
	atomic_t<u64> m_volatile_key_state{0};
	atomic_t<u64> m_preload_key_state{0};
	atomic_t<bool> m_activated_auth_seen{false};
	// Single-sector 48-byte read cache populated by PAPDU_MIFARE_READ_BINARY_SECTOR (FF B1, Manual §6.2.5)
	// Bits 0..2 track per-block validity for data blocks 0..2 of m_sector_cache_sector.
	u8 m_sector_cache_valid_mask = 0;
	u8 m_sector_cache_sector = 0;
	std::array<u8, 48> m_sector_cache_data{};
	bool m_cached_ats_queried = false;
	pcsc_dword_t m_handle_event_counter = 0;
	pcsc_dword_t m_card_share_mode = C_SHARE_EXCLUSIVE;
	atomic_t<bool> m_dirty_session{false};
	atomic_t<bool> m_has_card_handle{false};

	~impl()
	{
		invalidate_volatile_key_cache(true);
	}

	static constexpr u64 pack_volatile_key(u8 slot, std::span<const u8, 6> key) noexcept
	{
		return volatile_key_valid_bit |
			(static_cast<u64>(slot) << 48) |
			(static_cast<u64>(key[0]) << 40) |
			(static_cast<u64>(key[1]) << 32) |
			(static_cast<u64>(key[2]) << 24) |
			(static_cast<u64>(key[3]) << 16) |
			(static_cast<u64>(key[4]) << 8) |
			static_cast<u64>(key[5]);
	}

	bool match_volatile_key(std::span<const u8, 6> key, u8& out_slot) const noexcept
	{
		const u64 state = m_volatile_key_state.load();
		const u64 packed_key = pack_volatile_key(0, key);
		if ((state & volatile_key_valid_bit) == 0 ||
			((state ^ packed_key) & volatile_key_payload_mask) != 0)
		{
			return false;
		}
		out_slot = static_cast<u8>((state >> 48) & 0xFF);
		return true;
	}

	void set_card_handle(pcsc_handle_t handle) noexcept
	{
		m_card = handle;
		m_has_card_handle.release(handle != 0);
	}

	void clear_card_handle() noexcept
	{
		m_card = 0;
		m_handle_event_counter = 0;
		m_card_share_mode = C_SHARE_EXCLUSIVE;
		m_activated_auth_seen.release(false);
		m_dirty_session.release(false);
		m_has_card_handle.release(false);
	}

	void clear_transparent_session() noexcept
	{
		m_transparent_session_active = false;
		m_transparent_proto = c2_proto_none;
	}

	void set_shared_protocol(pcsc_dword_t active)
	{
		m_active_protocol = active;
		m_mifare_session_active = false;
		const bool is_shared = (active == C_PROTO_T0 || active == C_PROTO_T1);
		if (is_shared && m_handle_event_counter == 0)
		{
			m_handle_event_counter = m_last_event_state & 0xFFFF0000u;
		}
		else if (!is_shared)
		{
			m_handle_event_counter = 0;
		}
		m_dirty_session.release(is_shared);
		clear_transparent_session();
	}

	void invalidate_volatile_key_cache(bool forget_known = false) noexcept
	{
		m_volatile_key_state.release(0);
		if (forget_known)
		{
			m_preload_key_state.release(0);
			m_activated_auth_seen.release(false);
		}
	}

	void record_auth_success(u8 key_type, std::span<const u8, 6> key) noexcept
	{
		m_pending_auth_reset = false;
		if (!m_activated_auth_seen.exchange(true) ||
			(m_preload_key_state.load() & volatile_key_valid_bit) == 0)
		{
			m_preload_key_state.release(pack_volatile_key(key_type, key));
		}
	}

	pcsc_long_t connect_card_handle(pcsc_handle_t& out_handle, pcsc_dword_t& out_active) noexcept
	{
		// Prefer EXCLUSIVE share mode and fall back to SHARED if another PC/SC client already holds the card.
		pcsc_long_t ret = SCardConnect(m_context, m_reader_name.c_str(), C_SHARE_EXCLUSIVE, C_PROTO_T0 | C_PROTO_T1, &out_handle, &out_active);
		if (ret == C_SUCCESS)
		{
			m_card_share_mode = C_SHARE_EXCLUSIVE;
			return C_SUCCESS;
		}
		if (ret == C_SHARING_VIOLATION && !is_cancelled_or_aborted())
		{
			ret = SCardConnect(m_context, m_reader_name.c_str(), C_SHARE_SHARED, C_PROTO_T0 | C_PROTO_T1, &out_handle, &out_active);
			if (ret == C_SUCCESS)
			{
				m_card_share_mode = C_SHARE_SHARED;
			}
		}
		return ret;
	}

	pcsc_long_t reconnect_card_handle(pcsc_dword_t disp, pcsc_dword_t& out_active) noexcept
	{
		pcsc_long_t ret = SCardReconnect(m_card, m_card_share_mode, C_PROTO_T0 | C_PROTO_T1, disp, &out_active);
		if (ret == C_SHARING_VIOLATION && m_card_share_mode == C_SHARE_EXCLUSIVE && !is_cancelled_or_aborted())
		{
			ret = SCardReconnect(m_card, C_SHARE_SHARED, C_PROTO_T0 | C_PROTO_T1, disp, &out_active);
			if (ret == C_SUCCESS)
			{
				m_card_share_mode = C_SHARE_SHARED;
			}
		}
		return ret;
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

	void reset_config_state()
	{
		m_reader_configured = false;
		m_reader_config_attempted_direct = false;
		m_reader_config_attempted_shared = false;
		m_rf_retries_applied.reset();
		m_rf_retries_sync_attempted_direct = false;
		m_rf_retries_sync_attempted_shared = false;
		m_rf_on_deadline.reset();
		m_generic_key_slot = 0xFF;
	}

	static void copy_atr_buf(std::array<u8, 36>& dst, usz& dst_len, const u8* src, usz src_len) noexcept
	{
		const usz safe_len = (src && src_len > 0) ? std::min(src_len, dst.size()) : 0;
		if (dst_len > safe_len)
		{
			std::memset(dst.data() + safe_len, 0, dst_len - safe_len);
		}
		if (safe_len > 0)
		{
			std::memcpy(dst.data(), src, safe_len);
		}
		dst_len = safe_len;
	}

	static void clear_atr_buf(std::array<u8, 36>& buf, usz& len) noexcept
	{
		if (len > 0)
		{
			std::memset(buf.data(), 0, len);
			len = 0;
		}
	}

	std::span<const u8> cached_atr() const noexcept
	{
		return {m_cached_atr.data(), m_cached_atr_len};
	}

	std::span<const u8> scratch_atr() const noexcept
	{
		return {m_scratch_atr.data(), m_scratch_atr_len};
	}

	void set_last_event(pcsc_dword_t event_state, const u8* atr, usz raw_atr_len) noexcept
	{
		m_last_event_state = event_state;
		copy_atr_buf(m_last_event_atr, m_last_event_atr_len, atr, raw_atr_len);
	}

	void clear_event_cache()
	{
		m_cached_event_state = 0;
		clear_atr_buf(m_last_event_atr, m_last_event_atr_len);
	}

	void clear_known_fingerprint() noexcept
	{
		m_last_known_event_counter = 0;
		clear_atr_buf(m_last_known_atr, m_last_known_atr_len);
		m_last_known_proto_valid = false;
		m_last_known_is_felica = false;
		m_last_known_is_type_b = false;
		m_last_failed_probe_time.reset();
	}

	bool matches_known_fingerprint(pcsc_dword_t event_state, std::span<const u8> atr) const noexcept
	{
		const pcsc_dword_t counter = event_state & 0xFFFF0000u;
		return counter != 0 && counter == m_last_known_event_counter &&
			atr.size() == m_last_known_atr_len &&
			(atr.empty() || std::memcmp(atr.data(), m_last_known_atr.data(), atr.size()) == 0);
	}

	void record_known_fingerprint(pcsc_dword_t event_state, std::span<const u8> atr,
		bool proto_valid, bool is_felica, bool is_type_b, bool failed_probe) noexcept
	{
		const pcsc_dword_t counter = event_state & 0xFFFF0000u;
		const usz copy_len = std::min(atr.size(), m_last_known_atr.size());
		if (counter == 0 || (copy_len == 0 && !failed_probe))
		{
			return;
		}

		const bool same_fp = matches_known_fingerprint(event_state, atr.first(copy_len));
		m_last_known_event_counter = counter;
		if (!same_fp)
		{
			copy_atr_buf(m_last_known_atr, m_last_known_atr_len, atr.data(), copy_len);
			m_last_known_proto_valid = false;
		}

		if (proto_valid)
		{
			m_last_known_proto_valid = true;
			m_last_known_is_felica = is_felica;
			m_last_known_is_type_b = is_type_b;
		}

		if (failed_probe)
		{
			m_last_failed_probe_time = steady_clock::now();
		}
		else
		{
			m_last_failed_probe_time.reset();
		}
	}

	bool atr_changed_from_cached(std::span<const u8> atr) const noexcept
	{
		return !atr.empty() && m_cached_atr_len > 0 &&
			(atr.size() != m_cached_atr_len ||
			 std::memcmp(atr.data(), m_cached_atr.data(), atr.size()) != 0);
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

	bool is_cancelled_or_aborted()
	{
		return is_cancelled() || m_active_abort.triggered();
	}

	void wake_waiters_locked() noexcept
	{
		m_cancel_cv.notify_all();
		atomic_fence_seq_cst();
		if (m_context != 0 && m_blocking_status_wait.load())
		{
			SCardCancel(m_context);
		}
	}

	void reset_cancel_flag()
	{
		std::lock_guard cancel_lock(m_cancel_mutex);
		m_io_cancelled = false;
	}

	bool sleep_cancellable(std::chrono::milliseconds duration)
	{
		if (duration <= 0ms)
		{
			return !is_cancelled_or_aborted();
		}
		std::unique_lock cancel_lock(m_cancel_mutex);
		return !m_cancel_cv.wait_for(cancel_lock, duration, [this]()
		{
			return m_io_cancelled || m_active_abort.triggered();
		});
	}

	bool wait_while_unavailable(pcsc_reader_state_t& state, std::chrono::milliseconds wait_budget, pcsc_long_t& out_ret)
	{
		const auto wait_deadline = steady_clock::now() + wait_budget;
		while ((state.dwEventState & C_STATE_UNAVAILABLE) != 0)
		{
			const auto rem = remaining_ms(wait_deadline);
			if (rem <= 0ms)
			{
				break;
			}
			if (is_cancelled_or_aborted())
			{
				return false;
			}
			m_blocking_status_wait.store(true);
			atomic_fence_seq_cst();
			const bool cancelled = is_cancelled_or_aborted();
			if (!cancelled)
			{
				state.dwCurrentState = state.dwEventState & ~C_STATE_CHANGED;
				out_ret = SCardGetStatusChange(m_context, ::narrow<pcsc_dword_t>(rem.count()), &state, 1);
			}
			m_blocking_status_wait.release(false);
			if (cancelled || out_ret == C_E_CANCELLED || m_active_abort.triggered())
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

	bool wait_retry_step(steady_clock::time_point attempt_start, steady_clock::time_point deadline, std::chrono::milliseconds& backoff, std::chrono::milliseconds max_backoff)
	{
		const auto now = steady_clock::now();
		const auto rem = remaining_ms(deadline, now);
		if (rem <= 0ms || is_cancelled_or_aborted())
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
		m_rf_field_off.release(false);
		m_rf_power_cycling = false;
		m_last_rf_power_cycle.reset();
		m_is_identiv.release(false);
		m_identiv_checked = false;
		m_transparent_support = transparent_support::unknown;
		clear_transparent_session();
		m_transparent_timer_before_le = false;
		m_ul_prefer_le4 = false;
		m_last_transmit_ret = C_SUCCESS;
		m_cached_ats_queried = false;
		m_session_uid_changed.release(false);
		m_has_card_handle.release(m_card != 0);
		invalidate_volatile_key_cache();
		m_unavailable_since.reset();
		clear_known_fingerprint();
		clear_event_cache();
	}
};

void pcsc_driver::card_info::clear() noexcept
{
	assign_status(card_status{});
	system_code = 0xFFFF;
	atqa = 0x0000;
	for (const auto member : impl::card_info_vec_fields)
	{
		scrub_vec(this->*member);
	}
}

namespace
{
	std::mutex s_claimed_readers_mutex;
	std::unordered_map<std::string, const void*, fmt::string_hash, std::equal_to<>> s_claimed_readers;
}

pcsc_driver::pcsc_driver()
	: m_impl(std::make_unique<impl>())
{
}

pcsc_driver::~pcsc_driver()
{
	close();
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
		if (const auto it = s_claimed_readers.find(reader_name); it != s_claimed_readers.end())
		{
			if (it->second != m_impl.get())
			{
				nfc_log.error("PC/SC: Reader '%s' is already claimed; falling back to '%s'",
					reader_name, fake_reader_name);
				return false;
			}
		}
		else
		{
			s_claimed_readers.emplace(std::string(reader_name), m_impl.get());
		}
	}

	m_impl->m_reader_name = reader_name;

	const auto enter_hotplug_wait = [&]()
	{
		disconnect_card(false);
		m_impl->release_context();
		m_impl->m_last_event_state = 0;
		m_impl->m_reader_disconnected = true;
		m_impl->m_last_reconnect_attempt = steady_clock::now();
		m_impl->m_is_open.release(true);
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

	m_impl->set_last_event(probe_state.dwEventState, probe_state.rgbAtr,
		std::min<usz>(probe_state.cbAtr, sizeof(probe_state.rgbAtr)));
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
			m_impl->m_is_open.release(true);
			return true;
		}
	}

	m_impl->m_is_open.release(true);
	configure_reader_if_needed();
	// Never retain an idle DIRECT handle after configuration: Windows SCardGetStatusChange
	// reports SCARD_STATE_UNAVAILABLE whenever a DIRECT handle is held on an empty reader.
	disconnect_direct_locked();

	if (m_impl->m_reader_disconnected)
	{
		return true;
	}
	if (m_impl->m_context == 0)
	{
		return enter_hotplug_wait();
	}
	if (card_present && m_impl->has_card_protocol())
	{
		// Preserve open()'s fresh SHARED handle across the first ensure_card_info_locked call
		m_impl->m_rf_on_fresh_handle = true;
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
		? (steady_clock::now() + direct_sharing_retry_budget)
		: steady_clock::time_point{};
	auto backoff = retry_backoff_init;
	while (true)
	{
		const auto attempt_start = steady_clock::now();
		pcsc_handle_t handle = 0;
		ret = SCardConnect(
			m_impl->m_context,
			m_impl->m_reader_name.c_str(),
			C_SHARE_DIRECT,
			C_PROTO_UNDEFINED,
			&handle,
			&proto);
		if (ret == C_SUCCESS)
		{
			m_impl->set_card_handle(handle);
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

	m_impl->clear_card_handle();
	m_impl->m_active_protocol = C_PROTO_UNDEFINED;
	if (is_recoverable_comm_error(ret))
	{
		mark_reader_disconnected(ret);
	}
	return false;
}

void pcsc_driver::disconnect_handle_locked(disconnect_disposition disp)
{
	if (m_impl->m_transparent_session_active && m_impl->has_card_protocol())
	{
		end_transparent_session_locked();
	}
	m_impl->set_shared_protocol(C_PROTO_UNDEFINED);
	m_impl->m_rf_on_fresh_handle = false;
	m_impl->m_pending_auth_reset = false;
	m_impl->m_reset_before_rf_off = false;
	m_impl->invalidate_sector_read_cache();
	if (m_impl->m_card != 0)
	{
		pcsc_dword_t scard_disp = C_LEAVE_CARD;
		if (disp == disconnect_disposition::unpower_card)
		{
			// SCARD_UNPOWER_CARD clears Identiv volatile RAM key slot 0x01 along with PICC Crypto1 state
			m_impl->invalidate_volatile_key_cache();
			scard_disp = C_UNPOWER_CARD;
		}
		else if (disp == disconnect_disposition::reset_card)
		{
			scard_disp = C_RESET_CARD;
		}
		const pcsc_long_t ret = SCardDisconnect(m_impl->m_card, scard_disp);
		m_impl->clear_card_handle();
		if (disp != disconnect_disposition::leave && ret != C_SUCCESS && ret != C_W_REMOVED_CARD && !m_impl->m_reader_disconnected)
		{
			if (is_recoverable_comm_error(ret))
			{
				mark_reader_disconnected(ret);
			}
			else if (!m_impl->is_cancelled_or_aborted())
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
	if (!m_impl->has_card_protocol())
	{
		return false;
	}
	if (m_impl->m_transparent_session_active)
	{
		end_transparent_session_locked();
		if (!m_impl->has_card_protocol())
		{
			return false;
		}
	}

	// RESET_CARD clears link/session while keeping volatile RAM slot 0x01; UNPOWER_CARD physically clears Crypto1 auth and slot 0x01
	if (is_unpower)
	{
		m_impl->invalidate_volatile_key_cache();
		m_impl->m_activated_auth_seen.release(false);
	}
	pcsc_dword_t active = C_PROTO_UNDEFINED;
	const pcsc_long_t ret = m_impl->reconnect_card_handle(is_unpower ? C_UNPOWER_CARD : C_RESET_CARD, active);
	if (ret == C_SUCCESS && (active == C_PROTO_T0 || active == C_PROTO_T1))
	{
		m_impl->set_shared_protocol(active);
		if (is_unpower)
		{
			m_impl->m_dirty_session.release(false);
		}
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
		return m_impl->m_is_identiv.load();
	}

	if (m_impl->m_reader_name.empty())
	{
		return false;
	}

	// Hardware capability probe: READER_GET_IFDTYPE (Escape 0x12, uTrust Manual §6.3.3.3)
	if (m_impl->m_card != 0)
	{
		static constexpr std::array<u8, 1> ifd_cmd{0x12};
		std::array<u8, 16> ifd_resp{};
		usz ifd_len = 0;
		if (send_escape_buf(ifd_cmd, ifd_resp, ifd_len) && ifd_len == 2)
		{
			const u16 pid = read_from_ptr<le_t<u16>>(ifd_resp, 0);
			const bool looks_like_raw_sw =
				(ifd_resp[0] >= 0x60 && ifd_resp[0] <= 0x6F &&
					(ifd_resp[1] == 0x00 || ifd_resp[1] == 0x81 || ifd_resp[1] == 0x82 || ifd_resp[1] == 0x86)) ||
				(ifd_resp[0] == 0x90 && ifd_resp[1] == 0x00);
			if (pid != 0x0000 && pid != 0xFFFF && !looks_like_raw_sw)
			{
				m_impl->m_is_identiv.release(true);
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

	if (is_identiv_locked())
	{
		const bool is_shared = m_impl->has_card_protocol();
		bool& attempted = is_shared ? m_impl->m_reader_config_attempted_shared : m_impl->m_reader_config_attempted_direct;
		if (attempted)
		{
			return;
		}
		attempted = true;

		// Enable FeliCa (212/424 kbps) polling alongside default Type A + Type B (uTrust Manual Section 6.3.4.4)
		// Bitmask 0x63 = Type A (0x01) | Type B (0x02) | FeliCa 212 (0x20) | FeliCa 424 (0x40)
		static constexpr std::array<u8, 3> cmd_set_type{0x95, 0xFF, 0x63};
		std::array<u8, 8> resp{};
		usz resp_len = 0;
		if (send_escape_buf(cmd_set_type, resp, resp_len))
		{
			m_impl->m_reader_configured = true;
			sync_rf_retries_locked(true);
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
		if (!m_impl->m_reader_disconnected && !m_impl->m_ioctl_escape_blocked && m_impl->m_ioctl_escape_supported)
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
					m_impl->m_rf_field_off.release(false);
				}
			}
		}
	}
	else if (m_impl->has_card_protocol())
	{
		m_impl->m_reader_configured = true;
	}
}

void pcsc_driver::sync_rf_retries_locked(bool defer_without_card)
{
	if (!m_impl || !is_open() || m_impl->m_reader_disconnected || !is_identiv_locked())
	{
		return;
	}
	if (m_impl->m_rf_retries_applied && *m_impl->m_rf_retries_applied == m_impl->m_rf_retries_enabled)
	{
		return;
	}

	const bool is_shared = m_impl->has_card_protocol();
	if (m_impl->m_ioctl_escape_blocked && !is_shared && defer_without_card)
	{
		return;
	}
	bool& attempted = is_shared ? m_impl->m_rf_retries_sync_attempted_shared : m_impl->m_rf_retries_sync_attempted_direct;
	if (attempted)
	{
		return;
	}
	attempted = true;

	// CNTLESS_CONTROL_RETRIES (uTrust Manual §6.3.4.9): 0x00 enables RNAK retries (default), 0x01 disables (MaxRtyCOM == 0).
	const std::span<const u8> cmd = m_impl->m_rf_retries_enabled ? esc_rf_retries_on : esc_rf_retries_off;
	std::array<u8, 8> resp{};
	usz resp_len = 0;
	if (send_escape_buf(cmd, resp, resp_len))
	{
		m_impl->m_rf_retries_applied = m_impl->m_rf_retries_enabled;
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
	invalidate_card_cache();
	m_impl->invalidate_volatile_key_cache(true);
	disconnect_card(false);
	m_impl->release_context();

	if (!was_disconnected)
	{
		nfc_log.error("PC/SC: Reader '%s' disconnected (0x%08X); waiting for reconnect",
			m_impl->m_reader_name, static_cast<u32>(ret));
	}

	m_impl->m_last_reconnect_attempt = steady_clock::now();
}

void pcsc_driver::close()
{
	if (!m_impl)
	{
		return;
	}

	std::lock_guard lock(m_impl->m_mutex);
	// Restore contactless RF field and reader RNAK retry default (Escape 0xA7 00) before marking closed
	if (is_open() && !m_impl->m_reader_disconnected)
	{
		if (m_impl->m_rf_field_off.load())
		{
			set_rf_field_locked(true, false);
		}
		if (m_impl->m_rf_retries_applied && !*m_impl->m_rf_retries_applied)
		{
			m_impl->m_rf_retries_enabled = true;
			m_impl->m_rf_retries_sync_attempted_direct = false;
			m_impl->m_rf_retries_sync_attempted_shared = false;
			sync_rf_retries_locked(true);
		}
	}
	m_impl->m_is_open.release(false);
	if (!m_impl->m_reader_name.empty())
	{
		std::lock_guard claim_lock(s_claimed_readers_mutex);
		const auto it = s_claimed_readers.find(m_impl->m_reader_name);
		if (it != s_claimed_readers.end() && it->second == m_impl.get())
		{
			s_claimed_readers.erase(it);
		}
	}
	if (m_impl->m_mifare_session_active)
	{
		unpower_card_locked();
	}
	else
	{
		disconnect_card(false);
	}
	m_impl->invalidate_volatile_key_cache(true);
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
	m_impl->wake_waiters_locked();
}

void pcsc_driver::abort_active_wait()
{
	if (!m_impl)
	{
		return;
	}

	std::lock_guard cancel_lock(m_impl->m_cancel_mutex);
	m_impl->wake_waiters_locked();
}

bool pcsc_driver::is_open() const
{
	return m_impl && m_impl->m_is_open.load();
}

bool pcsc_driver::has_card_handle() const noexcept
{
	return m_impl && m_impl->m_has_card_handle.load();
}

bool pcsc_driver::has_dirty_session() const noexcept
{
	return m_impl && m_impl->m_dirty_session.load();
}

bool pcsc_driver::consume_session_uid_changed() noexcept
{
	return m_impl && m_impl->m_session_uid_changed.exchange(false);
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
		const auto now = steady_clock::now();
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
		m_impl->clear_transparent_session();
		if (m_impl->m_active_protocol != C_PROTO_UNDEFINED)
		{
			disconnect_card(false);
		}
		else
		{
			invalidate_card_cache();
		}
	};

	if (ret == C_SUCCESS && (state.dwEventState & C_STATE_UNAVAILABLE) != 0)
	{
		// Windows reports SCARD_STATE_UNAVAILABLE transiently during DIRECT / UNPOWER teardown
		// on a listed reader, or persistently if a reader disappears leaving a zombie OS interface.
		const auto now = steady_clock::now();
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

	if (ret == C_SUCCESS)
	{
		if ((state.dwEventState & C_STATE_UNKNOWN) != 0)
		{
			mark_reader_disconnected(static_cast<s64>(C_E_READER_UNAVAILABLE));
			return false;
		}
		m_impl->m_unavailable_since.reset();
		m_impl->set_last_event(state.dwEventState, state.rgbAtr,
			std::min<usz>(state.cbAtr, sizeof(state.rgbAtr)));

		const bool present = (state.dwEventState & C_STATE_PRESENT) != 0;
		if (!present)
		{
			m_impl->clear_known_fingerprint();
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
		else
		{
			const std::span<const u8> live_atr(m_impl->m_last_event_atr.data(), m_impl->m_last_event_atr_len);
			if (m_impl->m_last_known_event_counter != 0 &&
				!m_impl->matches_known_fingerprint(state.dwEventState, live_atr))
			{
				m_impl->clear_known_fingerprint();
			}
			if (m_impl->m_card_info_cached)
			{
				// Invalidate cached card info immediately if the OS event counter or ATR indicates a quick card swap
				const bool counter_changed = (m_impl->m_cached_event_state & 0xFFFF0000u) != 0 &&
					(state.dwEventState & 0xFFFF0000u) != (m_impl->m_cached_event_state & 0xFFFF0000u);
				const bool atr_changed = m_impl->atr_changed_from_cached(live_atr);
				if (counter_changed || atr_changed)
				{
					m_impl->clear_transparent_session();
					disconnect_card(false);
				}
			}
		}
		return present;
	}

	// Reader may have been unplugged or USB communication disrupted
	m_impl->m_last_event_state = 0;
	if (is_recoverable_comm_error(ret))
	{
		mark_reader_disconnected(ret);
	}
	else
	{
		m_impl->clear_transparent_session();
		disconnect_card(false);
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
	pcsc_dword_t rlen = ::narrow<pcsc_dword_t>(rname.size());
	pcsc_dword_t state = 0;
	pcsc_dword_t proto = 0;
	std::array<u8, 36> atr{};
	pcsc_dword_t atrlen = ::narrow<pcsc_dword_t>(atr.size());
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

	m_impl->m_last_event_state = 0;
	if (status_ret != C_SUCCESS && is_recoverable_comm_error(status_ret))
	{
		mark_reader_disconnected(status_ret);
		return live_handle_status::reader_disconnected;
	}
	m_impl->clear_transparent_session();
	disconnect_card(false);
	return live_handle_status::swapped_or_absent;
}

bool pcsc_driver::connect_card_locked(u8* out_atr, usz* out_atr_len, bool* out_status_queried, u8 max_passive_retries)
{
	if (out_atr_len)
	{
		*out_atr_len = 0;
	}
	if (out_status_queried)
	{
		*out_status_queried = false;
	}
	if (!m_impl || m_impl->m_reader_name.empty() || m_impl->m_reader_disconnected ||
		m_impl->is_cancelled_or_aborted() || !m_impl->ensure_context())
	{
		return false;
	}

	m_impl->m_session_uid_changed.release(false);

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
		m_impl->m_rf_on_deadline.reset();
		m_impl->set_shared_protocol(active_proto);
		return true;
	};
	const auto fail_connect = [&](pcsc_long_t err_ret) -> bool
	{
		m_impl->clear_card_handle();
		m_impl->set_shared_protocol(C_PROTO_UNDEFINED);
		if (is_recoverable_comm_error(err_ret))
		{
			mark_reader_disconnected(err_ret);
		}
		return false;
	};

	const auto try_connect_shared = [&](pcsc_dword_t& out_active, pcsc_long_t& out_ret) -> bool
	{
		const auto now = steady_clock::now();
		auto retry_budget = direct_sharing_retry_budget;
		if (m_impl->m_rf_on_deadline)
		{
			const auto rem = remaining_ms(*m_impl->m_rf_on_deadline, now);
			if (rem > 0ms)
			{
				retry_budget = std::min(retry_budget, rem);
			}
			else
			{
				retry_budget = 0ms;
				m_impl->m_rf_on_deadline.reset();
			}
		}
		const auto deadline = now + retry_budget;
		auto backoff = retry_backoff_init;
		while (!m_impl->is_cancelled_or_aborted())
		{
			const auto attempt_start = steady_clock::now();
			out_active = C_PROTO_UNDEFINED;
			pcsc_handle_t handle = 0;
			out_ret = m_impl->connect_card_handle(handle, out_active);
			if (out_ret == C_SUCCESS)
			{
				m_impl->set_card_handle(handle);
				return true;
			}
			if (out_ret != C_SHARING_VIOLATION || !m_impl->wait_retry_step(attempt_start, deadline, backoff, direct_sharing_backoff_max))
			{
				return false;
			}
		}
		return false;
	};

	pcsc_dword_t active = C_PROTO_UNDEFINED;
	pcsc_long_t ret = C_SUCCESS;
	if (try_connect_shared(active, ret))
	{
		return finish_connect(active);
	}
	if (m_impl->is_cancelled_or_aborted())
	{
		return fail_connect(ret);
	}

	// Strictly honor RC-S620/S §8.2.4 / PN533 §8.4.5 MxRtyPassiveActivation == 0 (single try, no in-command retry);
	// trigger synchronous RF power-cycle recovery only when internal passive retries are permitted.
	const bool is_unresponsive = (ret == C_W_UNRESPONSIVE_CARD || ret == C_W_RESET_CARD || ret == C_E_NOT_TRANSACTED);
	if (is_unresponsive && max_passive_retries > 0 &&
		!m_impl->m_rf_field_off.load() && !m_impl->m_rf_power_cycling &&
		(!m_impl->m_last_rf_power_cycle ||
		 (steady_clock::now() - *m_impl->m_last_rf_power_cycle >= rf_power_cycle_cooldown)) &&
		is_card_present() && !m_impl->is_cancelled_or_aborted() && rf_power_cycle_locked())
	{
		if (m_impl->has_card_protocol())
		{
			return finish_connect(m_impl->m_active_protocol);
		}
		if (!m_impl->is_cancelled_or_aborted() && try_connect_shared(active, ret))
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

void pcsc_driver::unpower_card_locked()
{
	invalidate_card_cache();
	disconnect_handle_locked(disconnect_disposition::unpower_card);
}

void pcsc_driver::unpower_card()
{
	if (!m_impl)
	{
		return;
	}

	std::lock_guard lock(m_impl->m_mutex);
	invalidate_card_cache();
	if (m_impl->has_card_protocol() && !m_impl->m_reader_disconnected)
	{
		const bool already_unpowered =
			!m_impl->m_dirty_session.load() &&
			!m_impl->m_mifare_session_active &&
			!m_impl->m_pending_auth_reset &&
			(m_impl->m_volatile_key_state.load() & impl::volatile_key_valid_bit) == 0;
		if (already_unpowered)
		{
			return;
		}
		// Reset PICC/Crypto1 state in-place across Standby while keeping the card handle open.
		reconnect_card_locked(disconnect_disposition::unpower_card);
		return;
	}
	unpower_card_locked();
}

void pcsc_driver::release_target(bool reset_auth)
{
	if (!m_impl)
	{
		return;
	}

	std::lock_guard lock(m_impl->m_mutex);
	m_impl->invalidate_sector_read_cache();
	m_impl->m_session_uid_changed.release(false);
	if (m_impl->m_card == 0)
	{
		m_impl->m_mifare_session_active = false;
		m_impl->m_pending_auth_reset = false;
		return;
	}

	if (m_impl->m_transparent_session_active && !is_identiv_locked())
	{
		end_transparent_session_locked();
	}

	if (reset_auth)
	{
		// Defer hardware Crypto1 unpower until a non-auth card command executes (MIFARE FF 86 natively re-keys the sector).
		m_impl->m_mifare_session_active = false;
		m_impl->m_pending_auth_reset = true;
		m_impl->m_dirty_session.release(true);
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
	m_impl->m_felica_lite_auth_locked.release(false);
	m_impl->m_ul_prefer_le4 = false;
	m_impl->m_card_info_cached = false;
	m_impl->m_cached_ats_queried = false;
	m_impl->m_cached_card_info.clear();
	m_impl->m_info_scratch.clear();
	impl::clear_atr_buf(m_impl->m_cached_atr, m_impl->m_cached_atr_len);
	impl::clear_atr_buf(m_impl->m_scratch_atr, m_impl->m_scratch_atr_len);
	m_impl->clear_event_cache();
}

pcsc_driver::card_status pcsc_driver::get_card_status(bool verify_presence)
{
	if (!m_impl)
	{
		return {};
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!is_open() || !ensure_card_info_locked(verify_presence, false, false, false))
	{
		return {};
	}
	return m_impl->m_cached_card_info.snapshot();
}

pcsc_driver::card_status pcsc_driver::get_cached_card_status() const
{
	if (!m_impl)
	{
		return {};
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!is_open() || m_impl->m_reader_disconnected ||
		!m_impl->has_card_protocol() || !m_impl->m_card_info_cached || !m_impl->m_cached_card_info.present)
	{
		return {};
	}
	return m_impl->m_cached_card_info.snapshot();
}

bool pcsc_driver::verify_active_target_uid(std::span<const u8> expected_uid)
{
	if (!m_impl || expected_uid.empty())
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!is_open() || !ensure_card_info_locked(true, false, false, true))
	{
		return false;
	}

	const auto& live_uid = m_impl->m_cached_card_info.uid;
	return live_uid.size() == expected_uid.size() &&
		std::memcmp(live_uid.data(), expected_uid.data(), expected_uid.size()) == 0;
}

bool pcsc_driver::get_card_info(card_info& out_info, bool require_felica_pmm, bool require_ats,
	u8 max_passive_retries, card_tech_filter tech_filter, abort_token abort)
{
	if (!m_impl)
	{
		out_info.clear();
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!is_open() || !ensure_card_info_locked(true, require_felica_pmm, require_ats, true, max_passive_retries, tech_filter, abort))
	{
		out_info.clear();
		return false;
	}

	card_info& src = m_impl->m_cached_card_info;
	if (require_felica_pmm && src.is_felica && src.pmm.empty())
	{
		populate_felica_pmm_locked(src, !is_identiv_locked());
	}
	if (require_ats && src.is_iso14443_4 && !m_impl->m_cached_ats_queried)
	{
		populate_iso14443_4_ats_locked(src, m_impl->cached_atr(), !src.is_type_b, false, false);
		m_impl->m_cached_ats_queried = true;
	}
	out_info.assign_status(src.snapshot());
	out_info.system_code = src.system_code;
	out_info.atqa = src.atqa;
	for (const auto member : impl::card_info_vec_fields)
	{
		auto& dst = out_info.*member;
		const auto& svec = src.*member;
		if (dst != svec)
		{
			if (dst.size() > svec.size())
			{
				std::memset(dst.data() + svec.size(), 0, dst.size() - svec.size());
			}
			dst.assign(svec.begin(), svec.end());
		}
	}
	return true;
}

bool pcsc_driver::check_mifare_auth_uid(std::span<const u8> auth_uid)
{
	if (auth_uid.size() != 4 || !m_impl)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!is_open())
	{
		return false;
	}
	if (!m_impl->m_card_info_cached || m_impl->m_cached_card_info.uid.size() < 4)
	{
		// Query PC/SC presence when no UID is cached; active sessions rely on in-session UID verification.
		if (!is_card_present())
		{
			return false;
		}
		if (!m_impl->m_card_info_cached || m_impl->m_cached_card_info.uid.size() < 4)
		{
			return true;
		}
	}

	const auto& uid = m_impl->m_cached_card_info.uid;
	const usz uid_off = (uid.size() >= 7) ? 3u : 0u;
	return std::memcmp(auth_uid.data(), uid.data() + uid_off, 4) == 0;
}

bool pcsc_driver::populate_felica_pmm_locked(card_info& info, bool allow_le_retry)
{
	if (!is_identiv_locked())
	{
		static constexpr std::array<u8, 6> pol_cmd{0x06, 0x00, 0xFF, 0xFF, 0x01, 0x00};
		std::array<u8, 32> pol_resp{};
		usz pol_len = 0;
		const bool ok = transceive_transparent_locked(c2_proto_felica, pol_cmd, pol_resp, pol_len) &&
			is_valid_felica_resp(std::span<const u8>(pol_resp.data(), pol_len), 0x01, 18);
		if (ok)
		{
			info.uid.assign(pol_resp.begin() + 2, pol_resp.begin() + 10);
			info.pmm.assign(pol_resp.begin() + 10, pol_resp.begin() + 18);
			if (pol_len >= 20)
			{
				info.system_code = read_from_ptr<be_t<u16>>(pol_resp, 18);
			}
		}
		if (pol_len > 0)
		{
			std::memset(pol_resp.data(), 0, std::min(pol_len, pol_resp.size()));
		}
		return ok;
	}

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
			info.system_code = read_from_ptr<be_t<u16>>(reqc_resp, 16);
		}
		return true;
	}
	return false;
}

void pcsc_driver::populate_iso14443_4_ats_locked(card_info& info, std::span<const u8> atr, bool is_type_a, bool is_pcsc_storage, bool allow_reset_recovery)
{
	const bool is_utrust = is_identiv_locked();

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
		if (!try_escape_93() && allow_reset_recovery)
		{
			reconnect_or_connect_locked();
			if (m_impl->has_card_protocol())
			{
				try_escape_93();
			}
		}
	}

	// Method 2: Parse directly from ATR (uTrust Manual Section 5.3.3.2 / PC/SC Part 3 Section 3.1.3.2.3)
	if (info.historical_bytes.empty() && is_pcsc_contactless_atr(atr))
	{
		const u8 num_hb = atr[1] & 0x0F;
		if (num_hb > 0 && atr.size() >= usz{4} + num_hb)
		{
			info.historical_bytes.assign(atr.begin() + 4, atr.begin() + 4 + num_hb);
		}
	}

	// Method 3 (Generic PC/SC Part 3 §3.2.2.1.3): Query GET DATA Historical Bytes (FF CA 01 00 00) when ATR lacked them
	if (!is_utrust && info.historical_bytes.empty() && info.ats.empty())
	{
		std::array<u8, 6> hist_apdu{0xFF, 0xCA, 0x01, 0x00, 0x00, 0x00};
		std::array<u8, 260> hist_rx{};
		usz hist_len = 0;
		if (transmit_apdu_le_retry_locked(hist_apdu, 5, hist_rx, hist_len, false) == 0x9000 && hist_len > 2)
		{
			info.historical_bytes.assign(hist_rx.begin(), hist_rx.begin() + (hist_len - 2));
		}
		if (hist_len > 0)
		{
			std::memset(hist_rx.data(), 0, std::min(hist_len, hist_rx.size()));
		}
	}

	// Non-Identiv Type B fallback when card ATR lacks PC/SC RID 0x04..0x09: probe PCSC3-SUP2 Switch Protocol Type B once
	if (!is_utrust && !is_pcsc_storage && !info.is_type_b && !info.is_mifare && !info.is_felica &&
		is_pcsc_contactless_atr(atr) && info.historical_bytes.size() >= 7 && info.historical_bytes.size() <= 8)
	{
		if (ensure_transparent_session_locked(c2_proto_type_b_l4))
		{
			info.is_type_b = true;
			info.sak_valid = false;
		}
		end_transparent_session_locked();
	}
}

bool pcsc_driver::ensure_card_info_locked(bool verify_presence, bool require_felica_pmm, bool require_ats, bool require_event_counter_check,
	u8 max_passive_retries, card_tech_filter tech_filter, abort_token abort)
{
	if (!m_impl)
	{
		return false;
	}

	m_impl->m_session_uid_changed.release(false);
	const abort_token prev_abort = (abort.aborted_seq != nullptr) ? std::exchange(m_impl->m_active_abort, abort) : m_impl->m_active_abort;
	const utils::deferred_op restore_abort([this, prev_abort]() noexcept { m_impl->m_active_abort = prev_abort; });
	if (m_impl->is_cancelled_or_aborted())
	{
		return false;
	}

	// Return validated cached card info when verify_presence is false.
	if (!verify_presence && !m_impl->m_reader_disconnected &&
		m_impl->has_card_protocol() && m_impl->m_card_info_cached && m_impl->m_cached_card_info.present)
	{
		return true;
	}

	const bool prev_suppress = std::exchange(m_impl->m_suppress_auth_reset_flush, true);
	const utils::deferred_op restore_suppress([this, prev_suppress]() noexcept { m_impl->m_suppress_auth_reset_flush = prev_suppress; });
	const bool fresh_rf_handle = std::exchange(m_impl->m_rf_on_fresh_handle, false);

	std::array<u8, 36> atr_buf{};
	usz atr_len = 0;
	bool status_queried = false;
	bool skip_cold_status = false;

	const auto enable_escape_first_fast_path = [&]()
	{
		// Skip redundant SCardStatus when Escape 0xDA can identify the card directly on Identiv readers;
		// falls back below via probe_live_card_handle_locked() for T=CL / Type B ATR parsing or empty UID.
		skip_cold_status = true;
		status_queried = true;
		if (m_impl->m_last_event_atr_len > 0)
		{
			atr_len = std::min(m_impl->m_last_event_atr_len, atr_buf.size());
			std::memcpy(atr_buf.data(), m_impl->m_last_event_atr.data(), atr_len);
		}
	};

	if (fresh_rf_handle && !m_impl->m_reader_disconnected && m_impl->has_card_protocol() &&
		!m_impl->m_card_info_cached && is_identiv_locked())
	{
		enable_escape_first_fast_path();
	}

	if (!skip_cold_status)
	{
		// Single-roundtrip SCardStatus presence check on active SHARED handles when OS event counter checks
		// are not requested (active session status) or unavailable (RF-ON 0xDA bypass / non-Windows PC/SC).
		if (!m_impl->m_reader_disconnected && m_impl->has_card_protocol() &&
			m_impl->m_card_info_cached && m_impl->m_cached_card_info.present &&
			(!require_event_counter_check || (m_impl->m_cached_event_state & 0xFFFF0000u) == 0))
		{
			const live_handle_status live = probe_live_card_handle_locked(atr_buf.data(), &atr_len);
			if (live == live_handle_status::reader_disconnected)
			{
				return false;
			}
			if (live == live_handle_status::alive)
			{
				if (m_impl->m_cached_atr_len == 0 && atr_len > 0)
				{
					impl::copy_atr_buf(m_impl->m_cached_atr, m_impl->m_cached_atr_len, atr_buf.data(), atr_len);
				}
				return true;
			}
		}

		if (!is_card_present())
		{
			disconnect_card(false);
			return false;
		}
		if (m_impl->is_cancelled_or_aborted())
		{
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

		if (m_impl->has_card_protocol())
		{
			// Disconnect a warm shared handle immediately if the OS event counter indicates card swap/removal
			const pcsc_dword_t cur_counter = m_impl->m_last_event_state & 0xFFFF0000u;
			if (m_impl->m_handle_event_counter != 0 && cur_counter != 0 && cur_counter != m_impl->m_handle_event_counter)
			{
				disconnect_card(false);
			}
		}

		// Pre-filter RF modulation mismatches from live OS ATR / stationary card fingerprint
		const std::span<const u8> live_atr(m_impl->m_last_event_atr.data(), m_impl->m_last_event_atr_len);
		const auto is_tech_incompatible = [tech_filter](bool is_type_a_card, bool is_felica_card, bool is_type_b_card) noexcept
		{
			return (tech_filter == card_tech_filter::felica && (is_type_a_card || is_type_b_card) && !is_felica_card) ||
				(tech_filter == card_tech_filter::type_a && (is_felica_card || is_type_b_card)) ||
				(tech_filter == card_tech_filter::type_b && !is_type_b_card && (is_type_a_card || is_felica_card));
		};

		if (tech_filter != card_tech_filter::any && !live_atr.empty())
		{
			const bool is_utrust = is_identiv_locked();
			const auto atr_pre = parse_pcsc_storage_atr(live_atr, is_utrust);
			// uTrust Manual §5.3.3.1-§5.3.3.2: FeliCa uses PC/SC Storage ATR (RID A0 00 00 03 06);
			// ISO 14443-4 T=CL Type A/B uses historical/ATQB bytes without RID.
			const bool non_rid_cl_on_felica_poll =
				is_utrust && tech_filter == card_tech_filter::felica &&
				is_pcsc_contactless_atr(live_atr) && !atr_pre.has_pcsc_rid;
			if (non_rid_cl_on_felica_poll ||
				(atr_pre.has_pcsc_rid && is_tech_incompatible(atr_pre.has_type_a, atr_pre.is_felica, atr_pre.is_type_b)))
			{
				return false;
			}
		}

		if (!m_impl->has_card_protocol())
		{
			if (m_impl->matches_known_fingerprint(m_impl->m_last_event_state, live_atr))
			{
				if (tech_filter != card_tech_filter::any && m_impl->m_last_known_proto_valid &&
					is_tech_incompatible(!m_impl->m_last_known_is_felica && !m_impl->m_last_known_is_type_b, m_impl->m_last_known_is_felica, m_impl->m_last_known_is_type_b))
				{
					return false;
				}

				if (m_impl->m_last_failed_probe_time &&
					(steady_clock::now() - *m_impl->m_last_failed_probe_time) < failed_probe_backoff)
				{
					return false;
				}
			}

			if (!connect_card_locked(atr_buf.data(), &atr_len, &status_queried, max_passive_retries))
			{
				if (!m_impl->is_cancelled_or_aborted() && (m_impl->m_last_event_state & C_STATE_PRESENT) != 0)
				{
					m_impl->record_known_fingerprint(m_impl->m_last_event_state, live_atr, false, false, false, true);
				}
				return false;
			}
		}
		// Reuse live ATR populated by SCardGetStatusChange(0) above for shared Identiv handles
		if (!status_queried && m_impl->has_card_protocol() && m_impl->m_last_event_atr_len > 0 && is_identiv_locked())
		{
			enable_escape_first_fast_path();
		}
	}

	m_impl->m_info_scratch.clear();
	impl::clear_atr_buf(m_impl->m_scratch_atr, m_impl->m_scratch_atr_len);
	card_info& info = m_impl->m_info_scratch;
	info.present = true;
	const auto scrub_and_fail_info = [&]() -> bool
	{
		info.clear();
		impl::clear_atr_buf(m_impl->m_scratch_atr, m_impl->m_scratch_atr_len);
		return false;
	};

	// If reader configuration previously failed in direct mode (e.g. SCardControl blocked by OS driver),
	// retry now in card mode where PAPDU_ESCAPE_CMD (FF CC 00 00 ...) can succeed via SCardTransmit
	if (!m_impl->m_reader_configured)
	{
		configure_reader_if_needed();
	}
	if (is_identiv_locked() && (!m_impl->m_rf_retries_applied || *m_impl->m_rf_retries_applied != m_impl->m_rf_retries_enabled))
	{
		sync_rf_retries_locked(true);
	}

	// Query Card ATR (reuses live SCardStatus query when already performed above)
	if (!status_queried)
	{
		std::array<char, 128> reader_buf{};
		pcsc_dword_t rlen = ::narrow<pcsc_dword_t>(reader_buf.size());
		pcsc_dword_t state = 0;
		pcsc_dword_t proto = 0;
		pcsc_dword_t raw_atr_len = ::narrow<pcsc_dword_t>(atr_buf.size());

		if (SCardStatus(m_impl->m_card, reader_buf.data(), &rlen, &state, &proto, atr_buf.data(), &raw_atr_len) == C_SUCCESS && raw_atr_len > 0)
		{
			atr_len = std::min<usz>(raw_atr_len, atr_buf.size());
		}
	}
	impl::copy_atr_buf(m_impl->m_scratch_atr, m_impl->m_scratch_atr_len, atr_buf.data(), atr_len);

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

	const bool have_complete_escape_card_info = m_impl->has_card_protocol() && !info.uid.empty() &&
		(info.is_felica || ((info.is_mifare || info.is_iso14443_4) && info.sak_valid)) &&
		(!require_ats || !info.is_iso14443_4) && !info.is_type_b;
	if (skip_cold_status && !have_complete_escape_card_info)
	{
		if (probe_live_card_handle_locked(atr_buf.data(), &atr_len) != live_handle_status::alive)
		{
			return scrub_and_fail_info();
		}
		if (atr_len > 0)
		{
			impl::copy_atr_buf(m_impl->m_scratch_atr, m_impl->m_scratch_atr_len, atr_buf.data(), atr_len);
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
	const std::span<const u8> scratch_atr = m_impl->scratch_atr();
	if (!scratch_atr.empty() && !info.is_felica)
	{
		const auto atr_parsed = parse_pcsc_storage_atr(scratch_atr, is_utrust);
		if (atr_parsed.has_pcsc_rid)
		{
			is_pcsc_storage = true;
			if (atr_parsed.is_felica)
			{
				info.is_felica = true;
			}
			else if (atr_parsed.is_type_b)
			{
				is_type_a = false;
				info.is_type_b = true;
				if (atr_parsed.set_iso14443_4)
				{
					info.is_iso14443_4 = true;
				}
			}
			else if (atr_parsed.has_type_a)
			{
				is_type_a = true;
			}

			if (atr_parsed.is_mifare)
			{
				info.is_mifare = true;
			}
			if (atr_parsed.sak_valid)
			{
				info.sak = atr_parsed.sak;
				info.atqa = atr_parsed.atqa;
				info.sak_valid = true;
			}
		}
	}

	if (is_pcsc_storage && (is_utrust || !info.is_type_b))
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
		else if (!scratch_atr.empty())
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

	// Retrieve Historical Bytes / ATS for ISO 14443-4 T=CL cards only when requested (skipped when fAutomaticRATS == 0 on Type A)
	const bool query_ats_now = info.is_iso14443_4 && (require_ats || info.is_type_b);
	if (query_ats_now)
	{
		populate_iso14443_4_ats_locked(info, scratch_atr, is_type_a, is_pcsc_storage, !info.is_mifare);
	}

	// Query FeliCa PMm / System Code immediately only when UID is still missing or caller explicitly requested PMm
	if (info.is_felica && (info.uid.empty() || (require_felica_pmm && info.pmm.empty())))
	{
		populate_felica_pmm_locked(info, !is_utrust);
	}

	// Per RC-S620/S §8.2.6 / PN533 UM0801-03 §8.4.5 / uTrust 370xF (§6.1.2 / §6.3.4.12),
	// a target cannot be selected without retrieving a valid UID / PUPI / NFCID2t from the card.
	const usz min_uid_size = info.is_felica ? 8 : 4;
	if (m_impl->m_reader_disconnected || m_impl->m_card == 0 || info.uid.size() < min_uid_size)
	{
		if (!m_impl->is_cancelled_or_aborted() && (m_impl->m_last_event_state & C_STATE_PRESENT) != 0)
		{
			m_impl->record_known_fingerprint(m_impl->m_last_event_state, scratch_atr, false, false, false, true);
		}
		disconnect_card(false);
		return scrub_and_fail_info();
	}

	m_impl->record_known_fingerprint(m_impl->m_last_event_state, scratch_atr, true, info.is_felica, info.is_type_b, false);

	std::swap(m_impl->m_cached_card_info, m_impl->m_info_scratch);
	std::swap(m_impl->m_cached_atr, m_impl->m_scratch_atr);
	std::swap(m_impl->m_cached_atr_len, m_impl->m_scratch_atr_len);
	m_impl->m_info_scratch.clear();
	impl::clear_atr_buf(m_impl->m_scratch_atr, m_impl->m_scratch_atr_len);
	m_impl->m_cached_event_state = m_impl->m_last_event_state;
	m_impl->m_cached_ats_queried = query_ats_now || !info.is_iso14443_4;
	m_impl->m_card_info_cached = true;
	m_impl->m_dirty_session.release(true);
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

bool pcsc_driver::transmit_apdu_raw_locked(std::span<const u8> apdu, std::span<u8> rx_buf, usz& rx_len)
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

	m_impl->m_last_transmit_ret = C_SUCCESS;
	m_impl->m_dirty_session.release(true);
	pcsc_dword_t recv_len = ::narrow<pcsc_dword_t>(rx_buf.size());
	const pcsc_long_t ret = SCardTransmit(
		m_impl->m_card,
		pci,
		apdu.data(),
		::narrow<pcsc_dword_t>(apdu.size()),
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
		m_impl->clear_transparent_session();
		disconnect_card(false);
	}
	else if (is_recoverable_comm_error(ret))
	{
		mark_reader_disconnected(ret);
	}

	return false;
}

bool pcsc_driver::transmit_apdu_buf(std::span<const u8> apdu, std::span<u8> rx_buf, usz& rx_len)
{
	rx_len = 0;
	if (!m_impl)
	{
		return false;
	}
	if (m_impl->m_transparent_session_active)
	{
		end_transparent_session_locked();
	}
	return transmit_apdu_raw_locked(apdu, rx_buf, rx_len);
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
			::narrow<pcsc_dword_t>(in_data.size()),
			rx_buf.empty() ? &dummy_rx : rx_buf.data(),
			::narrow<pcsc_dword_t>(rx_buf.size()),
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
			unpower_card_locked();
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

bool pcsc_driver::is_identiv() const noexcept
{
	return m_impl && is_open() && m_impl->m_is_identiv.load();
}

bool pcsc_driver::has_definitive_felica_poll()
{
	if (!m_impl)
	{
		return false;
	}
	std::lock_guard lock(m_impl->m_mutex);
	return is_identiv_locked() || m_impl->m_felica_lite_auth_locked.load() ||
		m_impl->m_transparent_support == impl::transparent_support::supported;
}

bool pcsc_driver::is_felica_lite_auth_locked() const noexcept
{
	return m_impl && is_open() && m_impl->m_felica_lite_auth_locked.load();
}

bool pcsc_driver::is_rf_field_off() const noexcept
{
	return m_impl && m_impl->m_rf_field_off.load();
}

void pcsc_driver::finish_rf_on_locked(std::chrono::milliseconds wait_budget, bool wait_for_presence)
{
	m_impl->m_rf_field_off.release(false);
	m_impl->m_last_event_state = 0;
	m_impl->m_rf_off_since.reset();
	m_impl->m_felica_lite_auth_locked.release(false);
	m_impl->m_card_info_cached = false;
	m_impl->m_cached_ats_queried = false;
	if (!wait_for_presence || m_impl->m_card == 0 || m_impl->m_active_protocol != C_PROTO_UNDEFINED)
	{
		disconnect_direct_locked();
		return;
	}

	// Keep the DIRECT handle across Escape 0x96 01 and promote to SHARED via SCardReconnect (uTrust §5.3.3/§6.3.4.5)
	const auto rf_on_start = steady_clock::now();
	const auto deadline = rf_on_start + wait_budget;
	auto backoff = retry_backoff_init;
	while (!m_impl->is_cancelled_or_aborted())
	{
		const auto attempt_start = steady_clock::now();
		pcsc_dword_t active = C_PROTO_UNDEFINED;
		const pcsc_long_t ret = m_impl->reconnect_card_handle(C_LEAVE_CARD, active);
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

		if (attempt_start - rf_on_start >= rf_reconnect_min_wait && m_impl->m_context != 0 && !m_impl->m_reader_name.empty())
		{
			pcsc_reader_state_t st{};
			st.szReader = m_impl->m_reader_name.c_str();
			st.dwCurrentState = C_STATE_UNAWARE;
			if (SCardGetStatusChange(m_impl->m_context, 0, &st, 1) == C_SUCCESS &&
				(st.dwEventState & (C_STATE_PRESENT | C_STATE_UNAVAILABLE)) == 0)
			{
				break; // Card already left the field during swap
			}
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

bool pcsc_driver::parse_c2_tlv_response(std::span<const u8> body, c2_tlv_result& out)
{
	out = {};
	usz i = 0;
	while (i < body.size())
	{
		const u8 t0 = body[i++];
		if (t0 == 0x00 || t0 == 0xFF)
		{
			continue;
		}
		u16 tag = t0;
		if ((t0 & 0x1F) == 0x1F)
		{
			if (i >= body.size())
			{
				return false;
			}
			tag = static_cast<u16>((tag << 8) | body[i++]);
		}
		if (i >= body.size())
		{
			return false;
		}
		usz len = body[i++];
		if (len == 0x81)
		{
			if (i >= body.size())
			{
				return false;
			}
			len = body[i++];
		}
		else if (len == 0x82)
		{
			if (i + 1 >= body.size())
			{
				return false;
			}
			len = read_from_ptr<be_t<u16>>(body, i);
			i += 2;
		}
		else if (len >= 0x80)
		{
			return false;
		}
		if (len > body.size() - i)
		{
			return false;
		}
		const std::span<const u8> val = body.subspan(i, len);
		if (tag == 0xC0 && val.size() >= 3)
		{
			out.has_c0 = true;
			out.c0_err_obj = val[0];
			out.inner_sw = read_from_ptr<be_t<u16>>(val, 1);
		}
		else if (tag == 0x96 && !val.empty() && (val[0] & 0x0F) != 0)
		{
			out.rx_rf_error = true;
		}
		else if (tag == 0x97)
		{
			out.rx_data = val;
		}
		i += len;
	}
	return true;
}

bool pcsc_driver::transmit_c2_apdu_locked(u8 p2, std::span<const u8> tlv_payload, std::span<u8> rx_buf, usz& rx_len, u16& out_sw, c2_tlv_result* out_tlv)
{
	rx_len = 0;
	out_sw = 0;
	if (out_tlv)
	{
		*out_tlv = {};
	}
	if (!m_impl || tlv_payload.empty() || tlv_payload.size() > 268)
	{
		return false;
	}

	std::array<u8, 280> apdu_buf{};
	usz apdu_no_le = 0;
	usz apdu_with_le = 0;
	if (tlv_payload.size() <= 255)
	{
		apdu_no_le = build_short_apdu(apdu_buf, 0xFF, 0xC2, 0x00, p2, tlv_payload).size();
		if (apdu_no_le == 0)
		{
			return false;
		}
		apdu_buf[apdu_no_le] = 0x00;
		apdu_with_le = apdu_no_le + 1;
	}
	else
	{
		apdu_buf[0] = 0xFF;
		apdu_buf[1] = 0xC2;
		apdu_buf[2] = 0x00;
		apdu_buf[3] = p2;
		apdu_buf[4] = 0x00;
		write_to_ptr<be_t<u16>>(apdu_buf, 5, ::narrow<u16>(tlv_payload.size()));
		std::memcpy(apdu_buf.data() + 7, tlv_payload.data(), tlv_payload.size());
		apdu_no_le = 7 + tlv_payload.size();
		apdu_buf[apdu_no_le] = 0x00;
		apdu_buf[apdu_no_le + 1] = 0x00;
		apdu_with_le = apdu_no_le + 2;
	}

	const auto tx_once = [&](usz len) -> bool
	{
		if (!transmit_apdu_raw_locked(std::span<const u8>(apdu_buf.data(), len), rx_buf, rx_len) || rx_len < 2)
		{
			out_sw = 0;
			return false;
		}
		out_sw = extract_sw(rx_buf.first(rx_len));
		return true;
	};

	bool ok = tx_once(apdu_with_le);
	if (ok && rx_len == 2 && out_sw == 0x6700)
	{
		ok = tx_once(apdu_no_le);
	}
	else if (ok && rx_len == 2 && (out_sw & 0xFF00) == 0x6C00 && tlv_payload.size() <= 255)
	{
		apdu_buf[apdu_no_le] = static_cast<u8>(out_sw & 0xFF);
		ok = tx_once(apdu_with_le);
	}

	std::memset(apdu_buf.data(), 0, apdu_with_le);
	if (!ok || rx_len < 2)
	{
		return false;
	}

	if (out_sw == 0x9000 && rx_len > 2 && out_tlv)
	{
		if (!parse_c2_tlv_response(rx_buf.first(rx_len - 2), *out_tlv))
		{
			*out_tlv = {};
		}
	}
	return out_sw == 0x9000;
}

bool pcsc_driver::send_c2_control_tlv_locked(u8 p2, std::span<const u8> tlv_payload, u16* out_sw, u16* out_inner_sw)
{
	std::array<u8, 32> rx{};
	usz rx_len = 0;
	u16 sw = 0;
	c2_tlv_result tlv{};
	const bool ok = transmit_c2_apdu_locked(p2, tlv_payload, rx, rx_len, sw, &tlv);
	const u16 inner_sw = tlv.has_c0 ? ((tlv.c0_err_obj != 0 && tlv.inner_sw == 0x9000) ? u16{0x6F00} : tlv.inner_sw) : 0;
	if (out_sw)
	{
		*out_sw = sw;
	}
	if (out_inner_sw)
	{
		*out_inner_sw = inner_sw;
	}
	return ok && (inner_sw == 0 || inner_sw == 0x9000);
}

bool pcsc_driver::ensure_transparent_session_locked(u8 target_proto)
{
	if (!m_impl || is_identiv_locked() || m_impl->m_transparent_support == impl::transparent_support::unsupported)
	{
		return false;
	}

	if (!m_impl->m_transparent_session_active)
	{
		if (!ensure_shared_card_locked())
		{
			return false;
		}
		static constexpr std::array<u8, 2> start_tlv{0x81, 0x00};
		u16 sw = 0;
		u16 inner_sw = 0;
		if (!send_c2_control_tlv_locked(0x00, start_tlv, &sw, &inner_sw))
		{
			if (sw != 0 && (is_reader_unsupported_sw(sw) || sw == 0x6A86 || inner_sw == 0x6A81))
			{
				m_impl->m_transparent_support = impl::transparent_support::unsupported;
			}
			return false;
		}
		m_impl->m_transparent_support = impl::transparent_support::supported;
		m_impl->m_transparent_session_active = true;
		m_impl->m_transparent_proto = c2_proto_none;
	}

	const bool proto_matches = (m_impl->m_transparent_proto == target_proto) ||
		(target_proto == c2_proto_type_a_l3_raw && m_impl->m_transparent_proto == c2_proto_type_a_l3);
	if (target_proto != c2_proto_none && !proto_matches)
	{
		u8 std_id = 0x00;
		u8 layer_id = 0x00;
		switch (target_proto)
		{
		case c2_proto_type_a_l3:
		case c2_proto_type_a_l3_raw: std_id = 0x00; layer_id = 0x03; break;
		case c2_proto_type_a_l4: std_id = 0x00; layer_id = 0x04; break;
		case c2_proto_type_b_l4: std_id = 0x01; layer_id = 0x04; break;
		case c2_proto_felica:    std_id = 0x03; layer_id = 0x00; break;
		default: return false;
		}

		const std::array<u8, 4> switch_tlv{0x8F, 0x02, std_id, layer_id};
		if (!send_c2_control_tlv_locked(0x02, switch_tlv))
		{
			return false;
		}
		m_impl->m_transparent_proto = (target_proto == c2_proto_type_a_l3_raw) ? c2_proto_type_a_l3 : target_proto;
	}

	return true;
}

void pcsc_driver::end_transparent_session_locked()
{
	if (!m_impl || !m_impl->m_transparent_session_active)
	{
		return;
	}

	m_impl->clear_transparent_session();
	if (m_impl->has_card_protocol() && !m_impl->m_reader_disconnected)
	{
		static constexpr std::array<u8, 2> end_tlv{0x82, 0x00};
		send_c2_control_tlv_locked(0x00, end_tlv);
	}
}

bool pcsc_driver::transceive_transparent_locked(u8 target_proto, std::span<const u8> tx_data, std::span<u8> rx_buf, usz& rx_len, bool* out_timed_out, bool expect_4bit_ack, bool* out_rf_error)
{
	rx_len = 0;
	if (out_timed_out)
	{
		*out_timed_out = false;
	}
	if (out_rf_error)
	{
		*out_rf_error = false;
	}
	const u8 session_proto = (target_proto == c2_proto_type_a_l3 && expect_4bit_ack) ? c2_proto_type_a_l3_raw : target_proto;
	if (!m_impl || tx_data.empty() || tx_data.size() > 255 || !ensure_transparent_session_locked(session_proto))
	{
		return false;
	}

	const u8 fcmd = (target_proto == c2_proto_felica && tx_data.size() >= 2) ? tx_data[1] : 0xFF;
	const u8 l3cmd = (target_proto == c2_proto_type_a_l3 && !expect_4bit_ack) ? tx_data[0] : 0xFF;
	const bool needs_wait_timer = (fcmd != 0xFF) ||
		(l3cmd == 0x39 || l3cmd == 0x3A || l3cmd == 0x3C || l3cmd == 0x3E || l3cmd == 0x4B);
	const u32 wait_us = [&]() noexcept -> u32
	{
		if (target_proto != c2_proto_felica)
		{
			return 20000u;
		}
		if (fcmd == 0x00)
		{
			const u8 tsn = (tx_data.size() >= 6) ? (tx_data[5] & 0x0F) : 0;
			if (tsn <= 1)
			{
				return 8000u;
			}
			if (tsn <= 3)
			{
				return 12000u;
			}
			return (tsn > 7) ? 50000u : 20000u;
		}
		if (fcmd == 0x08)
		{
			return (tx_data.size() >= 48) ? 20000u : 15000u;
		}
		if (fcmd == 0x06 && tx_data.size() > 26)
		{
			return 10000u;
		}
		return 8000u;
	}();
	static constexpr std::array<u8, 4> timer_le_fallback{0xA0, 0x86, 0x01, 0x00}; // 100,000 us LE
	static constexpr std::array<u8, 2> flags_disable_rx_crc{0x00, 0x00};         // Tag 90: raw Rx without CRC check (4-bit MIFARE ACK)

	enum class timer_mode : u8
	{
		none,
		after_be,
		before_le,
	};

	struct tx_layout
	{
		bool use_tag90 = false;
		timer_mode timer = timer_mode::none;
		bool operator==(const tx_layout&) const = default;
	};

	std::array<u8, 300> raw_rx{};
	usz raw_len = 0;
	c2_tlv_result parsed{};
	bool c0_ok = false;
	bool tlv_ok = false;
	u16 sw = 0;
	bool tx_ok = false;

	const auto run_layout = [&](tx_layout layout)
	{
		if (raw_len > 0)
		{
			std::memset(raw_rx.data(), 0, std::min(raw_len, raw_rx.size()));
		}
		raw_len = 0;
		parsed = {};
		c0_ok = false;
		tlv_ok = false;
		sw = 0;

		std::array<u8, 280> tlv_buf{};
		usz pos = 0;
		if (layout.timer == timer_mode::before_le)
		{
			pos = append_ber_tlv(tlv_buf, pos, 0x5F46, timer_le_fallback);
		}
		if (layout.use_tag90 && pos != umax)
		{
			pos = append_ber_tlv(tlv_buf, pos, 0x90, flags_disable_rx_crc);
		}
		if (pos != umax)
		{
			pos = append_ber_tlv(tlv_buf, pos, 0x95, tx_data);
		}
		if (layout.timer == timer_mode::after_be && pos != umax)
		{
			std::array<u8, 4> timer_be{};
			write_to_ptr<be_t<u32>>(timer_be, 0, wait_us);
			pos = append_ber_tlv(tlv_buf, pos, 0x5F46, timer_be);
		}
		if (pos == umax)
		{
			tx_ok = false;
			return;
		}

		tx_ok = transmit_c2_apdu_locked(0x01, std::span<const u8>(tlv_buf.data(), pos), raw_rx, raw_len, sw, &parsed);
		std::memset(tlv_buf.data(), 0, pos);
		if (tx_ok && raw_len > 2)
		{
			tlv_ok = parsed.has_c0 || parsed.rx_rf_error || !parsed.rx_data.empty();
			c0_ok = !parsed.has_c0 || (parsed.c0_err_obj == 0 && parsed.inner_sw == 0x9000);
		}
		// Tag 0x90 changes reader RxCRC/framing state away from SwitchProtocol; mark L3 raw so consecutive
		// 4-bit ACK frames (2-phase COMP_WRITE) keep raw mode while normal Type A L3 frames re-sync cleanly.
		if (layout.use_tag90 && tx_ok &&
			parsed.inner_sw != 0x6700 && parsed.inner_sw != 0x6A80 && parsed.inner_sw != 0x6A81)
		{
			m_impl->m_transparent_proto = (target_proto == c2_proto_type_a_l3) ? c2_proto_type_a_l3_raw : c2_proto_none;
		}
	};

	const auto preferred_timer = [&]() -> timer_mode
	{
		return m_impl->m_transparent_timer_before_le ? timer_mode::before_le : timer_mode::after_be;
	};
	const auto is_len_or_tlv_param_sw = [&]() noexcept -> bool
	{
		return sw == 0x6700 || sw == 0x6A80 || parsed.inner_sw == 0x6700 || parsed.inner_sw == 0x6A80;
	};
	tx_layout active_layout = expect_4bit_ack
		? tx_layout{true, preferred_timer()}
		: tx_layout{false, needs_wait_timer ? preferred_timer() : timer_mode::none};
	run_layout(active_layout);

	if (active_layout.use_tag90 && active_layout.timer == timer_mode::after_be && is_len_or_tlv_param_sw())
	{
		// Preserve Tag 0x90 when only 5F46 BE-after-95 was rejected in favor of 5F46 LE-before-95
		active_layout = {true, timer_mode::before_le};
		run_layout(active_layout);
		if (tx_ok && tlv_ok && c0_ok)
		{
			m_impl->m_transparent_timer_before_le = true;
		}
	}

	if (active_layout.use_tag90 && (is_len_or_tlv_param_sw() || sw == 0x6A81 || parsed.inner_sw == 0x6A81))
	{
		active_layout = {false, preferred_timer()};
		run_layout(active_layout);
	}

	const bool tried_no_timer = (active_layout.timer == timer_mode::none);
	if (tried_no_timer && tlv_ok && !c0_ok && parsed.inner_sw == 0x6401)
	{
		active_layout = {false, preferred_timer()};
		run_layout(active_layout);
	}

	if (active_layout.timer != timer_mode::none && !m_impl->m_reader_disconnected)
	{
		const bool outer_len_fail = !tx_ok || sw == 0x6700 || sw == 0x6A80 || sw == 0x6881;
		const bool ext_short_window = (tx_data.size() >= 246 && tx_data.size() <= 252);
		if (!active_layout.use_tag90 && active_layout.timer == timer_mode::after_be &&
			is_len_or_tlv_param_sw() &&
			!(outer_len_fail && ext_short_window))
		{
			active_layout = {false, timer_mode::before_le};
			run_layout(active_layout);
			if (tx_ok && tlv_ok && c0_ok)
			{
				m_impl->m_transparent_timer_before_le = true;
			}
		}

		// When a 246..252B frame + 7B timer TLV (256..262B) exceeds a Short-APDU-only reader's limit,
		// fall back once to no_timer (249..255B <= 255B Short APDU), or when Tag 5F46 itself is rejected (6A81 / 6A80 / 6700).
		const bool retry_ext_as_short = ext_short_window && (!tx_ok || sw == 0x6881 || is_len_or_tlv_param_sw());
		const bool timer_tlv_rejected = sw == 0x6A81 || parsed.inner_sw == 0x6A81 ||
			(active_layout.timer == timer_mode::before_le && is_len_or_tlv_param_sw());
		if (!tried_no_timer && (!tx_ok || !c0_ok) && (timer_tlv_rejected || retry_ext_as_short))
		{
			run_layout({false, timer_mode::none});
		}
	}

	if (!tx_ok || raw_len <= 2)
	{
		const bool sw_timeout = (sw == 0x6400 || sw == 0x6401);
		if (out_timed_out && sw_timeout)
		{
			*out_timed_out = true;
		}
		if (out_rf_error && (sw_timeout || sw == 0x6F00))
		{
			*out_rf_error = true;
		}
		if (raw_len > 0)
		{
			std::memset(raw_rx.data(), 0, std::min(raw_len, raw_rx.size()));
		}
		return false;
	}

	const bool c0_timeout = !c0_ok && (parsed.inner_sw == 0x6400 || parsed.inner_sw == 0x6401);
	if (out_timed_out && c0_timeout)
	{
		*out_timed_out = true;
	}
	if (out_rf_error && tlv_ok && (c0_timeout || (!c0_ok && parsed.inner_sw == 0x6F00) || parsed.rx_rf_error))
	{
		*out_rf_error = true;
	}

	bool ok = false;
	if (tlv_ok && c0_ok && !parsed.rx_rf_error && !parsed.rx_data.empty() && parsed.rx_data.size() <= rx_buf.size())
	{
		rx_len = parsed.rx_data.size();
		std::memcpy(rx_buf.data(), parsed.rx_data.data(), rx_len);
		ok = true;
	}
	std::memset(raw_rx.data(), 0, std::min(raw_len, raw_rx.size()));
	return ok;
}

bool pcsc_driver::set_generic_rf_field_locked(bool on)
{
	if ((!m_impl->m_rf_field_off.load()) == on)
	{
		return true;
	}

	m_impl->m_pending_auth_reset = false;
	if (!on)
	{
		m_impl->invalidate_sector_read_cache();
		m_impl->m_rf_off_since = steady_clock::now();
		if (m_impl->m_transparent_session_active)
		{
			if (m_impl->has_card_protocol() && !m_impl->m_reader_disconnected)
			{
				static constexpr std::array<u8, 2> rf_off_tlv{0x83, 0x00};
				send_c2_control_tlv_locked(0x00, rf_off_tlv);
			}
			end_transparent_session_locked();
		}
		if (m_impl->m_card != 0)
		{
			// Unpower connected card on RF OFF so PICC volatile/Crypto1 state resets cleanly per PN533 UM0801-03 §8.4.1 / RC-S620/S §8.2.4
			disconnect_handle_locked(disconnect_disposition::unpower_card);
		}
		m_impl->m_rf_field_off.release(true);
		m_impl->m_last_event_state = 0;
		m_impl->clear_known_fingerprint();
		return true;
	}

	m_impl->m_rf_field_off.release(false);
	m_impl->m_last_event_state = 0;
	m_impl->m_rf_off_since.reset();
	m_impl->m_felica_lite_auth_locked.release(false);
	m_impl->m_card_info_cached = false;
	m_impl->m_cached_ats_queried = false;
	return true;
}

bool pcsc_driver::set_rf_field_locked(bool on, bool wait_for_presence, abort_token abort)
{
	if (!m_impl || !is_open() || m_impl->m_reader_disconnected)
	{
		return false;
	}

	m_impl->m_session_uid_changed.release(false);
	const abort_token prev_abort = (abort.aborted_seq != nullptr) ? std::exchange(m_impl->m_active_abort, abort) : m_impl->m_active_abort;
	const utils::deferred_op restore_abort([this, prev_abort]() noexcept { m_impl->m_active_abort = prev_abort; });

	// Probe reader capabilities on demand if initial open/reconnect entered hotplug wait before direct config ran
	if (!m_impl->m_identiv_checked && m_impl->m_card == 0 && !m_impl->m_reader_config_attempted_direct)
	{
		if (connect_direct_locked())
		{
			configure_reader_if_needed();
			if (!on || !m_impl->m_rf_field_off.load() || !m_impl->m_rf_switch_supported)
			{
				disconnect_direct_locked();
			}
		}
		if (m_impl->m_reader_disconnected)
		{
			return false;
		}
	}

	if (!is_identiv_locked())
	{
		disconnect_direct_locked();
		return set_generic_rf_field_locked(on);
	}

	if ((!m_impl->m_rf_field_off.load()) == on)
	{
		return true;
	}

	if (m_impl->m_ioctl_escape_blocked || !m_impl->m_rf_switch_supported)
	{
		return false;
	}

	const auto rf_on_start = on ? steady_clock::now() : steady_clock::time_point{};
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
		// Turn RF off on the active card handle before disconnecting it.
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
		const auto now = steady_clock::now();
		// Windows CCID idle power-down clears 3700F volatile slot 0x01 after long RF-OFF intervals
		const bool long_rf_off = !m_impl->m_rf_off_since ||
			(now - *m_impl->m_rf_off_since) >= volatile_key_rf_off_expiry;
		if (long_rf_off)
		{
			m_impl->invalidate_volatile_key_cache();
		}
		m_impl->m_rf_on_deadline = rf_on_start + rf_on_total_budget;
		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(rf_on_total_budget - (now - rf_on_start));
		finish_rf_on_locked(std::clamp(remaining, rf_reconnect_min_wait, rf_reconnect_default_wait), wait_for_presence);
	}
	else
	{
		m_impl->m_rf_on_deadline.reset();
		m_impl->m_pending_auth_reset = false;
		const bool reset_preceded_rf_off = std::exchange(m_impl->m_reset_before_rf_off, false);
		m_impl->m_rf_off_since = steady_clock::now();
		if (reset_preceded_rf_off)
		{
			// Cutting RF after a prior RESET_CARD clears volatile key slot 0x01.
			m_impl->invalidate_volatile_key_cache();
		}
		m_impl->m_rf_field_off.release(true);
		m_impl->m_last_event_state = 0;
		m_impl->clear_known_fingerprint();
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
	m_impl->m_last_rf_power_cycle = steady_clock::now();
	m_impl->m_rf_on_deadline.reset();
	m_impl->clear_known_fingerprint();
	disconnect_card(false);

	bool ok = false;
	if (!m_impl->is_cancelled_or_aborted() && connect_direct_locked(true))
	{
		std::array<u8, 8> resp{};
		usz resp_len = 0;

		const bool off_ok = send_escape_ioctl_buf(esc_rf_off, resp, resp_len);
		bool cancelled = false;
		if (off_ok)
		{
			m_impl->m_rf_field_off.release(true);
			m_impl->invalidate_volatile_key_cache();
			cancelled = !m_impl->sleep_cancellable(rf_power_cycle_off_dwell);
		}

		resp_len = 0;
		const bool on_ok = send_escape_ioctl_buf(esc_rf_on, resp, resp_len);
		if (on_ok)
		{
			const bool wait_presence = !cancelled && !m_impl->is_cancelled_or_aborted();
			finish_rf_on_locked(rf_power_cycle_wait, wait_presence);
		}
		else
		{
			disconnect_direct_locked();
		}

		ok = off_ok && on_ok && !cancelled && !m_impl->is_cancelled_or_aborted();
	}

	m_impl->m_rf_power_cycling = false;
	return ok;
}

bool pcsc_driver::set_rf_field(bool on, abort_token abort)
{
	if (!m_impl)
	{
		return false;
	}
	std::lock_guard lock(m_impl->m_mutex);
	return set_rf_field_locked(on, true, abort);
}

void pcsc_driver::set_rf_retries(bool enabled)
{
	if (!m_impl)
	{
		return;
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (m_impl->m_rf_retries_enabled != enabled)
	{
		m_impl->m_rf_retries_enabled = enabled;
		m_impl->m_rf_retries_sync_attempted_direct = false;
		m_impl->m_rf_retries_sync_attempted_shared = false;
	}

	sync_rf_retries_locked(true);
}

bool pcsc_driver::felica_pass_thru(std::span<const u8> felica_cmd, std::vector<u8>& felica_resp, bool* out_retryable)
{
	felica_resp.clear();
	if (out_retryable)
	{
		*out_retryable = false;
	}
	// Both PN533 UM0801-03 (§8.4.8/§8.4.9) and Sony RC-S620/S (§8.2.11) require JIS X 6319-4 Length-prefixed FeliCa frames:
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
	const auto update_felica_post_rx = [&]()
	{
		if (fcmd == 0x00 && felica_resp.size() >= 18 && felica_resp[1] == 0x01)
		{
			if (cached_info.uid.size() != 8 || std::memcmp(cached_info.uid.data(), felica_resp.data() + 2, 8) != 0)
			{
				cached_info.uid.assign(felica_resp.begin() + 2, felica_resp.begin() + 10);
				m_impl->m_felica_lite_auth_locked.release(false);
			}
			cached_info.pmm.assign(felica_resp.begin() + 10, felica_resp.begin() + 18);
			if (felica_cmd.size() == 6 && felica_cmd[4] == 0x01 && felica_resp.size() >= 20)
			{
				cached_info.system_code = read_from_ptr<be_t<u16>>(felica_resp, 18);
			}
		}
		else if (fcmd == 0x10 && is_felica_lite_ic())
		{
			m_impl->m_felica_lite_auth_locked.release(true);
		}
	};

	// Per FeliCa Lite-S User's Manual §2.3.2, Authentication1 (0x10) locks 0x00/0x06/0x08 until RF power off
	if (m_impl->m_felica_lite_auth_locked.load() && (fcmd == 0x00 || fcmd == 0x06 || fcmd == 0x08))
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

	const bool is_utrust = is_identiv_locked();
	if (!is_utrust)
	{
		if (!is_valid_felica_cmd_structure(felica_cmd))
		{
			return false;
		}
		if (has_target_idm && fcmd != 0x06 && fcmd != 0x08 && cached_info.pmm.empty())
		{
			populate_felica_pmm_locked(cached_info, true);
			if (is_felica_lite_ic() && fcmd != 0x10)
			{
				return false;
			}
		}
		std::array<u8, 260> rx_buf{};
		usz rx_len = 0;
		const bool ok = transceive_transparent_locked(c2_proto_felica, felica_cmd, rx_buf, rx_len) &&
			is_valid_felica_cmd_resp(felica_cmd, std::span<const u8>(rx_buf.data(), rx_len));
		if (ok)
		{
			felica_resp.assign(rx_buf.begin(), rx_buf.begin() + rx_len);
			update_felica_post_rx();
		}
		if (rx_len > 0)
		{
			std::memset(rx_buf.data(), 0, std::min(rx_len, rx_buf.size()));
		}
		if (!ok && out_retryable && !m_impl->m_reader_disconnected)
		{
			*out_retryable = true;
		}
		return ok;
	}

	std::array<u8, 264> cmd_buf{};
	std::array<u8, 260> rx_buf{};
	bool rf_attempted = false;
	bool malformed_cmd = false;

	const auto try_escape_f3 = [&](usz raw_cmd_len) -> bool
	{
		cmd_buf[0] = 0xF3;
		std::memcpy(cmd_buf.data() + 1, felica_cmd.data() + 1, raw_cmd_len);
		rf_attempted = true;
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
		rf_attempted = true;
		usz rx_len = 0;
		const u16 sw = transmit_apdu_le_retry_locked(cmd_buf, apdu_len, rx_buf, rx_len, false);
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
				felica_resp[0] = ::narrow<u8>(2 + body_len);
				felica_resp[1] = static_cast<u8>(fcmd + 1);
				if (body_len > 0)
				{
					std::memcpy(felica_resp.data() + 2, rx_buf.data(), body_len);
				}
				return true;
			}
			// Identiv native FF 4x APDUs handled the FeliCa command cleanly and card timed out/rejected (do not stall on Escape 0xF3)
			card_rejected = true;
		}
		return false;
	};

	const auto try_pseudo_apdu = [&]() -> bool
	{
		const auto reject_malformed = [&]() -> bool
		{
			malformed_cmd = true;
			card_rejected = true;
			return false;
		};

		cmd_buf[0] = 0xFF;
		switch (fcmd)
		{
		case 0x00: // Polling (fls_usmnl_1.4e Table 4-1: strictly 5 command bytes -> 6B with Len)
		{
			if (!is_valid_felica_cmd_structure(felica_cmd))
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
			// Precheck the FeliCa System Code via FF 40 so unmatched codes fail fast instead of stalling Escape 0xF3;
			// uTrust FF 40 rejects TSN > 1 or ReqCode > 2 with SW 6982, so once SC matches we forward exact POL_REQ via Escape 0xF3.
			cmd_buf[7] = 0x01;
			cmd_buf[8] = 0x00;
			rf_attempted = true;
			usz pre_len = 0;
			if (transmit_apdu_le_retry_locked(cmd_buf, 9, rx_buf, pre_len, false) == 0x9000 && try_escape_f3(5))
			{
				return true;
			}
			card_rejected = true;
			return false;
		}
		case 0x02: // Request Service
		{
			if (!is_valid_felica_cmd_structure(felica_cmd))
			{
				return reject_malformed();
			}
			const u8 num_services = felica_cmd[10];
			constexpr usz srv_offset = 11;
			const usz srv_len = static_cast<usz>(num_services) * 2;
			cmd_buf[1] = 0x42;
			cmd_buf[2] = num_services;
			cmd_buf[3] = 0x00;
			cmd_buf[4] = ::narrow<u8>(srv_len);
			std::memcpy(cmd_buf.data() + 5, felica_cmd.data() + srv_offset, srv_len);
			return finish_pseudo_apdu(5 + srv_len, 11 + srv_len);
		}
		case 0x04: // Request Response
		case 0x0C: // Request System Code
		{
			if (!is_valid_felica_cmd_structure(felica_cmd))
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
			parsed_felica_rw rw{};
			if (!parse_felica_rw_frame(felica_cmd, rw))
			{
				return reject_malformed();
			}
			const usz payload_len = rw.srv_len + rw.blk_len + rw.data_len;
			if (payload_len > 255)
			{
				return reject_malformed();
			}
			if (rw.blk_len == static_cast<usz>(rw.num_blocks) * 2)
			{
				cmd_buf[1] = (fcmd == 0x06) ? 0x46 : 0x48;
				cmd_buf[2] = rw.num_services;
				cmd_buf[3] = rw.num_blocks;
				cmd_buf[4] = ::narrow<u8>(payload_len);
				std::memcpy(cmd_buf.data() + 5, felica_cmd.data() + rw.srv_offset, rw.srv_len);
				std::memcpy(cmd_buf.data() + 5 + rw.srv_len, felica_cmd.data() + rw.blk_offset, rw.blk_len + rw.data_len);
				return finish_pseudo_apdu(5 + payload_len, 12);
			}
			return false;
		}
		default:
			return false;
		}
	};

	bool ok = try_pseudo_apdu();
	if (!ok && !card_rejected && !m_impl->m_felica_lite_auth_locked.load() && !m_impl->m_reader_disconnected)
	{
		// Identiv CNTLESS_FELICA_PASS_THRU (Escape Code 0xF3, uTrust Manual §6.3.4.15):
		// Input starts with 0xF3 followed by >=1 FeliCa command bytes (without leading Len byte; max 254 bytes so 1+raw_len <= 255).
		const usz raw_len = felica_cmd.size() - 1;
		bool allow_escape_f3 = raw_len >= 9 && raw_len <= 254 &&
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
				// FeliCa Lite / Lite-S (IC 00 F0 / 00 F1) only implements 0x00/0x06/0x08/0x10
				// and does not support other commands or frames > 77 bytes over Escape 0xF3.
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
		update_felica_post_rx();
	}
	else if (out_retryable && rf_attempted && !malformed_cmd && !m_impl->m_reader_disconnected)
	{
		*out_retryable = true;
	}

	std::memset(cmd_buf.data(), 0, cmd_buf.size());
	std::memset(rx_buf.data(), 0, rx_buf.size());
	return ok;
}

bool pcsc_driver::load_volatile_key_locked(std::span<const u8, 6> key, u8 key_type, bool is_utrust, u8& out_slot, u8 forced_slot)
{
	// Load Keys APDU (Identiv 3700F prefers slot 0x01; generic PC/SC tries 0x00, 0x01, then key_type)
	m_impl->invalidate_volatile_key_cache();
	std::array<u8, 11> load_key_apdu = {0xFF, 0x82, 0x00, 0x00, 0x06, key[0], key[1], key[2], key[3], key[4], key[5]};
	const u8 preferred_slot = (!is_utrust && m_impl->m_generic_key_slot != 0xFF)
		? ((m_impl->m_generic_key_slot == 0x60 || m_impl->m_generic_key_slot == 0x61) ? key_type : m_impl->m_generic_key_slot)
		: u8{0xFF};
	const std::array<u8, 4> load_slots = (forced_slot != 0xFF)
		? std::array<u8, 4>{forced_slot, 0xFF, 0xFF, 0xFF}
		: std::array<u8, 4>{preferred_slot, is_utrust ? u8{0x01} : u8{0x00}, is_utrust ? u8{0x00} : u8{0x01}, key_type};
	out_slot = 0xFF;
	for (usz i = 0; i < load_slots.size(); ++i)
	{
		const u8 slot = load_slots[i];
		if (slot == 0xFF || std::find(load_slots.begin(), load_slots.begin() + i, slot) != load_slots.begin() + i)
		{
			continue;
		}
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
		m_impl->m_volatile_key_state.release(impl::pack_volatile_key(out_slot, key));
	}
	else if (forced_slot == 0xFF)
	{
		m_impl->m_generic_key_slot = out_slot;
	}
	return true;
}

bool pcsc_driver::preload_volatile_mifare_key()
{
	if (!m_impl)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!is_open() || m_impl->m_reader_disconnected || !m_impl->has_card_protocol() || !is_identiv_locked() ||
		!m_impl->m_card_info_cached || !m_impl->m_cached_card_info.is_mifare || m_impl->m_cached_card_info.is_ultralight())
	{
		return false;
	}

	const u64 state = m_impl->m_volatile_key_state.load();
	if ((state & impl::volatile_key_valid_bit) != 0)
	{
		return true;
	}
	const u64 preload = m_impl->m_preload_key_state.load();
	if ((preload & impl::volatile_key_valid_bit) == 0)
	{
		return false;
	}

	const u8 key_type_hint = static_cast<u8>((preload >> 48) & 0xFF);
	std::array<u8, 6> key = {
		static_cast<u8>((preload >> 40) & 0xFF),
		static_cast<u8>((preload >> 32) & 0xFF),
		static_cast<u8>((preload >> 24) & 0xFF),
		static_cast<u8>((preload >> 16) & 0xFF),
		static_cast<u8>((preload >> 8) & 0xFF),
		static_cast<u8>(preload & 0xFF),
	};
	const bool prev_dirty = m_impl->m_dirty_session.observe();
	u8 slot = 0xFF;
	const bool ok = load_volatile_key_locked(key, (key_type_hint == 0x61) ? u8{0x61} : u8{0x60}, true, slot);
	std::memset(key.data(), 0, key.size());
	m_impl->m_dirty_session.release(prev_dirty);
	return ok;
}

bool pcsc_driver::verify_mifare_block0_uid_locked(std::span<const u8> block0)
{
	if (!m_impl || block0.empty() || !m_impl->m_card_info_cached || !m_impl->m_cached_card_info.is_mifare)
	{
		return true;
	}

	const auto& info = m_impl->m_cached_card_info;
	const auto& uid = info.uid;
	bool uid_matches = true;

	if (info.is_ultralight())
	{
		// MF0ULX1 §8.5.1 Fig. 7: Page 0 = [UID0, UID1, UID2, BCC0], Page 1 = [UID3..UID6]
		if (uid.size() == 7 &&
			((block0.size() >= 3 && std::memcmp(block0.data(), uid.data(), 3) != 0) ||
			 (block0.size() >= 8 && std::memcmp(block0.data() + 4, uid.data() + 3, 4) != 0)))
		{
			uid_matches = false;
		}
	}
	else if ((uid.size() == 4 || uid.size() == 7) && block0.size() >= uid.size())
	{
		// MF1S50YYX §8.6.1 Fig. 6-7: Block 0[0..uid_len-1] holds the 4-byte NUID or 7-byte UID
		uid_matches = (std::memcmp(block0.data(), uid.data(), uid.size()) == 0);
	}

	if (!uid_matches)
	{
		unpower_card_locked();
		m_impl->m_session_uid_changed.release(true);
		return false;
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
	bool ok = (sec_sw == 0x9000 && sec_len >= 50);
	if (ok && sector == 0 && !verify_mifare_block0_uid_locked(std::span<const u8>(rx_buf.data(), 16)))
	{
		ok = false;
	}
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

bool pcsc_driver::mifare_authenticate(u8 block, bool key_a, std::span<const u8, 6> key)
{
	if (!m_impl)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	m_impl->invalidate_sector_read_cache();
	const bool prev_suppress = std::exchange(m_impl->m_suppress_auth_reset_flush, true);
	const utils::deferred_op restore_suppress([this, prev_suppress]() noexcept { m_impl->m_suppress_auth_reset_flush = prev_suppress; });
	if (!ensure_shared_card_locked())
	{
		return false;
	}

	const u8 key_type = key_a ? 0x60 : 0x61;

	const bool is_utrust = is_identiv_locked();
	if (m_impl->m_card_info_cached && m_impl->m_cached_card_info.is_ultralight())
	{
		return false;
	}
	m_impl->m_mifare_session_active = true;

	u8 load_slot = 0xFF;
	bool used_cached_key = false;
	if (is_utrust && m_impl->match_volatile_key(key, load_slot))
	{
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

	// Authenticate APDU (uTrust §6.2.4 B4=0x01; PC/SC Part 3 uses loaded slot)
	std::array<u8, 10> auth_apdu = {0xFF, 0x86, 0x00, 0x00, 0x05, 0x01, 0x00, block, key_type, load_slot};
	if (is_utrust)
	{
		const auto should_retry_auth_sw = [&](u16 sw, bool is_retry) -> bool
		{
			if (sw == 0)
			{
				m_impl->invalidate_volatile_key_cache();
				const pcsc_long_t tx_ret = m_impl->m_last_transmit_ret;
				if (is_retry)
				{
					return false;
				}
				// Only reconnect-and-retry if an external shared handle unpowered/reset the card while cached;
				// skip reconnect retries when the card was removed or unresponsive in RF.
				const bool external_reset = (tx_ret == C_W_UNPOWERED_CARD || tx_ret == C_W_RESET_CARD);
				return used_cached_key && external_reset && is_card_present() && ensure_shared_card_locked();
			}
			if (!is_card_auth_rejected_sw(sw))
			{
				// Invalidate volatile key cache on slot/state errors (e.g. 0x6984) even after fresh FF 82
				m_impl->invalidate_volatile_key_cache();
				if (!is_retry && used_cached_key)
				{
					return true;
				}
			}
			return false;
		};

		u16 sw = transmit_apdu_sw(auth_apdu);
		if (sw == 0x9000)
		{
			m_impl->record_auth_success(key_type, key);
			return true;
		}
		if (!should_retry_auth_sw(sw, false))
		{
			return false;
		}

		// Recover if reader firmware or external SCARD_UNPOWER_CARD cleared volatile slot 0x01 (SW 6984 / reset)
		if (load_volatile_key_locked(key, key_type, true, load_slot))
		{
			auth_apdu[9] = load_slot;
			sw = transmit_apdu_sw(auth_apdu);
			if (sw == 0x9000)
			{
				m_impl->record_auth_success(key_type, key);
				return true;
			}
			should_retry_auth_sw(sw, true);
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
		if (slot != load_slot)
		{
			u8 loaded_alt = 0xFF;
			if (!load_volatile_key_locked(key, key_type, false, loaded_alt, slot))
			{
				continue;
			}
		}
		auth_apdu[9] = slot;
		const u16 sw = transmit_apdu_sw(auth_apdu);
		if (sw == 0)
		{
			return false;
		}
		if (sw == 0x9000)
		{
			m_impl->m_generic_key_slot = slot;
			m_impl->record_auth_success(key_type, key);
			return true;
		}
		if (is_card_auth_rejected_sw(sw))
		{
			m_impl->m_generic_key_slot = slot;
			// Card rejected the key; do not waste RF time retrying alternate slots
			return false;
		}
	}

	m_impl->m_generic_key_slot = 0xFF;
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
	const u8 classic_sector = ::narrow<u8>(block / 4);
	const u8 classic_bit = static_cast<u8>(1u << (block % 4));
	const usz classic_off = static_cast<usz>(block % 4) * 16u;
	if (is_classic_data_blk)
	{
		const bool sector_matches = (m_impl->m_sector_cache_valid_mask != 0 && m_impl->m_sector_cache_sector == classic_sector);
		const bool block_hit = sector_matches && (m_impl->m_sector_cache_valid_mask & classic_bit) != 0;
		// Refresh only the single invalidated block via FF B0 while keeping sibling cached blocks valid.
		const bool single_block_refresh = sector_matches && ((m_impl->m_sector_cache_valid_mask | classic_bit) == 0x07);
		if (block_hit || (!single_block_refresh && fetch_mifare_sector_to_cache_locked(classic_sector)))
		{
			std::memcpy(block_out.data(), m_impl->m_sector_cache_data.data() + classic_off, 16);
			return true;
		}
		if (m_impl->m_reader_disconnected || m_impl->m_card == 0)
		{
			return false;
		}
	}

	const bool is_utrust = is_identiv_locked();
	const bool known_ul = m_impl->m_card_info_cached && m_impl->m_cached_card_info.is_ultralight();
	const bool known_classic = m_impl->m_card_info_cached && m_impl->m_cached_card_info.is_mifare && !known_ul;

	// Use single-APDU FF EF [30 <pg>] on Identiv uTrust for 16-byte Ultralight/NTAG page reads with hardware rollover
	if (is_utrust && known_ul)
	{
		const std::array<u8, 2> ul_read_cmd = {0x30, block};
		std::array<u8, 16> ul_raw{};
		usz ul_rx_len = 0;
		bool did_reset = false;
		bool reader_unsupported = false;
		const bool pass_ok = part3_pass_thru_locked(ul_read_cmd, nullptr, false, &did_reset, false, ul_raw, &ul_rx_len, &reader_unsupported);
		if (pass_ok && ul_rx_len == block_out.size())
		{
			std::memcpy(block_out.data(), ul_raw.data(), block_out.size());
			std::memset(ul_raw.data(), 0, ul_raw.size());
			if (block == 0 && !verify_mifare_block0_uid_locked(block_out))
			{
				std::fill(block_out.begin(), block_out.end(), u8{0});
				return false;
			}
			return true;
		}
		std::memset(ul_raw.data(), 0, ul_raw.size());
		if (!reader_unsupported)
		{
			return false;
		}
	}

	const bool prefer_le4 = known_ul && m_impl->m_ul_prefer_le4;
	const std::array<u8, 3> le_order = prefer_le4
		? std::array<u8, 3>{0x04, 0x10, 0x00}
		: std::array<u8, 3>{0x10, 0x04, 0x00};

	static constexpr std::array<u16, 7> s_ul_wrap_pages = {16, 20, 41, 48, 45, 135, 231};
	const bool ul_boundary_pg = known_ul && std::any_of(s_ul_wrap_pages.begin(), s_ul_wrap_pages.end(), [block](u16 n)
	{
		return n >= 3 && block >= (n - 3) && block < n;
	});

	std::array<u8, 260> rx_buf{};
	std::array<u8, 5> read_apdu = {0xFF, 0xB0, 0x00, block, 0x10};
	usz rx_len = 0;
	bool read_ok = false;
	bool saw_non_boundary_le10_reject = false;

	for (const u8 try_le : le_order)
	{
		if (known_classic && try_le == 0x04)
		{
			continue;
		}
		read_apdu[4] = try_le;
		const u16 last_sw = transmit_apdu_le_retry_locked(read_apdu, 5, rx_buf, rx_len, false);
		if (last_sw == 0)
		{
			break;
		}
		if (last_sw == 0x9000)
		{
			if (known_ul && !ul_boundary_pg && read_apdu[4] == 0x04 && rx_len >= 6 && !prefer_le4 && (try_le == 0x10 || saw_non_boundary_le10_reject))
			{
				m_impl->m_ul_prefer_le4 = true;
			}
			read_ok = true;
			break;
		}
		const bool le_len_err = (known_ul || known_classic) && try_le != 0x00 && (last_sw == 0x6A80 || last_sw == 0x6B00);
		if (try_le == 0x10 && !ul_boundary_pg && (le_len_err || last_sw == 0x6700 || (last_sw & 0xFF00) == 0x6C00 || last_sw == 0x6282))
		{
			saw_non_boundary_le10_reject = true;
		}
		const bool ul_le_retry = le_len_err || (known_ul && try_le == 0x10 && ul_boundary_pg && (last_sw == 0x6982 || (!is_utrust && last_sw == 0x6A82)));
		if (!ul_le_retry && last_sw != 0x6700 && (last_sw & 0xFF00) != 0x6C00 && last_sw != 0x6282)
		{
			// Auth/card error rather than wrong Le; don't waste RF retries on alternate lengths
			break;
		}
	}

	const usz min_rx_len = known_classic ? (block_out.size() + 2) : (known_ul ? usz{6} : usz{2});
	const usz initial_len = (read_ok && rx_len >= min_rx_len) ? std::min<usz>(rx_len - 2, block_out.size()) : usz{0};
	const bool invalid_ul_partial = known_ul && initial_len < block_out.size() && (initial_len % 4) != 0;
	if (!read_ok || rx_len < min_rx_len || invalid_ul_partial)
	{
		if (rx_len > 0)
		{
			std::memset(rx_buf.data(), 0, std::min(rx_len, rx_buf.size()));
		}
		return false;
	}

	std::memcpy(block_out.data(), rx_buf.data(), initial_len);
	std::memset(rx_buf.data(), 0, std::min(rx_len, rx_buf.size()));
	usz valid_block_len = initial_len;

	// Assemble 16-byte buffer (4 pages) for 4-byte MIFARE Ultralight / NTAG blocks (or partial boundary reads)
	if (!known_classic && initial_len > 0 && initial_len < 16 && ((initial_len % 4) == 0))
	{
		usz assembled_len = initial_len;
		u8 successful_le = (initial_len == 4) ? read_apdu[4] : u8{0x04};
		u16 wrap_pages = 0;
		while (assembled_len < block_out.size())
		{
			const u8 next_block = ::narrow<u8>(assembled_len / 4);
			const u16 linear_page = static_cast<u16>(block) + next_block;
			const u16 target_page = wrap_pages ? (linear_page % wrap_pages) : linear_page;
			if (target_page > 255)
			{
				break;
			}

			const auto try_read_page = [&](u16 page, u8 le) -> u16
			{
				const std::array<u8, 5> next_apdu = {0xFF, 0xB0, 0x00, static_cast<u8>(page), le};
				usz page_len = 0;
				const bool ok = transmit_apdu_buf(next_apdu, rx_buf, page_len);
				const u16 sw = (ok && page_len >= 2) ? extract_sw({rx_buf.data(), page_len}) : u16{0};
				const bool bad_ul_len = ok && sw == 0x9000 &&
					(page_len < 6 || (known_ul && (page_len - 2) < block_out.size() && ((page_len - 2) % 4) != 0));
				if (ok && sw == 0x9000 && !bad_ul_len)
				{
					const usz payload_aligned = ((page_len - 2) / 4) * 4;
					const usz copy_len = std::min<usz>(payload_aligned, block_out.size() - assembled_len);
					std::memcpy(block_out.data() + assembled_len, rx_buf.data(), copy_len);
					assembled_len += copy_len;
				}
				if (page_len > 0)
				{
					std::memset(rx_buf.data(), 0, std::min(page_len, rx_buf.size()));
				}
				return bad_ul_len ? u16{0} : sw;
			};

			const auto read_page = [&](u16 page) -> bool
			{
				u16 sw = try_read_page(page, successful_le);
				if (sw != 0x9000 && !is_utrust && successful_le != read_apdu[4] &&
					(sw == 0x6700 || (sw & 0xFF00) == 0x6C00 || sw == 0x6A80 || sw == 0x6B00 || sw == 0x6282 || sw == 0x6A82))
				{
					const u8 alt_le = ((sw & 0xFF00) == 0x6C00) ? static_cast<u8>(sw & 0xFF) : read_apdu[4];
					if (alt_le != successful_le)
					{
						sw = try_read_page(page, alt_le);
						if (sw == 0x9000)
						{
							successful_le = alt_le;
						}
					}
				}
				return sw == 0x9000;
			};

			if (read_page(target_page))
			{
				continue;
			}

			// Handle Ultralight/NTAG page rollover at MF0ICU1 (16), MF0UL11 (20), MF0UL21 (41), MF0ICU2 (48), or NTAG213/215/216 boundaries
			if (wrap_pages == 0 && block < target_page &&
				std::any_of(s_ul_wrap_pages.begin(), s_ul_wrap_pages.end(), [target_page](u16 n) { return target_page == n; }))
			{
				wrap_pages = target_page;
				if (read_page(linear_page % wrap_pages))
				{
					continue;
				}
			}
			break;
		}
		valid_block_len = assembled_len;
		if (known_ul && assembled_len < block_out.size())
		{
			std::fill(block_out.begin(), block_out.end(), u8{0});
			return false;
		}
	}

	if (block == 0 && !verify_mifare_block0_uid_locked(std::span<const u8>(block_out.data(), valid_block_len)))
	{
		std::fill(block_out.begin(), block_out.end(), u8{0});
		return false;
	}

	if (is_classic_data_blk && initial_len == 16 &&
		m_impl->m_sector_cache_valid_mask != 0 && m_impl->m_sector_cache_sector == classic_sector)
	{
		std::memcpy(m_impl->m_sector_cache_data.data() + classic_off, block_out.data(), 16);
		m_impl->m_sector_cache_valid_mask |= classic_bit;
	}

	return true;
}

bool pcsc_driver::mifare_write(u8 block, std::span<const u8> block_data, bool* out_reader_unsupported)
{
	if (out_reader_unsupported)
	{
		*out_reader_unsupported = false;
	}
	if (!m_impl || block_data.empty() || block_data.size() > 255)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	m_impl->invalidate_sector_block_on_write(block, true);
	if (!ensure_shared_card_locked())
	{
		m_impl->invalidate_sector_read_cache();
		return false;
	}

	const bool known_ul = m_impl->m_card_info_cached && m_impl->m_cached_card_info.is_ultralight();
	const bool known_classic = m_impl->m_card_info_cached && m_impl->m_cached_card_info.is_mifare && !known_ul;
	const std::span<const u8> effective_data = (known_ul && block_data.size() == 16) ? block_data.first(4) : block_data;

	std::array<u8, 261> write_buf{};
	const auto write_apdu = build_short_apdu(write_buf, 0xFF, 0xD6, 0x00, block, effective_data);
	usz scrub_len = write_apdu.size();
	u16 sw = transmit_apdu_sw(write_apdu);

	bool ok = (sw == 0x9000);
	const bool is_utrust = !ok ? is_identiv_locked() : false;
	// Ultralight fallback (4-byte page COMPATIBILITY WRITE per uTrust §6.2.2 when Lc=16 is rejected for length/param)
	if (!ok && !known_classic && effective_data.size() == 16 && (sw == 0x6700 || sw == 0x6A80))
	{
		const auto retry_apdu = build_short_apdu(write_buf, 0xFF, 0xD6, 0x00, block, block_data.first(4));
		scrub_len = std::max(scrub_len, retry_apdu.size());
		sw = transmit_apdu_sw(retry_apdu);
		ok = (sw == 0x9000);
	}
	else if (!ok && !is_utrust && known_ul && effective_data.size() == 4 && (sw == 0x6700 || sw == 0x6A80))
	{
		// Some non-Identiv Part 3 readers require 16-byte MIFARE-padded UPDATE BINARY frames even for Ultralight (zero-pad remaining 12B)
		std::array<u8, 16> padded_ul{};
		std::memcpy(padded_ul.data(), effective_data.data(), 4);
		const auto padded_apdu = build_short_apdu(write_buf, 0xFF, 0xD6, 0x00, block, padded_ul);
		scrub_len = std::max(scrub_len, padded_apdu.size());
		sw = transmit_apdu_sw(padded_apdu);
		ok = (sw == 0x9000);
		std::memset(padded_ul.data(), 0, padded_ul.size());
	}
	if (!ok)
	{
		m_impl->invalidate_sector_read_cache();
		// Deterministic card rejections (e.g. 69 82 on locked/UID/OOB UL pages) need no raw FF EF fallback unless lock/OTP pages 2..3
		if (out_reader_unsupported && !m_impl->m_reader_disconnected && m_impl->m_card != 0 &&
			(!is_utrust || is_reader_unsupported_sw(sw) || (known_ul && (block == 2 || block == 3))))
		{
			*out_reader_unsupported = true;
		}
	}

	std::memset(write_buf.data(), 0, scrub_len);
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
	if (!ensure_shared_card_locked())
	{
		m_impl->invalidate_sector_read_cache();
		return mifare_value_result::rejected;
	}
	const bool is_utrust = is_identiv_locked();
	if (m_impl->m_card_info_cached && m_impl->m_cached_card_info.is_ultralight())
	{
		m_impl->invalidate_sector_read_cache();
		return mifare_value_result::rejected;
	}

	m_impl->m_mifare_session_active = true;

	// uTrust Section 6.2.8: PAPDU_MIFARE_VALUE_BLK_OLD -> FF F0 00 <Blk> 06 <C0=Dec|C1=Inc> <Blk> <4B LE>
	const auto try_old_value_apdu = [&]() -> mifare_value_result
	{
		std::array<u8, 11> apdu = {
			0xFF, 0xF0, 0x00, block, 0x06,
			static_cast<u8>(is_increment ? 0xC1 : 0xC0), block,
			0x00, 0x00, 0x00, 0x00};
		write_to_ptr<le_t<s32>>(apdu, 7, operand);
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
			0x81, 0x04, 0x00, 0x00, 0x00, 0x00,
			0x00};
		write_to_ptr<le_t<s32>>(apdu_buf, 12, operand);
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

		const auto is_val_unsupported_sw = [is_utrust](u16 s)
		{
			return s == 0x6A81 || (!is_utrust && s == 0x6A86);
		};

		if (!is_utrust && sw == 0x9000 && resp_len > 2)
		{
			c2_tlv_result tlv{};
			if (parse_c2_tlv_response(std::span<const u8>(resp.data(), resp_len - 2), tlv))
			{
				if (tlv.has_c0)
				{
					if (tlv.c0_err_obj == 0x00 && tlv.inner_sw == 0x9000 && !tlv.rx_rf_error)
					{
						return mifare_value_result::success;
					}
					if (is_val_unsupported_sw(tlv.inner_sw))
					{
						return mifare_value_result::unsupported;
					}
					return mifare_value_result::rejected;
				}
				if (tlv.rx_rf_error)
				{
					return mifare_value_result::rejected;
				}
			}
		}

		// Optional PCSC3-SUP2 status object: C0 03 <bad_obj> <inner_sw1> <inner_sw2>
		if (resp_len >= 7 && resp[0] == 0xC0 && resp[1] == 0x03)
		{
			const u16 inner_sw = read_from_ptr<be_t<u16>>(resp, 3);
			if (sw == 0x9000 && resp[2] == 0x00 && inner_sw == 0x9000)
			{
				return mifare_value_result::success;
			}
			if (is_val_unsupported_sw(inner_sw))
			{
				return mifare_value_result::unsupported;
			}
			return mifare_value_result::rejected;
		}

		if (sw == 0x9000)
		{
			return mifare_value_result::success;
		}
		if (is_reader_unsupported_sw(sw) || (!is_utrust && sw == 0x6A86))
		{
			return mifare_value_result::unsupported;
		}
		return mifare_value_result::rejected;
	};

	// Execute PC/SC 2.0 / uTrust §6.2.9 FF C2 00 03 value block command, falling back to §6.2.8 FF F0 on Identiv readers.
	const mifare_value_result res = try_new_value_apdu();
	const mifare_value_result final_res = (res == mifare_value_result::unsupported && is_utrust) ? try_old_value_apdu() : res;
	if (final_res != mifare_value_result::success)
	{
		m_impl->invalidate_sector_read_cache();
	}
	return final_res;
}

bool pcsc_driver::part3_pass_thru_locked(
	std::span<const u8> data, std::vector<u8>* response, bool allow_comp_write_phase1, bool* did_reset, bool expect_4bit_ack,
	std::span<u8> rx_buf_out, usz* rx_len_out, bool* reader_unsupported_out)
{
	if (response)
	{
		response->clear();
	}
	if (rx_len_out)
	{
		*rx_len_out = 0;
	}
	if (did_reset)
	{
		*did_reset = false;
	}
	if (reader_unsupported_out)
	{
		*reader_unsupported_out = false;
	}
	if (data.empty() || data.size() > 255 || !ensure_shared_card_locked())
	{
		return false;
	}

	m_impl->m_mifare_session_active = true;
	m_impl->invalidate_sector_read_cache();
	const u8 cmd = data[0];
	const bool is_two_phase_p1 = (data.size() == 2 && (cmd == 0xA0 || cmd == 0xC0 || cmd == 0xC1 || cmd == 0xC2));
	const auto write_rx = [&](std::span<const u8> rx)
	{
		if (response)
		{
			response->assign(rx.begin(), rx.end());
		}
		if (rx_len_out)
		{
			const usz copy_len = std::min(rx.size(), rx_buf_out.size());
			if (copy_len > 0)
			{
				std::memcpy(rx_buf_out.data(), rx.data(), copy_len);
			}
			*rx_len_out = rx.size();
		}
	};

	const auto eval_raw_part3_rx = [&](std::span<const u8> rx_span, bool check_reader_sw) -> bool
	{
		const bool allow_ul_ev1_1b = !m_impl->m_card_info_cached || m_impl->m_cached_card_info.is_ultralight();
		if (rx_span.size() == 1)
		{
			const u8 byte0 = rx_span[0];
			// Table 10 in MF0ULX1 §9.3 / ISO 14443-3: 4-bit NAK codes are 0x00, 0x01, 0x04, 0x05.
			const bool is_mifare_nak_nibble = (byte0 == 0x00 || byte0 == 0x01 || byte0 == 0x04 || byte0 == 0x05);
			// MF0ULX1 §10.10 / §10.11: CHECK_TEARING_EVENT (0x3E) returns 1B valid flag (0xBD);
			// VCSL (0x4B, 21B) returns 1B VCTID (default 0x05; 0x00/0x01 NAK if arg/CRC error).
			const bool is_valid_1b_reply = allow_ul_ev1_1b &&
			                               ((cmd == 0x3E && data.size() == 2 && data[1] <= 0x02 && !is_mifare_nak_nibble) ||
											   (cmd == 0x4B && data.size() == 21 && byte0 > 0x01));
			if (is_valid_1b_reply)
			{
				write_rx(rx_span);
				return true;
			}
			if (byte0 == 0x0A && (allow_comp_write_phase1 || !is_two_phase_p1))
			{
				return true; // 4-bit MIFARE ACK
			}
			if (m_impl->m_card != 0)
			{
				// MF0ULX1 §8.4 Fig. 4: 4-bit NAK returns the PICC to IDLE/HALT; reset link so subsequent commands succeed.
				// Also reset if an incomplete 2-phase phase-1 (0xA0/0xC0/0xC1/0xC2 <Pg>) ACK leaves the PICC awaiting Phase-2 payload.
				reconnect_or_connect_locked();
				if (did_reset)
				{
					*did_reset = true;
				}
			}
			return false;
		}
		if (!check_reader_sw || !(rx_span.size() == 2 && is_reader_unsupported_sw(extract_sw(rx_span))))
		{
			write_rx(rx_span);
			return true;
		}
		if (reader_unsupported_out)
		{
			*reader_unsupported_out = true;
		}
		return false;
	};

	if (!is_identiv_locked())
	{
		const bool needs_4bit_ack = expect_4bit_ack || is_two_phase_p1 || (data.size() == 6 && (cmd == 0xA2 || cmd == 0xA5));
		std::array<u8, 260> raw_c2{};
		usz raw_len = 0;
		bool rf_error = false;
		if (!transceive_transparent_locked(c2_proto_type_a_l3, data, raw_c2, raw_len, nullptr, needs_4bit_ack, &rf_error) || raw_len == 0)
		{
			// Card-level RF errors/NAKs (e.g. OOB/RO page) HALT Type A PICCs per MF0ULX1 §8.4; reset link so subsequent commands succeed.
			if (rf_error && m_impl->m_transparent_support == impl::transparent_support::supported && m_impl->m_card != 0)
			{
				reconnect_or_connect_locked();
				if (did_reset)
				{
					*did_reset = true;
				}
			}
			return false;
		}
		const bool ok = eval_raw_part3_rx(std::span<const u8>(raw_c2.data(), raw_len), false);
		std::memset(raw_c2.data(), 0, std::min(raw_len, raw_c2.size()));
		return ok;
	}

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

	// On Identiv uTrust, FF EF 01 00 returns raw PICC bytes without appending SW1 SW2.
	const bool ok = eval_raw_part3_rx(std::span<const u8>(rx_buf.data(), rx_len), true);
	std::memset(rx_buf.data(), 0, std::min(rx_len, rx_buf.size()));
	return ok;
}

bool pcsc_driver::part3_pass_thru(std::span<const u8> data, std::vector<u8>& response, bool* out_retryable)
{
	response.clear();
	if (out_retryable)
	{
		*out_retryable = false;
	}
	if (!m_impl)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	bool did_reset = false;
	bool reader_unsupported = false;
	if (part3_pass_thru_locked(data, &response, false, &did_reset, false, {}, nullptr, &reader_unsupported))
	{
		return true;
	}
	// Never auto-retry PWD_AUTH (0x1B): failed attempts increment EV1/NTAG AUTHLIM and lock protected pages
	const bool is_pwd_auth = (data.size() == 5 && data[0] == 0x1B);
	if (out_retryable && m_impl->m_card != 0 && !did_reset && !reader_unsupported && !m_impl->m_reader_disconnected && !is_pwd_auth)
	{
		*out_retryable = true;
	}
	return false;
}

bool pcsc_driver::ultralight_comp_write(u8 page, std::span<const u8> data)
{
	if (!m_impl || data.size() != 16)
	{
		return false;
	}

	std::lock_guard lock(m_impl->m_mutex);
	if (!ensure_shared_card_locked())
	{
		return false;
	}
	if (!is_identiv_locked() && !ensure_transparent_session_locked(c2_proto_type_a_l3))
	{
		return false;
	}

	const std::array<u8, 2> phase1 = {0xA0, page};
	if (!part3_pass_thru_locked(phase1, nullptr, true, nullptr))
	{
		return false;
	}

	bool did_reset = false;
	if (part3_pass_thru_locked(data, nullptr, false, &did_reset, true))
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
		scrub_vec(response);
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

	if (try_direct_tcl())
	{
		return true;
	}

	const u8 l4_proto = (m_impl->m_card_info_cached && m_impl->m_cached_card_info.is_type_b)
		? c2_proto_type_b_l4
		: c2_proto_type_a_l4;
	std::array<u8, 300> rx_buf{};
	usz rx_len = 0;
	if (transceive_transparent_locked(l4_proto, data, rx_buf, rx_len) && rx_len >= 2)
	{
		response.assign(rx_buf.begin(), rx_buf.begin() + rx_len);
		std::memset(rx_buf.data(), 0, rx_len);
		return true;
	}
	if (rx_len > 0)
	{
		std::memset(rx_buf.data(), 0, rx_len);
	}
	return clear_response();
}
