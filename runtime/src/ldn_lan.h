// This computer on the local network, for local play (ldn_lan.cpp): shared by the game and the launcher.
#pragma once
#include <cstdint>
#include <string>

namespace nx {

namespace ldn {
struct NetworkInfo;
}

uint32_t lan_bind_ip();               // NX_LDN_IP (host byte order) when set: every socket of local play is bound to it; else 0
uint32_t route_address(uint32_t to);  // this computer's address towards that one (no packet is sent); 0 if none
// This computer's address on its network: NX_LDN_IP, else the default route's. A host that has no station yet answers
// each search with its address towards the asker instead, and keeps the one the first station connected to.
uint32_t local_address();
std::string ip_text(uint32_t ip);
// The subnet mask the game is given with its address: /24 as on a home network, /10 for a CGNAT address (100.64/10,
// where Tailscale puts each computer anywhere: 100.84.245.47 and 100.101.112.4 are not in one /24), then widened (to /8
// at most) until each node's address is in it, so that the nodes of a virtual LAN share a subnet as on a real one.
inline uint32_t ldn_mask_for(uint32_t own, const uint32_t* nodes, int n) {
    uint32_t mask = (own & 0xFFC00000u) == 0x64400000u ? 0xFFC00000u : 0xFFFFFF00u;
    for (int i = 0; i < n; i++)
        while (mask != 0xFF000000u && ((nodes[i] ^ own) & mask)) mask <<= 1;
    return mask;
}
// A private (10/8, 172.16/12, 192.168/16), link-local (169.254/16), CGNAT (100.64/10: Tailscale) or loopback address.
bool lan_private_ip(uint32_t ip);
std::string ldn_island_name(const ldn::NetworkInfo& info);  // the host island's name in its advertise data (UTF-8)

// Whether an island answers at a friend's address (host[:port], default 11452), in the background.
enum class AddressCheck { Idle, Running, Bad, NoAnswer, Found };
struct AddressResult {
    AddressCheck check = AddressCheck::Idle;
    std::string island;  // its name, when found
};
void address_check_start(const std::string& address);
AddressResult address_check_result();

}  // namespace nx
