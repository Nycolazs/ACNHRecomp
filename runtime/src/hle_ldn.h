// What nn::ldn (hle_ldn.cpp), nn::socket on its network (hle_vsock.cpp) and the link (ldn_link.cpp) share.
#pragma once
#include <cstdint>
#include <string>

#include "ldn_lan.h"
#include "types/ldn.h"

namespace nx {

bool ldn_enabled();          // the game is in a local play session (online.enabled or NX_LDN=1 when it started)
std::string ldn_visited_island();  // the host's island while this console is a guest there, else empty
bool ldn_net_up();           // a network exists: this console made or joined it
uint32_t ldn_own_ip();       // 0 without a network (host byte order, as every address here)
// 255.255.255.255 or the network's broadcast address: the current one, or one the game was given earlier in this
// network (a host's address changes when the first station joins over a virtual LAN).
bool ldn_is_broadcast(uint32_t ip);
bool ldn_is_own(uint32_t ip);  // this computer's address on the network, now or as the game was given it earlier
int ldn_peer_ips(uint32_t* out);  // the other nodes' addresses (8 at most): where a broadcast goes
// The address a host starts its network with: towards online.join / NX_LDN_JOIN's first private address when one is
// set (a virtual LAN's, which the game then has from the start), else local_address() (ldn_link.cpp).
uint32_t link_host_address();

void vsock_reset();  // the session is over: no socket stays open for the next one

// The link between consoles, ldn_mitm's protocol (ldn_link.cpp).
void link_host_start();
void link_stop();           // host or station: every connection ends (no lock of hle_ldn.cpp held)
void link_push_info();      // host: the NetworkInfo to every station
int link_scan(ldn::NetworkInfo* out, int max, const uint8_t* filter);  // hosts nearby: how many
// Joins the host of the scanned network with this BSSID, as this node (its address filled in here): the node it got,
// and the NetworkInfo; -1 on failure.
int link_join(const uint8_t* bssid, ldn::NodeInfo* node, ldn::NetworkInfo* info);

// What the settings screen shows.
struct LinkStatus {
    int players = 0;       // connected to this host, itself excluded
    bool hosting = false;  // the port is really open now
};
LinkStatus link_status();

// What the link asks hle_ldn.cpp.
bool ldn_link_info(ldn::NetworkInfo* out);  // the hosted network's
// host: a station's node in a free slot: its number, or -1. own_ip: this computer's address on the station's
// connection, which becomes the host's node address when it is the first station (0: keep it).
int ldn_link_add_node(const ldn::NodeInfo& node, uint32_t own_ip);
void ldn_link_remove_node(int node);
void ldn_link_set_info(const ldn::NetworkInfo& info);  // station: the host's new one
void ldn_link_lost();                                  // station: the host is gone
// A NetworkInfo from the network: whether its sizes and counts make sense (strings get terminated).
bool ldn_info_valid(ldn::NetworkInfo& info);

}  // namespace nx
