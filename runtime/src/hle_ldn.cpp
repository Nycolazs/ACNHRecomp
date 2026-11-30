// nn::ldn, local wireless play (the airport's "local play": visiting other islands nearby).
//
// Off by default, as on a console in airplane mode: Initialize answers ResultDeviceDisabled and the game says local
// play is unavailable (before, it reached the ipc stub, got no session object back and read through a null pointer).
//
// online.enabled or NX_LDN=1: local play between computers (docs/LOCAL_PLAY.md): the API answers as a console with
// wireless on, its network is ldn_mitm's over the local network (ldn_link.cpp), and every call is logged with what the game passed
// (configurations as hex).
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <mutex>
#include <string>

#include <nx/guest.h>
#include <nx/runtime.h>

#include "platform.h"
#include "config.h"
#include "hle_hostnet.h"
#include "hle_ldn.h"
#include "kernel.h"
#include "nextendo.h"
#include "ui/ui.h"

namespace nx {

namespace {

constexpr uint32_t kOk = 0;
constexpr uint32_t kLdnDeviceDisabled = (22u << 9) | 203u;  // ldn ResultDeviceDisabled (wireless off)
constexpr uint32_t kLdnInvalidState = (22u << 9) | 32u;     // ldn ResultInvalidState

// nn::ldn::State
enum State : uint32_t { None = 0, Initialized = 1, AccessPoint = 2, AccessPointCreated = 3, Station = 4, StationConnected = 5, Error = 6 };
const char* state_name(uint32_t s) {
    static const char* n[] = {"None", "Initialized", "AccessPoint", "AccessPointCreated", "Station", "StationConnected", "Error"};
    return s < 7 ? n[s] : "?";
}

// Read once, when the game starts local play, and held until it ends: turning the setting off in the middle of a visit
// would cut the game's sockets and leave the port open at the end.
std::atomic<bool> g_session{false};

bool wanted() {
    // Local-mode peer visits only (docs/LOCAL_PLAY.md). Nextendo mode uses Nintendo Online → Nextendo instead.
    return nextendo::ldn_wanted();
}

bool enabled() { return g_session; }

std::mutex g_lock;
uint32_t g_state = None;
std::shared_ptr<EventState> g_state_event;  // AttachStateChangeEvent's: signaled at every change of state
uint8_t g_advertise[0x180] = {};
uint64_t g_advertise_size = 0;

ldn::NetworkInfo g_info{};
uint8_t g_mac[6] = {};
uint8_t g_accept_policy = 0;
std::atomic<uint32_t> g_own_ip{0};  // this computer's address on the local network while in a network
// What GetIpv4Address and MakeBroadcastAddress told the game in this network (g_lock): a host's address can change when
// the first station joins over a virtual LAN (ldn_link_add_node), after the game made its broadcast address from the
// first one, and a datagram to that one must still reach the nodes.
uint32_t g_given_ip[4] = {}, g_given_bcast[8] = {}, g_logged_ip = 0, g_logged_mask = 0;

void remember(uint32_t* list, int n, uint32_t v) {
    for (int i = 0; i < n; i++) {
        if (list[i] == v) return;
        if (!list[i]) return void(list[i] = v);
    }
    list[n - 1] = v;
}

void forget_given() {
    std::memset(g_given_ip, 0, sizeof g_given_ip);
    std::memset(g_given_bcast, 0, sizeof g_given_bcast);
    g_logged_ip = g_logged_mask = 0;
}

// The mask for this computer's address, covering every node's (g_lock held).
uint32_t mask_locked() {
    uint32_t ips[ldn::kNodeCountMax];
    int n = 0;
    for (const ldn::NodeInfo& node : g_info.ldn.nodes)
        if (node.is_connected && node.ipv4_address) ips[n++] = node.ipv4_address;
    return ldn_mask_for(g_own_ip, ips, n);
}

void random_bytes(uint8_t* p, size_t n) {
    static std::mt19937_64 gen{std::random_device{}()};
    for (size_t i = 0; i < n; i++) p[i] = uint8_t(gen());
}

void ensure_mac() {
    if (g_mac[0] || g_mac[1]) return;
    random_bytes(g_mac, 6);
    g_mac[0] = (g_mac[0] | 2) & 0xFE;  // locally administered, unicast
}

uint32_t g_disconnect_reason = 0;  // nn::ldn::DisconnectReason: 6 = signal lost

// The network this console hosts, from what CreateNetwork was given. sec_param: CreateNetworkPrivate's.
// host_ip: link_host_address(), worked out before g_lock (online.join's names resolved there could wait on DNS)
void make_network(const ldn::NetworkConfig& cfg, const ldn::SecurityConfig& sec, const ldn::SecurityParameter* param,
                  const ldn::UserConfig& user, uint32_t host_ip) {
    ensure_mac();
    g_info = {};
    g_info.network_id.intent_id = cfg.intent_id;
    if (param) {
        std::memcpy(g_info.ldn.security_parameter, param->data, sizeof param->data);
        std::memcpy(g_info.network_id.session_id, param->session_id, sizeof param->session_id);
    } else {
        random_bytes(g_info.ldn.security_parameter, sizeof g_info.ldn.security_parameter);
        random_bytes(g_info.network_id.session_id, sizeof g_info.network_id.session_id);
    }

    ldn::CommonNetworkInfo& common = g_info.common;
    std::memcpy(common.bssid, g_mac, 6);
    uint8_t r[8];
    random_bytes(r, 8);
    char ssid[33];
    std::snprintf(ssid, sizeof ssid, "ACNHRecomp%02x%02x%02x%02x", r[0], r[1], r[2], r[3]);
    common.ssid.length = uint8_t(std::strlen(ssid));
    std::memcpy(common.ssid.name, ssid, std::strlen(ssid));
    common.channel = cfg.channel ? cfg.channel : 6;
    common.link_level = 3;
    common.network_type = 2;  // ldn

    ldn::LdnNetworkInfo& net = g_info.ldn;
    net.security_mode = sec.security_mode;
    net.station_accept_policy = g_accept_policy;
    net.node_count_max = cfg.node_count_max >= 1 && cfg.node_count_max <= 8 ? cfg.node_count_max : 8;
    net.node_count = 1;
    const uint32_t ip = host_ip;
    g_own_ip = ip;
    forget_given();
    ldn::NodeInfo& node = net.nodes[0];
    node.ipv4_address = ip;
    std::memcpy(node.mac_address, g_mac, 6);
    node.node_id = 0;
    node.is_connected = 1;
    std::memcpy(node.user_name, user.user_name, 0x20);
    node.local_communication_version = cfg.local_communication_version;
    net.advertise_data_size = uint16_t(g_advertise_size);
    std::memcpy(net.advertise_data, g_advertise, size_t(g_advertise_size));
    std::memcpy(&net.authentication_id, r, 8);
}

std::string hex(const void* p, size_t n) {
    std::string s;
    if (!p) return "(null)";
    const auto* b = static_cast<const uint8_t*>(p);
    char t[4];
    for (size_t i = 0; i < n; i++) {
        std::snprintf(t, sizeof t, "%02x", b[i]);
        s += t;
        if (i % 4 == 3 && i + 1 < n) s += ' ';
    }
    return s;
}

void signal_change() {
    if (g_state_event) {
        g_state_event->signaled = true;
        notify_all();
    }
}

void set_state(uint32_t s) {
    if (g_state == s) return;
    log("ldn: state %s -> %s", state_name(g_state), state_name(s));
    g_state = s;
    signal_change();
}

void disabled(CPU& c) {
    if (!wanted()) return void(c.x[0] = kLdnDeviceDisabled);
    c.x[0] = kOk;
}

void Initialize(CPU& c) {
    if (!wanted()) {  // the game only says nothing and goes back to Orville: show where the setting is
        ui::ui_open_online();
        return void(c.x[0] = kLdnDeviceDisabled);
    }
    g_session = true;
    hostnet_release_kept();  // after it, and with no lock held
#if defined(__ANDROID__)
    plat::wifi_multicast(true);  // the searches are broadcasts, which a phone's Wi-Fi drops without the lock
#endif
    std::lock_guard lk(g_lock);
    log("ldn: Initialize (%s)", hle_current_name());
    if (g_state == None) set_state(Initialized);
    c.x[0] = kOk;
}

void Finalize(CPU& c) {
    if (enabled()) {  // whatever the setting says by now: the link and the port end with the session
        link_stop();
        vsock_reset();
        hostnet_local_play_ended();  // before g_session is false: the game shows the session's error after this
    }
#if defined(__ANDROID__)
    plat::wifi_multicast(false);
#endif
    std::lock_guard lk(g_lock);
    if (enabled()) log("ldn: Finalize");
    g_session = false;
    g_own_ip = 0;
    g_state = None;
    c.x[0] = kOk;
}

void GetState(CPU& c) {
    std::lock_guard lk(g_lock);
    c.x[0] = enabled() ? g_state : None;
}

// AttachStateChangeEvent(os::SystemEventType*): a system event of ours, signaled at each change of state.
void AttachStateChangeEvent(CPU& c) {
    const uint64_t out = c.x[0];
    auto e = std::make_shared<EventState>();
    auto r = std::make_shared<KEvent>(), w = std::make_shared<KEvent>();
    r->state = w->state = e;
    uint32_t hr = handle_add(r), hw = handle_add(w);
    static const uint64_t attach =
        find_symbol("_ZN2nn2os17AttachSystemEventEPNS0_15SystemEventTypeEjbjbNS0_14EventClearModeE");
    uint64_t saved[8];
    for (int k = 0; k < 8; k++) saved[k] = c.x[k];
    c.x[0] = out, c.x[1] = hr, c.x[2] = 1, c.x[3] = hw, c.x[4] = 1, c.x[5] = 1;  // auto clear
    if (attach) call(c, attach);
    for (int k = 0; k < 8; k++) c.x[k] = saved[k];
    std::lock_guard lk(g_lock);
    g_state_event = e;
    if (enabled()) log("ldn: AttachStateChangeEvent(%#llx)", (unsigned long long)out);
}

void OpenAccessPoint(CPU& c) {
    std::lock_guard lk(g_lock);
    log("ldn: OpenAccessPoint (state %s)", state_name(g_state));
    if (g_state != Initialized) return void(c.x[0] = kLdnInvalidState);
    set_state(AccessPoint);
    c.x[0] = kOk;
}

void CloseAccessPoint(CPU& c) {
    link_stop();
    std::lock_guard lk(g_lock);
    log("ldn: CloseAccessPoint (state %s)", state_name(g_state));
    g_own_ip = 0;
    set_state(Initialized);
    c.x[0] = kOk;
}

void OpenStation(CPU& c) {
    std::lock_guard lk(g_lock);
    log("ldn: OpenStation (state %s)", state_name(g_state));
    if (g_state != Initialized) return void(c.x[0] = kLdnInvalidState);
    set_state(Station);
    c.x[0] = kOk;
}

void CloseStation(CPU& c) {
    link_stop();
    std::lock_guard lk(g_lock);
    log("ldn: CloseStation (state %s)", state_name(g_state));
    g_own_ip = 0;
    set_state(Initialized);
    c.x[0] = kOk;
}

// CreateNetwork(const NetworkConfig&, const SecurityConfig&, const UserConfig&)
void CreateNetwork(CPU& c) {
    const uint32_t host_ip = link_host_address();
    std::lock_guard lk(g_lock);
    log("ldn: CreateNetwork network config %s", hex(as<void>(c.x[0]), sizeof(ldn::NetworkConfig)).c_str());
    log("ldn:   security config %s", hex(as<void>(c.x[1]), sizeof(ldn::SecurityConfig)).c_str());
    log("ldn:   user config %s", hex(as<void>(c.x[2]), sizeof(ldn::UserConfig)).c_str());
    if (g_state != AccessPoint) return void(c.x[0] = kLdnInvalidState);
    make_network(*as<ldn::NetworkConfig>(c.x[0]), *as<ldn::SecurityConfig>(c.x[1]), nullptr,
                 *as<ldn::UserConfig>(c.x[2]), host_ip);
    link_host_start();
    set_state(AccessPointCreated);
    c.x[0] = kOk;
}

// CreateNetworkPrivate(network, security, SecurityParameter, user, int count, const AddressEntry*)
void CreateNetworkPrivate(CPU& c) {
    const uint32_t host_ip = link_host_address();
    std::lock_guard lk(g_lock);
    log("ldn: CreateNetworkPrivate network %s count %d", hex(as<void>(c.x[0]), sizeof(ldn::NetworkConfig)).c_str(),
        int(c.x[4]));
    if (g_state != AccessPoint) return void(c.x[0] = kLdnInvalidState);
    make_network(*as<ldn::NetworkConfig>(c.x[0]), *as<ldn::SecurityConfig>(c.x[1]), as<ldn::SecurityParameter>(c.x[2]),
                 *as<ldn::UserConfig>(c.x[3]), host_ip);
    link_host_start();
    set_state(AccessPointCreated);
    c.x[0] = kOk;
}

void DestroyNetwork(CPU& c) {
    link_stop();
    std::lock_guard lk(g_lock);
    log("ldn: DestroyNetwork (state %s)", state_name(g_state));
    g_own_ip = 0;
    if (g_state == AccessPointCreated) set_state(AccessPoint);
    c.x[0] = kOk;
}

// SetAdvertiseData(const void*, size_t): what the host shows to stations that scan (the island, the player).
void SetAdvertiseData(CPU& c) {
    std::lock_guard lk(g_lock);
    const uint64_t n = c.x[1];
    log("ldn: SetAdvertiseData %llu bytes: %s", (unsigned long long)n,
        hex(reinterpret_cast<void*>(c.x[0]), size_t(std::min<uint64_t>(n, sizeof g_advertise))).c_str());
    if (n > sizeof g_advertise) return void(c.x[0] = kLdnInvalidState);
    if (n && c.x[0]) std::memcpy(g_advertise, reinterpret_cast<void*>(c.x[0]), n);
    g_advertise_size = n;
    if (g_state == AccessPointCreated) {
        g_info.ldn.advertise_data_size = uint16_t(n);
        std::memset(g_info.ldn.advertise_data, 0, sizeof g_info.ldn.advertise_data);
        std::memcpy(g_info.ldn.advertise_data, g_advertise, size_t(n));
    }
    c.x[0] = kOk;
}

void SetStationAcceptPolicy(CPU& c) {
    log("ldn: SetStationAcceptPolicy(%u)", uint32_t(c.x[0]));
    std::lock_guard lk(g_lock);
    g_accept_policy = uint8_t(c.x[0]);
    g_info.ldn.station_accept_policy = g_accept_policy;
    c.x[0] = kOk;
}

// Scan(NetworkInfo* out, int* count, int buffer count, const ScanFilter&, int channel): the hosts ldn_link.cpp finds.
void Scan(CPU& c) {
    log("ldn: %s(out %#llx, count %#llx, max %d, filter %s, channel %d)", hle_current_name(), (unsigned long long)c.x[0],
        (unsigned long long)c.x[1], int(c.x[2]), hex(reinterpret_cast<void*>(c.x[3]), 0x60).c_str(), int(c.x[4]));
    const int found = c.x[0] && c.x[3] ? link_scan(as<ldn::NetworkInfo>(c.x[0]), int(c.x[2]), as<const uint8_t>(c.x[3]))
                                       : 0;
    if (found) log("ldn: Scan found %d", found);
    if (c.x[1]) *reinterpret_cast<int32_t*>(c.x[1]) = found;
    c.x[0] = kOk;
}

// Connect(const NetworkInfo&, const SecurityConfig&, const UserConfig&, int version, ConnectOption)
void Connect(CPU& c) {
    log("ldn: %s(network %s ..., version %d, option %u)", hle_current_name(),
        hex(reinterpret_cast<void*>(c.x[0]), 0x40).c_str(), int(c.x[3]), uint32_t(c.x[4]));
    std::lock_guard lk(g_lock);
    if (g_state != Station) return void(c.x[0] = kLdnInvalidState);
    ensure_mac();
    const auto* net = as<ldn::NetworkInfo>(c.x[0]);
    const auto* user = as<ldn::UserConfig>(c.x[2]);

    // This node as ldn_mitm sends it; link_join fills in the address
    ldn::NodeInfo me{};
    std::memcpy(me.mac_address, g_mac, 6);
    me.is_connected = 1;
    std::memcpy(me.user_name, user->user_name, 0x20);
    me.local_communication_version = uint16_t(c.x[3]);

    ldn::NetworkInfo info;
    const int node = link_join(net->common.bssid, &me, &info);
    if (node < 0) {
        log("ldn: could not join");
        return void(c.x[0] = kLdnInvalidState);
    }
    g_info = info;
    const uint32_t ip = g_info.ldn.nodes[node].ipv4_address;
    g_own_ip = ip;
    forget_given();
    g_disconnect_reason = 0;
    log("ldn: joined as node %d, %#x", node, ip);
    set_state(StationConnected);
    c.x[0] = kOk;
}

void Disconnect(CPU& c) {
    link_stop();
    std::lock_guard lk(g_lock);
    log("ldn: Disconnect (state %s)", state_name(g_state));
    g_own_ip = 0;
    if (g_state == StationConnected) set_state(Station);
    c.x[0] = kOk;
}

// GetNetworkInfo(NetworkInfo*): the network this console made or joined.
void GetNetworkInfo(CPU& c) {
    log("ldn: GetNetworkInfo(%#llx) in state %s", (unsigned long long)c.x[0], state_name(g_state));
    std::lock_guard lk(g_lock);
    const bool up = g_state == AccessPointCreated || g_state == StationConnected;
    if (c.x[0]) *as<ldn::NetworkInfo>(c.x[0]) = up ? g_info : ldn::NetworkInfo{};
    c.x[0] = up ? kOk : kLdnInvalidState;
}

void GetNetworkConfig(CPU& c) {
    log("ldn: GetNetworkConfig(%#llx)", (unsigned long long)c.x[0]);
    std::lock_guard lk(g_lock);
    const bool up = g_state == AccessPointCreated || g_state == StationConnected;
    if (c.x[0]) {
        auto* o = as<ldn::NetworkConfig>(c.x[0]);
        *o = {};
        if (up) {
            o->intent_id = g_info.network_id.intent_id;
            o->channel = g_info.common.channel;
            o->node_count_max = g_info.ldn.node_count_max;
            o->local_communication_version = g_info.ldn.nodes[0].local_communication_version;
        }
    }
    c.x[0] = up ? kOk : kLdnInvalidState;
}

void GetSecurityParameter(CPU& c) {
    log("ldn: GetSecurityParameter(%#llx)", (unsigned long long)c.x[0]);
    std::lock_guard lk(g_lock);
    const bool up = g_state == AccessPointCreated || g_state == StationConnected;
    if (c.x[0]) {
        auto* o = as<ldn::SecurityParameter>(c.x[0]);
        *o = {};
        if (up) {
            std::memcpy(o->data, g_info.ldn.security_parameter, sizeof o->data);
            std::memcpy(o->session_id, g_info.network_id.session_id, sizeof o->session_id);
        }
    }
    c.x[0] = up ? kOk : kLdnInvalidState;
}

// GetIpv4Address(Ipv4Address*, SubnetMask*): this console's on the network, and a mask that holds every node
// (ldn_mask_for). Logged when either changes: the game asks every frame.
void GetIpv4Address(CPU& c) {
    std::lock_guard lk(g_lock);
    const uint32_t ip = g_own_ip, mask = mask_locked();
    if (ip != g_logged_ip || mask != g_logged_mask) {
        log("ldn: GetIpv4Address in state %s: %s mask %s", state_name(g_state), ip_text(ip).c_str(), ip_text(mask).c_str());
        g_logged_ip = ip, g_logged_mask = mask;
    }
    if (ip) {
        remember(g_given_ip, 4, ip);
        remember(g_given_bcast, 8, ip | ~mask);
    }
    if (c.x[0]) *reinterpret_cast<uint32_t*>(c.x[0]) = ip;
    if (c.x[1]) *reinterpret_cast<uint32_t*>(c.x[1]) = mask;
    c.x[0] = kOk;
}

// MakeBroadcastAddress(Ipv4Address, SubnetMask) -> Ipv4Address
void MakeBroadcastAddress(CPU& c) {
    const uint32_t ip = uint32_t(c.x[0]), mask = uint32_t(c.x[1]), b = (ip & mask) | ~mask;
    {
        std::lock_guard lk(g_lock);
        remember(g_given_bcast, 8, b);
    }
    c.x[0] = b;
}

void GetDisconnectReason(CPU& c) {
    log("ldn: GetDisconnectReason");
    c.x[0] = g_disconnect_reason;
}

void Reject(CPU& c) {
    log("ldn: Reject(%#x)", uint32_t(c.x[0]));
    c.x[0] = kOk;
}

}  // namespace

std::string ldn_visited_island() {
    std::lock_guard lk(g_lock);
    return g_state == StationConnected ? ldn_island_name(g_info) : std::string();
}

bool ldn_enabled() { return g_session; }

bool ldn_net_up() { return g_own_ip != 0; }
uint32_t ldn_own_ip() { return g_own_ip; }
bool ldn_is_broadcast(uint32_t ip) {
    if (ip == 0xFFFFFFFFu) return true;
    std::lock_guard lk(g_lock);
    if (!g_own_ip) return false;
    if (ip == (g_own_ip | ~mask_locked())) return true;
    return std::find(g_given_bcast, g_given_bcast + 8, ip) != g_given_bcast + 8;
}

bool ldn_is_own(uint32_t ip) {
    if (!ip) return false;
    std::lock_guard lk(g_lock);
    return ip == g_own_ip || std::find(g_given_ip, g_given_ip + 4, ip) != g_given_ip + 4;
}

bool ldn_info_valid(ldn::NetworkInfo& info) {
    const uint8_t max = info.ldn.node_count_max, count = info.ldn.node_count;
    if (info.common.ssid.length > 32 || max < 1 || max > 8 || count < 1 || count > max ||
        info.ldn.advertise_data_size > sizeof g_advertise)
        return false;
    info.common.ssid.name[32] = 0;
    for (int i = 0; i < ldn::kNodeCountMax; i++) {
        ldn::NodeInfo& node = info.ldn.nodes[i];
        if (!node.is_connected) {
            node = {};
            continue;
        }
        node.is_connected = 1;
        node.node_id = uint8_t(i);
        node.user_name[32] = 0;
    }
    return true;
}

bool ldn_link_info(ldn::NetworkInfo* out) {
    std::lock_guard lk(g_lock);
    if (g_state != AccessPointCreated) return false;
    *out = g_info;
    return true;
}

int ldn_link_add_node(const ldn::NodeInfo& station, uint32_t own_ip) {
    std::lock_guard lk(g_lock);
    if (g_state != AccessPointCreated) return -1;
    if (own_ip && g_info.ldn.node_count == 1) {  // the network the first station came through: a virtual LAN's address
        if (own_ip != g_own_ip)
            log("ldn: this host's address on the network is now %s (the game was given %s)", ip_text(own_ip).c_str(),
                ip_text(g_own_ip).c_str());
        g_info.ldn.nodes[0].ipv4_address = own_ip;
        g_own_ip = own_ip;
    }
    const int max = g_info.ldn.node_count_max;
    for (int i = 1; i < max && i < ldn::kNodeCountMax; i++) {
        ldn::NodeInfo& node = g_info.ldn.nodes[i];
        if (node.is_connected) continue;
        node = station;  // its address, MAC, name and version as it sent them
        node.node_id = uint8_t(i);
        node.is_connected = 1;
        node.user_name[32] = 0;
        g_info.ldn.node_count++;
        signal_change();
        return i;
    }
    return -1;
}

void ldn_link_remove_node(int n) {
    std::lock_guard lk(g_lock);
    ldn::NodeInfo& node = g_info.ldn.nodes[n];
    if (!node.is_connected) return;
    node = {};
    g_info.ldn.node_count--;
    signal_change();
}

int ldn_peer_ips(uint32_t* out) {
    std::lock_guard lk(g_lock);
    int n = 0;
    if (g_state != AccessPointCreated && g_state != StationConnected) return 0;
    for (const ldn::NodeInfo& node : g_info.ldn.nodes) {
        const uint32_t ip = node.ipv4_address;
        if (node.is_connected && ip && ip != g_own_ip) out[n++] = ip;
    }
    return n;
}

void ldn_link_set_info(const ldn::NetworkInfo& info) {
    std::lock_guard lk(g_lock);
    if (g_state != StationConnected) return;
    g_info = info;
    signal_change();
}

void ldn_link_lost() {
    std::lock_guard lk(g_lock);
    if (g_state != StationConnected) return;
    g_own_ip = 0;
    g_disconnect_reason = 6;
    set_state(Error);
}

NX_HLE("_ZN2nn3ldn10InitializeEv", Initialize);
NX_HLE("_ZN2nn3ldn16InitializeSystemEv", Initialize);
NX_HLE("_ZN2nn3ldn16InitializeSystemEi", Initialize);
NX_HLE("_ZN2nn3ldn17InitializeMonitorEv", disabled);
NX_HLE("_ZN2nn3ldn8FinalizeEv", Finalize);
NX_HLE("_ZN2nn3ldn14FinalizeSystemEv", Finalize);
NX_HLE("_ZN2nn3ldn15FinalizeMonitorEv", Finalize);
NX_HLE("_ZN2nn3ldn8GetStateEv", GetState);
NX_HLE("_ZN2nn3ldn22AttachStateChangeEventEPNS_2os15SystemEventTypeE", AttachStateChangeEvent);
NX_HLE("_ZN2nn3ldn15OpenAccessPointEv", OpenAccessPoint);
NX_HLE("_ZN2nn3ldn16CloseAccessPointEv", CloseAccessPoint);
NX_HLE("_ZN2nn3ldn11OpenStationEv", OpenStation);
NX_HLE("_ZN2nn3ldn12CloseStationEv", CloseStation);
NX_HLE("_ZN2nn3ldn13CreateNetworkERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_10UserConfigE", CreateNetwork);
NX_HLE("_ZN2nn3ldn20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_"
       "10UserConfigEiPKNS0_12AddressEntryE",
       CreateNetworkPrivate);
NX_HLE("_ZN2nn3ldn14DestroyNetworkEv", DestroyNetwork);
NX_HLE("_ZN2nn3ldn16SetAdvertiseDataEPKvm", SetAdvertiseData);
NX_HLE("_ZN2nn3ldn22SetStationAcceptPolicyENS0_12AcceptPolicyE", SetStationAcceptPolicy);
NX_HLE("_ZN2nn3ldn4ScanEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", Scan);
NX_HLE("_ZN2nn3ldn11ScanPrivateEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", Scan);
NX_HLE("_ZN2nn3ldn7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEiNS0_13ConnectOptionE", Connect);
NX_HLE("_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_"
       "10UserConfigEiNS0_13ConnectOptionE",
       Connect);
NX_HLE("_ZN2nn3ldn10DisconnectEv", Disconnect);
NX_HLE("_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoE", GetNetworkInfo);
NX_HLE("_ZN2nn3ldn16GetNetworkConfigEPNS0_13NetworkConfigE", GetNetworkConfig);
NX_HLE("_ZN2nn3ldn20GetSecurityParameterEPNS0_17SecurityParameterE", GetSecurityParameter);
NX_HLE("_ZN2nn3ldn14GetIpv4AddressEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE", GetIpv4Address);
NX_HLE("_ZN2nn3ldn20MakeBroadcastAddressENS0_11Ipv4AddressENS0_10SubnetMaskE", MakeBroadcastAddress);
NX_HLE("_ZN2nn3ldn19GetDisconnectReasonEv", GetDisconnectReason);
NX_HLE("_ZN2nn3ldn6RejectENS0_11Ipv4AddressE", Reject);

}  // namespace nx
