// The game's sockets on the host (runtime/src/hle_hostnet.cpp), called as the game calls them, against plain sockets
// on loopback: Pia's NAT check and session on one port, options, errno values. Contacts nothing outside this computer.
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>

#include <nx/cpu.h>

#include "hle_hostnet.h"
#include "ldn_net.h"
#include "nextendo.h"

namespace nx {
void log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}
uint64_t kernel_alloc(uint64_t size, uint64_t) { return uint64_t(std::calloc(1, size)); }
bool ldn_enabled() { return false; }
namespace nextendo {
bool online_services_active() { return true; }
bool redirect_host(const std::string&, std::string&) { return false; }
void remember_sni(uint32_t, const std::string&) {}
std::string server_ip() { return "127.0.0.1"; }
}  // namespace nextendo
}  // namespace nx

using namespace nx;

static int g_failed = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);     \
            g_failed++;                                                  \
        }                                                                \
    } while (0)

// The Switch's numbers.
enum { kDgram = 2, kSolSocket = 0xFFFF, kBroadcast = 0x20, kRcvBuf = 0x1002, kRcvTimeo = 0x1006 };
enum { kEACCES = 13, kEAGAIN = 11, kEDESTADDRREQ = 89, kENOTCONN = 107 };

template <typename... A>
static int64_t guest(void (*f)(CPU&), A... args) {
    static thread_local CPU c;
    const uint64_t v[] = {uint64_t(args)..., 0};
    for (size_t i = 0; i < sizeof...(args); i++) c.x[i] = v[i];
    f(c);
    return int64_t(c.x[0]);
}

static SockAddrIn loopback(uint16_t port) { return {sizeof(SockAddrIn), kAfInet, htons(port), htonl(INADDR_LOOPBACK), {}}; }

static int guest_socket() { return int(guest(hostnet_Socket, 2, kDgram, 17)); }
static int64_t guest_bind(int fd, uint16_t port) {
    SockAddrIn a = loopback(port);
    return guest(hostnet_Bind, fd, &a, sizeof a);
}
static uint16_t guest_port(int fd) {
    SockAddrIn a{};
    uint32_t len = sizeof a;
    guest(hostnet_GetSockName, fd, &a, &len);
    return ntohs(a.port);
}
static int guest_option(int fd, int name) {
    int32_t v = 0;
    uint32_t len = sizeof v;
    guest(hostnet_GetSockOpt, fd, kSolSocket, name, &v, &len);
    return v;
}
static void guest_set(int fd, int name, int32_t v) { guest(hostnet_SetSockOpt, fd, kSolSocket, name, &v, sizeof v); }
static void guest_timeout(int fd, int64_t sec, int64_t usec) {
    const int64_t t[2] = {sec, usec};
    guest(hostnet_SetSockOpt, fd, kSolSocket, kRcvTimeo, t, sizeof t);
}
static int guest_errno() { return int(guest(hostnet_GetLastErrno)); }

int main() {
    net_init();
    const sock_t peer = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in pa = ipv4(INADDR_LOOPBACK, 0);
    socklen_t pl = sizeof pa;
    bind(peer, reinterpret_cast<sockaddr*>(&pa), sizeof pa);
    getsockname(peer, reinterpret_cast<sockaddr*>(&pa), &pl);
    char buf[256];

    // Pia: a NAT check from port P, the socket closed, the session's socket bound to P again. The kept host socket
    // (hle_hostnet.cpp, Parked) must act as the new socket the game made: its options, and nothing of the old one's.
    const int nat = guest_socket();
    guest_timeout(nat, 0, 50000);
    guest_set(nat, kBroadcast, 1);
    CHECK(guest_bind(nat, 0) == 0);
    const uint16_t port = guest_port(nat);
    const sockaddr_in here = ipv4(INADDR_LOOPBACK, port);
    sendto(peer, "late", 4, 0, reinterpret_cast<const sockaddr*>(&here), sizeof here);  // unread when it closes
    CHECK(guest(hostnet_Close, nat) == 0);
    sendto(peer, "later", 5, 0, reinterpret_cast<const sockaddr*>(&here), sizeof here);  // no socket there

    const int session = guest_socket();
    const int fresh_buf = guest_option(session, kRcvBuf);
    guest_set(session, kRcvBuf, 20000);
    const int want_buf = guest_option(session, kRcvBuf);
    CHECK(want_buf != fresh_buf);
    guest_timeout(session, 0, 200000);
    CHECK(guest_bind(session, port) == 0);
    CHECK(guest_port(session) == port);
    CHECK(guest_option(session, kRcvBuf) == want_buf);
    CHECK(guest_option(session, kBroadcast) == 0);
    const auto t0 = std::chrono::steady_clock::now();
    const int64_t stale = guest(hostnet_Recv, session, buf, sizeof buf, 0);
    const auto waited = std::chrono::steady_clock::now() - t0;
    CHECK(stale == -1);  // neither datagram was for this socket
    CHECK(guest_errno() == kEAGAIN);  // the timeout, on every host
    CHECK(stale != -1 || waited >= std::chrono::milliseconds(150));  // its own timeout, not the old socket's
    sendto(peer, "hello", 5, 0, reinterpret_cast<const sockaddr*>(&here), sizeof here);
    CHECK(guest(hostnet_Recv, session, buf, sizeof buf, 0) == 5);

    // A timeout under a millisecond is still a timeout (Windows counts in whole ones, and 0 is none).
    guest_timeout(session, 0, 300);
    CHECK(guest(hostnet_Recv, session, buf, sizeof buf, 0) == -1);
    CHECK(guest_errno() == kEAGAIN);

    // The same port at another address: a new socket there, not the kept one.
    const int one = guest_socket();
    CHECK(guest_bind(one, 0) == 0);
    const uint16_t moved = guest_port(one);
    guest(hostnet_Close, one);
    const int any = guest_socket();
    SockAddrIn at_any = {sizeof at_any, kAfInet, htons(moved), 0, {}};
    CHECK(guest(hostnet_Bind, any, &at_any, sizeof at_any) == 0);
    SockAddrIn got{};
    uint32_t got_len = sizeof got;
    guest(hostnet_GetSockName, any, &got, &got_len);
    CHECK(got.address == 0 && ntohs(got.port) == moved);

    // Errors keep their own numbers.
    const int s = guest_socket();
    CHECK(guest(hostnet_Send, s, "x", 1, 0) == -1);
#ifdef __linux__  // elsewhere: ENOTCONN
    CHECK(guest_errno() == kEDESTADDRREQ);
    SockAddrIn all = {sizeof all, kAfInet, htons(9), 0xFFFFFFFFu, {}};
    CHECK(guest(hostnet_SendTo, s, "x", 1, 0, &all, sizeof all) == -1);
    CHECK(guest_errno() == kEACCES);  // no SO_BROADCAST: refused here, nothing is sent
#else
    CHECK(guest_errno() == kENOTCONN || guest_errno() == kEDESTADDRREQ);
#endif
    guest(hostnet_Close, s);

    // Nobody at the port: a UDP socket that is not connected does not report it (Windows would, without
    // SIO_UDP_CONNRESET), and it goes on receiving.
    const int lone = guest_socket();
    CHECK(guest_bind(lone, 0) == 0);
    const sock_t gone = socket(AF_INET, SOCK_DGRAM, 0);  // a port nobody has any more
    sockaddr_in ga = ipv4(INADDR_LOOPBACK, 0);
    socklen_t gl = sizeof ga;
    bind(gone, reinterpret_cast<sockaddr*>(&ga), sizeof ga);
    getsockname(gone, reinterpret_cast<sockaddr*>(&ga), &gl);
    sock_close(gone);
    SockAddrIn closed = loopback(ntohs(ga.sin_port));
    guest_timeout(lone, 0, 100000);
    CHECK(guest(hostnet_SendTo, lone, "x", 1, 0, &closed, sizeof closed) == 1);
    CHECK(guest(hostnet_Recv, lone, buf, sizeof buf, 0) == -1);
    CHECK(guest_errno() == kEAGAIN);

    guest(hostnet_Close, session);
    guest(hostnet_Close, lone);
    guest(hostnet_Close, any);
    sock_close(peer);
    if (!g_failed) std::printf("hostnet_test: all passed\n");
    return g_failed ? 1 : 0;
}
