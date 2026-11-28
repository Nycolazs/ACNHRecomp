// nn::socket's types, laid out as the game has them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

constexpr uint8_t kAfInet = 2;  // the Switch has no IPv6

struct SockAddrIn {
    uint8_t length;
    uint8_t family;
    uint16_t port;     // big-endian
    uint32_t address;  // big-endian
    uint8_t _zero_8[0x8];
};
static_assert(sizeof(SockAddrIn) == 0x10);

struct PollFd {
    int32_t fd;
    uint16_t events;
    uint16_t revents;
};
static_assert(sizeof(PollFd) == 0x8);

// POSIX's addrinfo and nn::socket::AddrInfo, which differ in the order of two pointers: the game reads the address at
// +0x20 of the one (main+e1640) and at +0x18 of the other (main+1270b0), so both hold it.
struct AddrInfo {
    int32_t flags;
    int32_t family;  // AddrInfo: its low byte
    int32_t socktype;
    int32_t protocol;
    uint32_t address_length;
    uint32_t _pad_14;
    SockAddrIn* address;        // addrinfo: the canonical name, which the game does not read
    SockAddrIn* posix_address;  // AddrInfo: not read by the game
    AddrInfo* next;
};
static_assert(offsetof(AddrInfo, address) == 0x18);
static_assert(offsetof(AddrInfo, posix_address) == 0x20);
static_assert(sizeof(AddrInfo) == 0x30);

struct HostEnt {
    char* name;
    char** aliases;
    int32_t address_type;
    int32_t address_length;
    uint32_t** addresses;  // up to a null
};
static_assert(sizeof(HostEnt) == 0x20);

}  // namespace nx
