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
#include "online_diag.h"

static std::string g_log;

namespace nx {
void log(const char* fmt, ...) {
    char line[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    g_log += std::string(line) + "\n";
}
uint64_t kernel_alloc(uint64_t size, uint64_t) { return uint64_t(std::calloc(1, size)); }
bool ldn_enabled() { return false; }
namespace nextendo {
bool online_services_active() { return true; }
bool redirect_host(const std::string&, std::string&) { return false; }
void remember_sni(uint32_t, const std::string&) {}
std::string server_ip() { return "192.0.2.1"; }  // never sent to (RFC 5737)
std::string nat_ip() { return "192.0.2.2"; }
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

static void put(uint8_t* p, uint32_t kind, uint32_t port, uint32_t ip, uint32_t asked) {
    const uint32_t w[4] = {htonl(kind), htonl(port), htonl(ip), htonl(asked)};
    std::memcpy(p, w, sizeof w);
}

static bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

// What goes in the log (online_diag.h).
static void diag_test() {
    const auto is = [](uint32_t ip, const char* what) { return std::string(address_class(ip)) == what; };
    CHECK(is(0, "none") && is(0x7F000001, "loopback") && is(0x0A000001, "private") && is(0xC0A80101, "private"));
    CHECK(is(0xAC0F0001, "public") && is(0xAC100001, "private") && is(0xAC1F0001, "private") && is(0xAC200001, "public"));
    CHECK(is(0x643FFFFF, "public") && is(0x64400000, "CGNAT") && is(0x647FFFFF, "CGNAT") && is(0x64800000, "public"));
    CHECK(is(0xA9FE0001, "link-local") && is(0xC0000004, "IPv6-only network") && is(0xFFFFFFFF, "multicast or broadcast"));
    CHECK(masked_address(0xCB00712A) == "203.0.x.x (public)");

    CHECK(error_code_text(2618, 513) == "2618-0513" && error_code_text(2306, 802) == "2306-0802");
    CHECK(error_code_text(0, 0).empty() && error_code_text(2618, 10000).empty());
    CHECK(online_problem("2306-0802") == OnlineProblem::Login && online_problem("2618-0513") == OnlineProblem::Peer);
    CHECK(online_problem("2618-0519") == OnlineProblem::Peer && online_problem("2306-0819") == OnlineProblem::Other);

    const uint32_t me = 0xC0A80105, out = 0xCB00712A;  // 192.168.1.5, 203.0.113.42
    uint8_t p[16];
    NatAnswers none;
    CHECK(none.text(5000).empty());
    put(p, 1, 5000, out, me);
    none.answer(p, sizeof p);  // no question asked
    CHECK(none.understood == 0 && none.other == 1 && has(none.text(5000), "not understood"));

    NatAnswers n;
    put(p, 1, 0, 0, me);
    n.question(p, sizeof p);
    put(p, 1, 5000, out, me);
    n.answer(p, sizeof p);
    CHECK(has(n.text(5000), "a single answer cannot tell"));
    n.answer(p, sizeof p);
    CHECK(has(n.text(5000), "always on this port") && has(n.text(5001), "always on one other port"));
    CHECK(!has(n.text(5000), "113") && !has(n.text(5000), "42"));  // never the whole address
    put(p, 1, 5000, out, me + 1);  // another question's
    n.answer(p, sizeof p);
    n.answer(p, 15);
    put(p, 1, 70000, out, me);  // no such port
    n.answer(p, sizeof p);
    CHECK(n.understood == 2 && n.other == 3 && !n.port_changed);
    put(p, 2, 5003, out, me);
    n.answer(p, sizeof p);
    CHECK(has(n.text(5000), "symmetric NAT"));
}

int main() {
    diag_test();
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
    SockAddrIn to_peer = loopback(ntohs(pa.sin_port));
    CHECK(guest(hostnet_SendTo, session, "a", 1, 0, &to_peer, sizeof to_peer) == 1);
    g_log.clear();
    hostnet_report();
    CHECK(has(g_log, "kept from the socket before") && has(g_log, "still open"));
    CHECK(has(g_log, "on one address, loopback"));
    CHECK(has(g_log, "127.0.x.x (loopback) 1 sent, 1 received") && !has(g_log, "127.0.0.1"));
    CHECK(!has(g_log, "error"));  // a timeout is not one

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
    g_log.clear();
    hostnet_report();
    CHECK(has(g_log, "first error 13 sending to 255.255.x.x"));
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
