// nn::ldn's types, laid out as the game has them. ldn_mitm's packets carry NetworkInfo and NodeInfo as they are, so the
// structs are packed: they lie over guest memory and packet buffers alike (their natural layout has no padding).
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx::ldn {

#pragma pack(push, 1)

struct IntentId {
    int64_t local_communication_id;
    uint8_t _reserved_8[0x2];
    uint16_t scene_id;
    uint8_t _reserved_c[0x4];
};

struct NetworkId {
    IntentId intent_id;
    uint8_t session_id[0x10];
};

struct Ssid {
    uint8_t length;
    char name[33];
};

struct CommonNetworkInfo {
    uint8_t bssid[6];  // the host's MAC address
    Ssid ssid;
    uint16_t channel;
    uint8_t link_level;
    uint8_t network_type;  // 2: ldn
    uint8_t _reserved_2c[0x4];
};

struct NodeInfo {
    uint32_t ipv4_address;  // host byte order
    uint8_t mac_address[6];
    uint8_t node_id;
    uint8_t is_connected;
    char user_name[33];
    uint8_t _reserved_2d;
    uint16_t local_communication_version;
    uint8_t _reserved_30[0x10];
};

constexpr int kNodeCountMax = 8;

struct LdnNetworkInfo {
    uint8_t security_parameter[0x10];
    uint16_t security_mode;
    uint8_t station_accept_policy;
    uint8_t _reserved_13[0x3];
    uint8_t node_count_max;
    uint8_t node_count;
    NodeInfo nodes[kNodeCountMax];  // [0]: the host
    uint8_t _reserved_218[0x2];
    uint16_t advertise_data_size;
    uint8_t advertise_data[0x180];
    uint8_t _reserved_39c[0x8c];
    uint64_t authentication_id;
};

struct NetworkInfo {
    NetworkId network_id;
    CommonNetworkInfo common;
    LdnNetworkInfo ldn;
};

struct NetworkConfig {
    IntentId intent_id;
    uint16_t channel;
    uint8_t node_count_max;
    uint8_t _reserved_13;
    uint16_t local_communication_version;
    uint8_t _reserved_16[0xa];
};

struct SecurityConfig {
    uint16_t security_mode;
    uint16_t passphrase_size;
    uint8_t passphrase[0x40];
};

struct UserConfig {
    char user_name[33];
    uint8_t _unk_21[0xf];
};

struct SecurityParameter {
    uint8_t data[0x10];
    uint8_t session_id[0x10];
};

#pragma pack(pop)

static_assert(sizeof(IntentId) == 0x10);
static_assert(sizeof(NetworkId) == 0x20);
static_assert(sizeof(Ssid) == 0x22);
static_assert(offsetof(CommonNetworkInfo, channel) == 0x28);
static_assert(sizeof(CommonNetworkInfo) == 0x30);
static_assert(offsetof(NodeInfo, user_name) == 0xc);
static_assert(offsetof(NodeInfo, local_communication_version) == 0x2e);
static_assert(sizeof(NodeInfo) == 0x40);
static_assert(offsetof(LdnNetworkInfo, node_count_max) == 0x16);
static_assert(offsetof(LdnNetworkInfo, nodes) == 0x18);
static_assert(offsetof(LdnNetworkInfo, advertise_data_size) == 0x21a);
static_assert(offsetof(LdnNetworkInfo, authentication_id) == 0x428);
static_assert(sizeof(LdnNetworkInfo) == 0x430);
static_assert(offsetof(NetworkInfo, common) == 0x20);
static_assert(offsetof(NetworkInfo, ldn) == 0x50);
static_assert(sizeof(NetworkInfo) == 0x480);
static_assert(offsetof(NetworkConfig, local_communication_version) == 0x14);
static_assert(sizeof(NetworkConfig) == 0x20);
static_assert(sizeof(SecurityConfig) == 0x44);
static_assert(sizeof(UserConfig) == 0x30);
static_assert(sizeof(SecurityParameter) == 0x20);

}  // namespace nx::ldn
