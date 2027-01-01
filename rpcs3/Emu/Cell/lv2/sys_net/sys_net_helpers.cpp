#include "stdafx.h"
#include "Emu/IdManager.h"
#include "Emu/system_config.h"
#include "Emu/Cell/PPUThread.h"
#include "lv2_socket.h"
#include "sys_net_helpers.h"
#include "network_context.h"

#include "Emu/NP/np_handler.h"
#include "Emu/Cell/Modules/cellNetCtl.h"

#ifdef _WIN32
#include "Emu/NP/np_helpers.h"
#endif

LOG_CHANNEL(sys_net);

int get_native_error()
{
	int native_error;
#ifdef _WIN32
	native_error = WSAGetLastError();
#else
	native_error = errno;
#endif

	return native_error;
}

sys_net_error convert_error(bool is_blocking, int native_error, [[maybe_unused]] bool is_connecting)
{
	// Convert the error code for socket functions to a one for sys_net
	sys_net_error result{};
	const char* name{};

#ifdef _WIN32
#define ERROR_CASE(error)         \
	case WSA##error:              \
		result = SYS_NET_##error; \
		name = #error;            \
		break;
#else
#define ERROR_CASE(error)         \
	case error:                   \
		result = SYS_NET_##error; \
		name = #error;            \
		break;
#endif
	switch (native_error)
	{
#ifndef _WIN32
		ERROR_CASE(ENOENT);
		ERROR_CASE(ENOMEM);
		ERROR_CASE(EBUSY);
		ERROR_CASE(ENOSPC);
		ERROR_CASE(EPIPE);
#endif

		// TODO: We don't currently support EFAULT or EINTR
		// ERROR_CASE(EFAULT);
		// ERROR_CASE(EINTR);

		ERROR_CASE(EBADF);
		ERROR_CASE(EACCES);
		ERROR_CASE(EINVAL);
		ERROR_CASE(EMFILE);
		ERROR_CASE(EWOULDBLOCK);
		ERROR_CASE(EINPROGRESS);
		ERROR_CASE(EALREADY);
		ERROR_CASE(EDESTADDRREQ);
		ERROR_CASE(EMSGSIZE);
		ERROR_CASE(EPROTOTYPE);
		ERROR_CASE(ENOPROTOOPT);
		ERROR_CASE(EPROTONOSUPPORT);
		ERROR_CASE(EOPNOTSUPP);
		ERROR_CASE(EPFNOSUPPORT);
		ERROR_CASE(EAFNOSUPPORT);
		ERROR_CASE(EADDRINUSE);
		ERROR_CASE(EADDRNOTAVAIL);
		ERROR_CASE(ENETDOWN);
		ERROR_CASE(ENETUNREACH);
		ERROR_CASE(ECONNABORTED);
		ERROR_CASE(ECONNRESET);
		ERROR_CASE(ENOBUFS);
		ERROR_CASE(EISCONN);
		ERROR_CASE(ENOTCONN);
		ERROR_CASE(ESHUTDOWN);
		ERROR_CASE(ETOOMANYREFS);
		ERROR_CASE(ETIMEDOUT);
		ERROR_CASE(ECONNREFUSED);
		ERROR_CASE(EHOSTDOWN);
		ERROR_CASE(EHOSTUNREACH);
#ifdef _WIN32
	// Windows likes to be special with unique errors
	case WSAENETRESET:
		result = SYS_NET_ECONNRESET;
		name = "WSAENETRESET";
		break;
#endif
	default:
		fmt::throw_exception("sys_net get_last_error(is_blocking=%d, native_error=%d): Unknown/illegal socket error", is_blocking, native_error);
	}

#ifdef _WIN32
	if (is_connecting)
	{
		// Windows will return SYS_NET_ENOTCONN when recvfrom/sendto is called on a socket that is connecting but not yet connected
		if (result == SYS_NET_ENOTCONN)
			return SYS_NET_EAGAIN;
	}
#endif

	if (name && result != SYS_NET_EWOULDBLOCK && result != SYS_NET_EINPROGRESS)
	{
		sys_net.error("Socket error %s", name);
	}

	if (is_blocking && result == SYS_NET_EWOULDBLOCK)
	{
		return {};
	}

	if (is_blocking && result == SYS_NET_EINPROGRESS)
	{
		return {};
	}

	return result;
#undef ERROR_CASE
}

sys_net_error get_last_error(bool is_blocking, bool is_connecting)
{
	return convert_error(is_blocking, get_native_error(), is_connecting);
}

sys_net_sockaddr native_addr_to_sys_net_addr(const ::sockaddr_storage& native_addr)
{
	ensure(native_addr.ss_family == AF_INET || native_addr.ss_family == AF_UNSPEC);

	sys_net_sockaddr sn_addr;

	sys_net_sockaddr_in* paddr = reinterpret_cast<sys_net_sockaddr_in*>(&sn_addr);
	*paddr = {};

	paddr->sin_len = sizeof(sys_net_sockaddr_in);
	paddr->sin_family = SYS_NET_AF_INET;
	paddr->sin_port = std::bit_cast<be_t<u16>, u16>(reinterpret_cast<const sockaddr_in*>(&native_addr)->sin_port);
	paddr->sin_addr = std::bit_cast<be_t<u32>, u32>(reinterpret_cast<const sockaddr_in*>(&native_addr)->sin_addr.s_addr);

	return sn_addr;
}

::sockaddr_in sys_net_addr_to_native_addr(const sys_net_sockaddr& sn_addr)
{
	ensure(sn_addr.sa_family == SYS_NET_AF_INET);

	const sys_net_sockaddr_in* psa_in = reinterpret_cast<const sys_net_sockaddr_in*>(&sn_addr);

	::sockaddr_in native_addr{};
	native_addr.sin_family = AF_INET;
	native_addr.sin_port = std::bit_cast<u16>(psa_in->sin_port);
	native_addr.sin_addr.s_addr = std::bit_cast<u32>(psa_in->sin_addr);

#ifdef _WIN32
	// Windows doesn't support sending packets to 0.0.0.0 but it works on unixes, send to 127.0.0.1 instead
	if (native_addr.sin_addr.s_addr == 0x00000000)
	{
		auto& nph = g_fxo->get<named_thread<np::np_handler>>();
		if (const u32 bind_addr = nph.get_bind_ip(); bind_addr != 0)
		{
			// If bind IP is set 0.0.0.0 was bound to binding_ip so we need to connect to that ip
			sys_net.warning("[Native] Redirected 0.0.0.0 to %s", np::ip_to_string(bind_addr));
			native_addr.sin_addr.s_addr = bind_addr;
		}
		else
		{
			// Otherwise we connect to localhost which should be bound
			sys_net.warning("[Native] Redirected 0.0.0.0 to 127.0.0.1");
			native_addr.sin_addr.s_addr = std::bit_cast<u32, be_t<u32>>(0x7F000001);
		}
	}
#endif

	return native_addr;
}

bool is_ip_public_address(const ::sockaddr_in& addr)
{
	const u8* ip = reinterpret_cast<const u8*>(&addr.sin_addr.s_addr);

	if ((ip[0] == 10) ||
		(ip[0] == 127) ||
		(ip[0] == 172 && (ip[1] >= 16 && ip[1] <= 31)) ||
		(ip[0] == 192 && ip[1] == 168))
	{
		return false;
	}

	return true;
}

u32 network_clear_queue(ppu_thread& ppu)
{
	u32 cleared = 0;

	idm::select<lv2_socket>([&](u32, lv2_socket& sock)
		{
			cleared += sock.clear_queue(&ppu);
		});

	return cleared;
}

void clear_ppu_to_awake(ppu_thread& ppu)
{
	g_fxo->get<network_context>().del_ppu_to_awake(&ppu);
	g_fxo->get<p2p_context>().del_ppu_to_awake(&ppu);
}

be_t<u32> resolve_binding_ip()
{
	in_addr conv{};
	const std::string cfg_bind_addr = g_cfg.net.bind_address.to_string();

	if (cfg_bind_addr == "0.0.0.0" || cfg_bind_addr == "")
	{
		return 0;
	}

	if (!inet_pton(AF_INET, cfg_bind_addr.c_str(), &conv))
	{
		// Do not set to disconnected on invalid IP just error and continue using default (0.0.0.0)
		sys_net.error("Provided IP(%s) address for bind is invalid!", g_cfg.net.bind_address.to_string());
		return 0;
	}

	return conv.s_addr;
}

#ifdef _WIN32
// Workaround function for WSAPoll not reporting failed connections
// Note that this was fixed in Windows 10 version 2004 (after more than 10 years lol)
void windows_poll(std::vector<pollfd>& fds, unsigned long nfds, int timeout, std::vector<bool>& connecting)
{
	ensure(fds.size() >= nfds);
	ensure(connecting.size() >= nfds);

	// Don't call WSAPoll with zero nfds (errors 10022 or 10038)
	if (std::none_of(fds.begin(), fds.begin() + nfds, [](pollfd& pfd)
			{
				return pfd.fd != INVALID_SOCKET;
			}))
	{
		if (timeout > 0)
		{
			Sleep(timeout);
		}

		return;
	}

	int r = ::WSAPoll(fds.data(), nfds, timeout);

	if (r == SOCKET_ERROR)
	{
		sys_net.error("WSAPoll failed: %s", fmt::win_error{static_cast<unsigned long>(WSAGetLastError()), nullptr});
		return;
	}

	for (unsigned long i = 0; i < nfds; i++)
	{
		if (connecting[i])
		{
			if (!fds[i].revents)
			{
				int error = 0;
				socklen_t intlen = sizeof(error);
				if (getsockopt(fds[i].fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &intlen) == -1 || error != 0)
				{
					// Connection silently failed
					connecting[i] = false;
					fds[i].revents = POLLERR | POLLHUP | (fds[i].events & (POLLIN | POLLOUT));
				}
			}
			else
			{
				connecting[i] = false;
			}
		}
	}
}
#endif

std::vector<u8> make_dhcp_reply(const std::vector<u8>& request, u32 ip, u32 netmask, u32 router, u32 dns)
{
	// Message format from RFC 2131, options from RFC 2132
	constexpr usz cookie_offset = 236;
	constexpr usz options_offset = 240;
	constexpr std::array<u8, 4> magic_cookie{99, 130, 83, 99};

	constexpr u8 boot_request = 1;
	constexpr u8 boot_reply = 2;

	constexpr u8 option_pad = 0;
	constexpr u8 option_subnet_mask = 1;
	constexpr u8 option_router = 3;
	constexpr u8 option_dns = 6;
	constexpr u8 option_lease_time = 51;
	constexpr u8 option_message_type = 53;
	constexpr u8 option_server_id = 54;
	constexpr u8 option_end = 255;

	if (request.size() < options_offset || request[0] != boot_request || std::memcmp(&request[cookie_offset], magic_cookie.data(), magic_cookie.size()) != 0)
	{
		return {};
	}

	u8 message_type = 0;

	for (usz i = options_offset; i + 1 < request.size() && request[i] != option_end;)
	{
		if (request[i] == option_pad)
		{
			i++;
			continue;
		}

		const u8 size = request[i + 1];

		if (request[i] == option_message_type && size == 1 && i + 2 < request.size())
		{
			message_type = request[i + 2];
		}

		i += 2 + size;
	}

	u8 reply_type = 0;

	switch (message_type)
	{
	case 1: reply_type = 2; break; // DISCOVER -> OFFER
	case 3: reply_type = 5; break; // REQUEST -> ACK
	default: return {};
	}

	std::vector<u8> reply(options_offset);
	reply[0] = boot_reply;
	std::memcpy(&reply[1], &request[1], 2);    // htype, hlen
	std::memcpy(&reply[4], &request[4], 4);    // xid
	std::memcpy(&reply[10], &request[10], 2);  // flags
	std::memcpy(&reply[16], &ip, 4);           // yiaddr
	std::memcpy(&reply[20], &router, 4);       // siaddr
	std::memcpy(&reply[28], &request[28], 16); // chaddr
	std::memcpy(&reply[cookie_offset], magic_cookie.data(), magic_cookie.size());

	const auto add_option = [&reply](u8 code, const void* data, u8 size)
	{
		const u8* bytes = static_cast<const u8*>(data);
		reply.push_back(code);
		reply.push_back(size);
		reply.insert(reply.end(), bytes, bytes + size);
	};

	const be_t<u32> lease_time = 30u * 24 * 60 * 60; // 30 days, so the client doesn't need to renew it

	add_option(option_message_type, &reply_type, 1);
	add_option(option_server_id, &router, 4);
	add_option(option_lease_time, &lease_time, 4);
	add_option(option_subnet_mask, &netmask, 4);
	add_option(option_router, &router, 4);
	add_option(option_dns, &dns, 4);
	reply.push_back(option_end);

	// Minimum size of a BOOTP message
	reply.resize(std::max<usz>(reply.size(), 300));

	return reply;
}

namespace
{
	// Constants and layouts below follow NetBSD 2.0 (sys/socket.h, net/route.h, net/if.h, net/if_dl.h, net/if_types.h),
	// which is what the getifaddrs() implementation of the PS3's libnet parses
	constexpr u8 sys_net_rtm_version = 3;
	constexpr u8 sys_net_rtm_get = 0x4;
	constexpr u8 sys_net_rtm_newaddr = 0xc;
	constexpr u8 sys_net_rtm_ifinfo = 0xf;

	constexpr s32 sys_net_rta_dst = 0x1;
	constexpr s32 sys_net_rta_gateway = 0x2;
	constexpr s32 sys_net_rta_netmask = 0x4;
	constexpr s32 sys_net_rta_ifp = 0x10;
	constexpr s32 sys_net_rta_ifa = 0x20;
	constexpr s32 sys_net_rta_brd = 0x80;

	constexpr s32 sys_net_iff_up = 0x1;
	constexpr s32 sys_net_iff_broadcast = 0x2;
	constexpr s32 sys_net_iff_loopback = 0x8;
	constexpr s32 sys_net_iff_running = 0x40;
	constexpr s32 sys_net_iff_simplex = 0x800;
	constexpr s32 sys_net_iff_multicast = 0x8000;

	constexpr s32 sys_net_link_state_down = 1;
	constexpr s32 sys_net_link_state_up = 2;

	constexpr u8 sys_net_ift_ether = 0x6;
	constexpr u8 sys_net_ift_loop = 0x18;

	struct sys_net_if_data
	{
		u8 ifi_type;
		u8 ifi_addrlen;
		u8 ifi_hdrlen;
		be_t<s32> ifi_link_state;
		be_t<u64> ifi_mtu;
		be_t<u64> ifi_metric;
		be_t<u64> ifi_baudrate;
		be_t<u64> ifi_stats[11]; // ipackets, ierrors, opackets, oerrors, collisions, ibytes, obytes, imcasts, omcasts, iqdrops, noproto
		be_t<u64> ifi_lastchange_sec;
		be_t<u64> ifi_lastchange_usec;
	};

	struct sys_net_if_msghdr
	{
		be_t<u16> ifm_msglen;
		u8 ifm_version;
		u8 ifm_type;
		be_t<s32> ifm_addrs;
		be_t<s32> ifm_flags;
		be_t<u16> ifm_index;
		sys_net_if_data ifm_data;
	};

	struct sys_net_ifa_msghdr
	{
		be_t<u16> ifam_msglen;
		u8 ifam_version;
		u8 ifam_type;
		be_t<s32> ifam_addrs;
		be_t<s32> ifam_flags;
		be_t<u16> ifam_index;
		be_t<s32> ifam_metric;
	};

	struct sys_net_rt_msghdr
	{
		be_t<u16> rtm_msglen;
		u8 rtm_version;
		u8 rtm_type;
		be_t<u16> rtm_index;
		be_t<s32> rtm_flags;
		be_t<s32> rtm_addrs;
		u8 rtm_unused[0x68]; // pid, seq, errno, use, inits and metrics, which libnet doesn't read
	};

	CHECK_SIZE(sys_net_rt_msghdr, 0x78);
	CHECK_SIZE(sys_net_if_data, 0x88);
	CHECK_SIZE(sys_net_if_msghdr, 0x98);
	CHECK_SIZE(sys_net_ifa_msghdr, 0x14);
	CHECK_SIZE(sys_net_sockaddr_dl, 0x14);
	CHECK_SIZE(sys_net_sockaddr_in, 0x10);

	// Route flags
	constexpr s32 sys_net_rtf_up = 0x1;
	constexpr s32 sys_net_rtf_gateway = 0x2;
	constexpr s32 sys_net_rtf_static = 0x800;

	// Indexes of the interfaces, in the order in which sysctl reports them
	constexpr u16 sys_net_eth0_index = 2;

	struct sys_net_iface_desc
	{
		std::string_view name;
		u8 type;
		u8 hdrlen;
		s32 flags;
		s32 link_state;
		u64 mtu;
		std::array<u8, 6> mac;
		u8 mac_len;
		u32 ip;      // Network byte order, 0 if the interface has no address
		u32 netmask; // Network byte order
		bool has_broadcast;
	};

	template <typename T>
	void sys_net_append(std::vector<u8>& buf, const T& value)
	{
		const u8* ptr = reinterpret_cast<const u8*>(&value);
		buf.insert(buf.end(), ptr, ptr + sizeof(T));
	}
} // namespace

bool is_net_connected()
{
	return g_fxo->get<named_thread<np::np_handler>>().get_net_status() == CELL_NET_CTL_STATE_IPObtained;
}

s32 get_net_interface_flags(std::string_view name)
{
	if (name == "lo0")
	{
		return sys_net_iff_up | sys_net_iff_loopback | sys_net_iff_running | sys_net_iff_multicast;
	}

	if (name == "eth0")
	{
		const s32 flags = sys_net_iff_up | sys_net_iff_broadcast | sys_net_iff_simplex | sys_net_iff_multicast;
		return is_net_connected() ? flags | sys_net_iff_running : flags;
	}

	return 0;
}

sys_net_sockaddr_in make_sys_net_sockaddr_in(u32 addr)
{
	sys_net_sockaddr_in sin{};
	sin.sin_len = static_cast<u8>(sizeof(sys_net_sockaddr_in));
	sin.sin_family = static_cast<u8>(SYS_NET_AF_INET);
	sin.sin_addr = std::bit_cast<be_t<u32>>(addr);
	return sin;
}

// Builds the reply of sysctl({CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST, 0}): for every interface an RTM_IFINFO message
// (followed by the link level address) and, if the interface has an address, an RTM_NEWADDR message
// (followed by the netmask, address and broadcast address)
std::vector<u8> make_iflist_reply()
{
	auto& nph = g_fxo->get<named_thread<np::np_handler>>();

	const bool connected = is_net_connected();

	std::vector<sys_net_iface_desc> ifaces;

	sys_net_iface_desc& lo = ifaces.emplace_back();
	lo.name = "lo0";
	lo.type = sys_net_ift_loop;
	lo.flags = get_net_interface_flags(lo.name);
	lo.link_state = sys_net_link_state_up;
	lo.mtu = 16384;
	lo.ip = std::bit_cast<u32, be_t<u32>>(0x7f000001);
	lo.netmask = std::bit_cast<u32, be_t<u32>>(0xff000000);

	sys_net_iface_desc& eth = ifaces.emplace_back();
	eth.name = "eth0";
	eth.type = sys_net_ift_ether;
	eth.hdrlen = 14;
	eth.flags = get_net_interface_flags(eth.name);
	eth.link_state = connected ? sys_net_link_state_up : sys_net_link_state_down;
	eth.mtu = 1500;
	eth.mac = nph.get_ether_addr();
	eth.mac_len = 6;

	if (connected)
	{
		eth.ip = nph.get_local_ip_addr();
		eth.netmask = nph.get_netmask();
		eth.has_broadcast = true;
	}

	std::vector<u8> buf;

	u16 index = 0;

	for (const sys_net_iface_desc& iface : ifaces)
	{
		index++;

		sys_net_sockaddr_dl sdl{};
		sdl.sdl_len = static_cast<u8>(sizeof(sys_net_sockaddr_dl));
		sdl.sdl_family = static_cast<u8>(SYS_NET_AF_LINK);
		sdl.sdl_index = index;
		sdl.sdl_type = iface.type;
		sdl.sdl_nlen = static_cast<u8>(iface.name.size());
		sdl.sdl_alen = iface.mac_len;
		std::memcpy(sdl.sdl_data, iface.name.data(), iface.name.size());
		std::memcpy(sdl.sdl_data + iface.name.size(), iface.mac.data(), iface.mac_len);

		sys_net_if_msghdr ifm{};
		ifm.ifm_msglen = static_cast<u16>(sizeof(sys_net_if_msghdr) + sizeof(sys_net_sockaddr_dl));
		ifm.ifm_version = sys_net_rtm_version;
		ifm.ifm_type = sys_net_rtm_ifinfo;
		ifm.ifm_addrs = sys_net_rta_ifp;
		ifm.ifm_flags = iface.flags;
		ifm.ifm_index = index;
		ifm.ifm_data.ifi_type = iface.type;
		ifm.ifm_data.ifi_addrlen = iface.mac_len;
		ifm.ifm_data.ifi_hdrlen = iface.hdrlen;
		ifm.ifm_data.ifi_link_state = iface.link_state;
		ifm.ifm_data.ifi_mtu = iface.mtu;

		sys_net_append(buf, ifm);
		sys_net_append(buf, sdl);

		if (!iface.ip)
		{
			continue;
		}

		sys_net_ifa_msghdr ifam{};
		ifam.ifam_version = sys_net_rtm_version;
		ifam.ifam_type = sys_net_rtm_newaddr;
		ifam.ifam_addrs = sys_net_rta_netmask | sys_net_rta_ifa | (iface.has_broadcast ? sys_net_rta_brd : 0);
		ifam.ifam_index = index;
		ifam.ifam_msglen = static_cast<u16>(sizeof(sys_net_ifa_msghdr) + sizeof(sys_net_sockaddr_in) * (iface.has_broadcast ? 3 : 2));

		sys_net_append(buf, ifam);
		sys_net_append(buf, make_sys_net_sockaddr_in(iface.netmask));
		sys_net_append(buf, make_sys_net_sockaddr_in(iface.ip));

		if (iface.has_broadcast)
		{
			sys_net_append(buf, make_sys_net_sockaddr_in(iface.ip | ~iface.netmask));
		}
	}

	return buf;
}

// Builds the reply of sysctl({CTL_NET, PF_ROUTE, 0, AF_INET, NET_RT_DUMP, 0}): the routing table, reduced to the default route
// (the message is followed by the destination, gateway and netmask addresses)
std::vector<u8> make_route_dump_reply()
{
	std::vector<u8> buf;

	if (!is_net_connected())
	{
		return buf;
	}

	auto& nph = g_fxo->get<named_thread<np::np_handler>>();

	sys_net_rt_msghdr rtm{};
	rtm.rtm_msglen = static_cast<u16>(sizeof(sys_net_rt_msghdr) + sizeof(sys_net_sockaddr_in) * 3);
	rtm.rtm_version = sys_net_rtm_version;
	rtm.rtm_type = sys_net_rtm_get;
	rtm.rtm_index = sys_net_eth0_index;
	rtm.rtm_flags = sys_net_rtf_up | sys_net_rtf_gateway | sys_net_rtf_static;
	rtm.rtm_addrs = sys_net_rta_dst | sys_net_rta_gateway | sys_net_rta_netmask;

	sys_net_append(buf, rtm);
	sys_net_append(buf, make_sys_net_sockaddr_in(0));
	sys_net_append(buf, make_sys_net_sockaddr_in(nph.get_default_route()));
	sys_net_append(buf, make_sys_net_sockaddr_in(0));

	return buf;
}
