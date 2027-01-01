#pragma once

#ifdef _WIN32
#include <winsock2.h>
#include <WS2tcpip.h>
#else
#ifdef __clang__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#endif
#include <sys/socket.h>
#include <netinet/in.h>
#ifdef __clang__
#pragma GCC diagnostic pop
#endif
#endif

#include "Emu/Cell/lv2/sys_net.h"

#include <string_view>
#include <vector>

int get_native_error();
sys_net_error convert_error(bool is_blocking, int native_error, bool is_connecting = false);
sys_net_error get_last_error(bool is_blocking, bool is_connecting = false);
sys_net_sockaddr native_addr_to_sys_net_addr(const ::sockaddr_storage& native_addr);
::sockaddr_in sys_net_addr_to_native_addr(const sys_net_sockaddr& sn_addr);
bool is_ip_public_address(const ::sockaddr_in& addr);
u32 network_clear_queue(ppu_thread& ppu);
void clear_ppu_to_awake(ppu_thread& ppu);
be_t<u32> resolve_binding_ip();

// Reply of the DHCP server which RPCS3 emulates for the DHCP client of the system: an OFFER for a DISCOVER and an ACK for a REQUEST.
// Addresses are in network byte order. Returns an empty vector if the message needs no reply.
std::vector<u8> make_dhcp_reply(const std::vector<u8>& request, u32 ip, u32 netmask, u32 router, u32 dns);

// Network interfaces of the system, the loopback "lo0" and the Ethernet "eth0", as libnet sees them
bool is_net_connected();
s32 get_net_interface_flags(std::string_view name);
sys_net_sockaddr_in make_sys_net_sockaddr_in(u32 addr); // Address in network byte order
std::vector<u8> make_iflist_reply();                    // Reply of sysctl NET_RT_IFLIST
std::vector<u8> make_route_dump_reply();                // Reply of sysctl NET_RT_DUMP

#ifdef _WIN32
void windows_poll(std::vector<pollfd>& fds, unsigned long nfds, int timeout, std::vector<bool>& connecting);
#endif
