// Real host sockets for Nextendo Online (NEX, Pia, HTTPS). LDN keeps using hle_vsock virtual datagrams.
// The guest sees the Switch's ABI: BSD socket option numbers, Linux errno values, sockaddr {len, family, port be,
// addr be}, pollfd {int fd; s16 events; s16 revents}. Everything below translates between that and the host.
#include "hle_hostnet.h"

#include "ldn_net.h"
#include "nextendo.h"
#include "online_diag.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <thread>
#include <cerrno>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

#include <nx/guest.h>
#include <nx/runtime.h>

#include "hle_ldn.h"
#include "kernel.h"

namespace nx {

namespace {

constexpr int kFdBase = 256;  // above vsock's 3..130
constexpr int kMaxSocks = 256;

// Switch errno (Linux numbering).
enum {
    kEPERM = 1, kEINTR = 4, kEBADF = 9, kEAGAIN = 11, kENOMEM = 12, kEACCES = 13, kEINVAL = 22, kEMFILE = 24,
    kEPIPE = 32, kEDESTADDRREQ = 89, kEMSGSIZE = 90, kEPROTONOSUPPORT = 93, kENOBUFS = 105,
    kEADDRINUSE = 98, kEADDRNOTAVAIL = 99, kENETDOWN = 100, kENETUNREACH = 101, kECONNABORTED = 103,
    kECONNRESET = 104, kEISCONN = 106, kENOTCONN = 107, kETIMEDOUT = 110, kECONNREFUSED = 111,
    kEHOSTUNREACH = 113, kEALREADY = 114, kEINPROGRESS = 115, kENOTSOCK = 88,
};
#if defined(__linux__)
static_assert(kEPERM == EPERM && kEINTR == EINTR && kEBADF == EBADF && kEAGAIN == EAGAIN && kENOMEM == ENOMEM &&
              kEACCES == EACCES && kEINVAL == EINVAL && kEMFILE == EMFILE && kEPIPE == EPIPE &&
              kENOTSOCK == ENOTSOCK && kEDESTADDRREQ == EDESTADDRREQ && kEMSGSIZE == EMSGSIZE &&
              kEPROTONOSUPPORT == EPROTONOSUPPORT && kEADDRINUSE == EADDRINUSE && kEADDRNOTAVAIL == EADDRNOTAVAIL &&
              kENETDOWN == ENETDOWN && kENETUNREACH == ENETUNREACH && kECONNABORTED == ECONNABORTED &&
              kECONNRESET == ECONNRESET && kENOBUFS == ENOBUFS && kEISCONN == EISCONN && kENOTCONN == ENOTCONN &&
              kETIMEDOUT == ETIMEDOUT && kECONNREFUSED == ECONNREFUSED && kEHOSTUNREACH == EHOSTUNREACH &&
              kEALREADY == EALREADY && kEINPROGRESS == EINPROGRESS);
#endif
enum { kSockStream = 1, kSockDgram = 2, kNonblock = 0x800, kGetFl = 3, kSetFl = 4 };
// Switch socket options (BSD numbering) and SO_NONBLOCK, Nintendo's own.
enum { kSolSocket = 0xFFFF, kIpprotoIp = 0, kIpprotoTcp = 6 };
enum {
    kSoReuseAddr = 0x4, kSoKeepAlive = 0x8, kSoBroadcast = 0x20, kSoLinger = 0x80, kSoReusePort = 0x200,
    kSoSndBuf = 0x1001, kSoRcvBuf = 0x1002, kSoSndTimeo = 0x1005, kSoRcvTimeo = 0x1006, kSoError = 0x1007,
    kSoType = 0x1008, kSoNonblock = 0x1100, kTcpNoDelay = 1,
};
enum { kMsgPeek = 2, kMsgWaitAll = 0x40, kMsgDontWait = 0x80 };
enum { kPollIn = 1, kPollPri = 2, kPollOut = 4, kPollErr = 8, kPollHup = 0x10, kPollNval = 0x20, kPollRdNorm = 0x40,
       kPollWrNorm = 0x100 };

thread_local int t_errno = 0;

// One game UDP socket's traffic, for the log (online_diag.h): per address, as a peer's port may differ by NAT.
struct UdpStats {
    struct Peer {
        uint32_t ip;  // host byte order; 0: past the first kMaxPeers, unknown, or not IPv4
        int sent = 0, received = 0;
    };
    static constexpr size_t kMaxPeers = 16;
    std::mutex mu;
    uint32_t nat1 = 0, nat2 = 0;  // Nextendo's NAT-check addresses
    bool kept = false;            // on the host socket of a closed one (Parked)
    std::vector<Peer> peers;
    Peer others{0};
    NatAnswers nat;
    int first_error = 0;  // the Switch's number
    bool error_sending = false;
    uint32_t error_ip = 0;
    std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();

    Peer& peer(uint32_t ip) {  // mu held
        if (!ip) return others;
        for (Peer& p : peers)
            if (p.ip == ip) return p;
        if (peers.size() >= kMaxPeers) return others;
        peers.push_back({ip});
        return peers.back();
    }
    void sent(uint32_t ip, const void* data, int64_t r) {
        const int e = r < 0 ? t_errno : 0;
        if (e == kEAGAIN) return;
        std::lock_guard lk(mu);
        if (r >= 0) {
            peer(ip).sent++;
            if (ip == nat1 || ip == nat2) nat.question(data, size_t(r));
        } else if (!first_error) {
            first_error = e, error_sending = true, error_ip = ip;
        }
    }
    void received(uint32_t ip, const void* data, int64_t r) {
        const int e = r < 0 ? t_errno : 0;
        if (e == kEAGAIN) return;
        std::lock_guard lk(mu);
        if (r >= 0) {
            peer(ip).received++;
            if (ip == nat1 || ip == nat2) nat.answer(data, size_t(r));
        } else if (!first_error) {
            first_error = e;
        }
    }
};

using Clock = std::chrono::steady_clock;

// One host socket, shared by the game's descriptor and the calls in progress on it. It is also the descriptor's
// generation: the number may be given out again, this object never is, so a call that began before a Close can tell.
// A datagram socket never blocks on the host: the waits are ours (wait_ready), and end soon after a Close.
struct Host {
    Host(sock_t sock, int t, bool dual) : s(sock), type(t), v6(dual) {}
    sock_t s;  // Bind may change it, under g_mu, with no other call in progress
    const int type;
    const bool v6;  // a dual-stack IPv6 host socket (dual_stack())
    int calls = 0;                     // in progress, under g_mu
    std::atomic<bool> closed{false};   // by the game, under g_mu; a call still in progress ends with EBADF
    std::atomic<bool> nonblock{false};  // as the game asked
    std::atomic<bool> no_keep{false};  // a new socket could not stand on it after the Close
    std::atomic<int64_t> rcv_us{0}, snd_us{0};  // a datagram socket's timeouts; 0: none
    std::atomic<uint32_t> peer{0};  // a connected datagram socket's peer (host byte order), for its sends' count
    std::shared_ptr<UdpStats> udp;  // datagram sockets
};

// A closed datagram socket: kept for a while for the next Bind (hostnet_Bind), or only until its calls end.
struct Retired {
    std::shared_ptr<Host> h;
    uint16_t port;  // host order; 0: not bound
    bool keep;
    Clock::time_point until;
};

// Never destroyed: threads may still be in a call as the process ends.
std::mutex& g_mu = *new std::mutex;
std::condition_variable& g_idle = *new std::condition_variable;  // a retired socket's last call ended
auto& g_socks = *new std::array<std::shared_ptr<Host>, kMaxSocks>;
auto& g_retired = *new std::vector<Retired>;

void sweep_retired() {  // g_mu held
    const auto now = Clock::now();
    std::erase_if(g_retired, [&](const Retired& r) {
        if (r.h->calls || (r.keep && r.until > now)) return false;
        sock_close(r.h->s);
        return true;
    });
}

// A call in progress on a descriptor's socket; false when there is none.
class Call {
public:
    explicit Call(int fd) {
        std::lock_guard lk(g_mu);
        const int i = fd - kFdBase;
        if (i < 0 || i >= kMaxSocks || !g_socks[size_t(i)]) return;
        h_ = g_socks[size_t(i)];
        h_->calls++;
    }
    Call(Call&&) = default;
    Call& operator=(Call&&) = delete;
    ~Call() {
        if (!h_) return;
        std::lock_guard lk(g_mu);
        if (--h_->calls || !h_->closed || h_->type != kSockDgram) return;
        sweep_retired();
        g_idle.notify_all();
    }
    explicit operator bool() const { return h_ != nullptr; }
    Host* operator->() const { return h_.get(); }
    Host& operator*() const { return *h_; }

private:
    std::shared_ptr<Host> h_;
};

int fail(int e) {
    t_errno = e;
    return -1;
}

void ret(CPU& c, int64_t r) { c.x[0] = uint64_t(r); }

// The host's last socket error as a Switch errno.
int host_errno() {
#ifdef _WIN32
    switch (WSAGetLastError()) {
    case WSAEWOULDBLOCK: return kEAGAIN;
    case WSAEINPROGRESS: return kEINPROGRESS;
    case WSAEALREADY: return kEALREADY;
    case WSAECONNREFUSED: return kECONNREFUSED;
    case WSAECONNRESET: return kECONNRESET;
    case WSAECONNABORTED: return kECONNABORTED;
    case WSAETIMEDOUT: return kETIMEDOUT;
    case WSAENOTCONN: return kENOTCONN;
    case WSAEISCONN: return kEISCONN;
    case WSAEADDRINUSE: return kEADDRINUSE;
    case WSAEADDRNOTAVAIL: return kEADDRNOTAVAIL;
    case WSAENETDOWN: return kENETDOWN;
    case WSAENETUNREACH: return kENETUNREACH;
    case WSAEHOSTUNREACH: return kEHOSTUNREACH;
    case WSAEMSGSIZE: return kEMSGSIZE;
    case WSAESHUTDOWN: return kEPIPE;
    case WSAENOTSOCK: return kENOTSOCK;
    case WSAEBADF: return kEBADF;
    case WSAEINTR: return kEINTR;
    case WSAEACCES: return kEACCES;
    case WSAEMFILE: return kEMFILE;
    case WSAENOBUFS: return kENOBUFS;
    case WSAEDESTADDRREQ: return kEDESTADDRREQ;
    default: return kEINVAL;
    }
#else
    switch (errno) {
    case EAGAIN:
#if EWOULDBLOCK != EAGAIN
    case EWOULDBLOCK:
#endif
        return kEAGAIN;
    case EINPROGRESS: return kEINPROGRESS;
    case EALREADY: return kEALREADY;
    case ECONNREFUSED: return kECONNREFUSED;
    case ECONNRESET: return kECONNRESET;
    case ECONNABORTED: return kECONNABORTED;
    case ETIMEDOUT: return kETIMEDOUT;
    case ENOTCONN: return kENOTCONN;
    case EISCONN: return kEISCONN;
    case EADDRINUSE: return kEADDRINUSE;
    case EADDRNOTAVAIL: return kEADDRNOTAVAIL;
    case ENETDOWN: return kENETDOWN;
    case ENETUNREACH: return kENETUNREACH;
    case EHOSTUNREACH: return kEHOSTUNREACH;
    case EMSGSIZE: return kEMSGSIZE;
    case EPIPE: return kEPIPE;
    case ENOTSOCK: return kENOTSOCK;
    case EBADF: return kEBADF;
    case EPERM: return kEPERM;  // a firewall rule on this computer (Linux)
    case EINTR: return kEINTR;
    case ENOMEM: return kENOMEM;
    case EACCES: return kEACCES;
    case EMFILE: return kEMFILE;
    case ENOBUFS: return kENOBUFS;
    case EDESTADDRREQ: return kEDESTADDRREQ;
    default: return kEINVAL;
    }
#endif
}

int host_fail() { return fail(host_errno()); }

int64_t log_ms() {  // a steady clock's
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

// A failed call's error. EBADF when the game closed the descriptor meanwhile, whatever the host says (Windows: an
// interrupted call): after EINTR the game may try again, on a descriptor that is another socket by then.
int call_fail(const Host& h) {
    const int e = host_errno();
    return fail(h.closed ? int(kEBADF) : e);
}

// The host socket behind a descriptor, for the callers that do not wait on it; kBadSock: none.
sock_t lookup(int fd) {
    std::lock_guard lk(g_mu);
    const int i = fd - kFdBase;
    return i < 0 || i >= kMaxSocks || !g_socks[size_t(i)] ? kBadSock : g_socks[size_t(i)]->s;
}

void set_nonblock(Host& h, bool on) {
    if (h.type != kSockDgram) set_nonblocking(h.s, on);
    h.nonblock = on;
}

// The longest a wait on a datagram socket goes without looking at `closed`.
constexpr int kSliceMs = 20;

enum class Ready { Yes, TimedOut, Closed };
Ready wait_ready(const Host& h, bool write, Clock::time_point start, int64_t timeout_us) {
    const auto end = start + std::chrono::microseconds(timeout_us);
    for (;;) {
        if (h.closed) return Ready::Closed;
        int ms = kSliceMs;
        if (timeout_us) {
            const auto left = std::chrono::ceil<std::chrono::milliseconds>(end - Clock::now()).count();
            if (left <= 0) return Ready::TimedOut;
            ms = int(std::min<int64_t>(ms, left));
        }
        if (wait_socket(h.s, write, ms)) return h.closed ? Ready::Closed : Ready::Yes;
    }
}

bool read_sockaddr(uint64_t addr, uint64_t len, sockaddr_in& in) {
    if (!addr || len < 8) return false;
    const auto* sa = as<SockAddrIn>(addr);
    if (sa->family != kAfInet) return false;
    std::memset(&in, 0, sizeof in);
    in.sin_family = AF_INET;
    in.sin_port = sa->port;
    in.sin_addr.s_addr = sa->address;
    return true;
}

// Writes a SockAddr; plen (u32*, may be null) holds the room on entry and the written size on return.
void write_sockaddr(uint64_t addr, uint64_t plen, const sockaddr_in& in) {
    if (!addr) return;
    const SockAddrIn sa = {sizeof sa, kAfInet, in.sin_port, in.sin_addr.s_addr, {}};
    auto* len = reinterpret_cast<uint32_t*>(plen);
    const uint32_t room = len ? *len : uint32_t(sizeof sa);
    std::memcpy(reinterpret_cast<void*>(addr), &sa, room < sizeof sa ? room : sizeof sa);
    if (len) *len = sizeof sa;
}

// ---- IPv6 servers ----------------------------------------------------------------------------------------------
//
// The Switch speaks IPv4 only. When the Rustendo server's address is IPv6 (a host with no public IPv4, as behind
// CGNAT), the game is given a placeholder IPv4 for it from 198.18.0.0/15 (reserved for benchmarking, so never a real
// peer), and host sockets are dual-stack IPv6 ones: a placeholder becomes the real address on the way out, IPv4 peers
// travel as ::ffff:a.b.c.d, and an IPv6 peer that answers comes back as its placeholder. With an IPv4 server nothing
// changes: plain IPv4 sockets, as before.

bool dual_stack() {
    static const bool on = nextendo::server_ip().find(':') != std::string::npos ||
                           nextendo::nat_ip().find(':') != std::string::npos;
    return on;
}

constexpr uint32_t kPlaceholderNet = 0xC6120000u, kPlaceholderMask = 0xFFFE0000u;  // 198.18.0.0/15, host order
std::mutex g_v6_mu;
std::vector<in6_addr> g_v6;  // placeholder kPlaceholderNet + k + 1 -> g_v6[k]

uint32_t placeholder_for(const in6_addr& a) {  // network order
    std::lock_guard lk(g_v6_mu);
    size_t k = 0;
    while (k < g_v6.size() && std::memcmp(&g_v6[k], &a, sizeof a) != 0) k++;
    if (k == g_v6.size()) g_v6.push_back(a);
    return htonl(kPlaceholderNet + uint32_t(k) + 1);
}

bool real_v6(uint32_t ip_be, in6_addr& out) {
    const uint32_t ip = ntohl(ip_be);
    if ((ip & kPlaceholderMask) != kPlaceholderNet) return false;
    std::lock_guard lk(g_v6_mu);
    const uint32_t k = ip - kPlaceholderNet - 1;
    if (k >= g_v6.size()) return false;
    out = g_v6[k];
    return true;
}

// The guest's address as the host socket takes it.
socklen_t to_host(const Host& h, const sockaddr_in& in, sockaddr_storage& out) {
    std::memset(&out, 0, sizeof out);
    if (!h.v6) {
        std::memcpy(&out, &in, sizeof in);
        return sizeof in;
    }
    auto& a = reinterpret_cast<sockaddr_in6&>(out);
    a.sin6_family = AF_INET6;
    a.sin6_port = in.sin_port;
    if (!real_v6(in.sin_addr.s_addr, a.sin6_addr) && in.sin_addr.s_addr != INADDR_ANY) {
        uint8_t* b = reinterpret_cast<uint8_t*>(&a.sin6_addr);  // ::ffff:a.b.c.d
        b[10] = b[11] = 0xFF;
        std::memcpy(b + 12, &in.sin_addr.s_addr, 4);
    }
    return sizeof a;
}

// A host address as the guest sees it. False: not an address family the guest knows.
bool from_host(const sockaddr_storage& ss, sockaddr_in& out) {
    std::memset(&out, 0, sizeof out);
    out.sin_family = AF_INET;
    if (ss.ss_family == AF_INET) {
        out = reinterpret_cast<const sockaddr_in&>(ss);
        return true;
    }
    if (ss.ss_family != AF_INET6) return false;
    const auto& a = reinterpret_cast<const sockaddr_in6&>(ss);
    out.sin_port = a.sin6_port;
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&a.sin6_addr);
    static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    static const uint8_t zero[16] = {};
    if (std::memcmp(b, mapped, 12) == 0) std::memcpy(&out.sin_addr.s_addr, b + 12, 4);
    else if (std::memcmp(b, zero, 16) != 0) out.sin_addr.s_addr = placeholder_for(a.sin6_addr);
    return true;
}

// Guest memory for resolver results. kernel_alloc never frees and rounds to pages, so one arena is cut into slots.
// shortcut: a slot is reused after kSlots lookups, so a result held past that many resolves is overwritten; give
// FreeAddrInfo a real allocator if a game ever keeps results that long.
constexpr size_t kSlotSize = 256, kSlots = 64;
uint64_t resolver_slot() {
    static uint64_t base = 0;
    static size_t next = 0;
    static std::mutex mu;
    std::lock_guard lk(mu);
    if (!base) base = kernel_alloc(kSlotSize * kSlots, 0x1000);
    const uint64_t a = base + (next++ % kSlots) * kSlotSize;
    std::memset(reinterpret_cast<void*>(a), 0, kSlotSize);
    return a;
}

// IPv4 for a hostname, with the Nextendo redirect applied. False: unknown host.
bool resolve_host(const std::string& host, uint32_t& ip_be) {
    std::string redirected;
    if (nextendo::redirect_host(host, redirected)) {
        in6_addr v6{};
        ip_be = redirected.find(':') != std::string::npos && inet_pton(AF_INET6, redirected.c_str(), &v6) == 1
                    ? placeholder_for(v6)
                    : inet_addr(redirected.c_str());
        nextendo::remember_sni(ip_be, host);
        log("hostnet: %s -> %s (Nextendo)", host.c_str(), redirected.c_str());
        return true;
    }
    net_init();
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return false;
    ip_be = reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(res);
    nextendo::remember_sni(ip_be, host);
    return true;
}

int map_level(int level) {
    switch (level) {
    case kSolSocket: return SOL_SOCKET;
    case kIpprotoTcp: return IPPROTO_TCP;
    default: return IPPROTO_IP;
    }
}

int map_option(int level, int name) {
    if (level == kIpprotoTcp) return name == kTcpNoDelay ? TCP_NODELAY : -1;
    if (level != kSolSocket) return -1;
    switch (name) {
    case kSoReuseAddr: return SO_REUSEADDR;
    case kSoKeepAlive: return SO_KEEPALIVE;
    case kSoBroadcast: return SO_BROADCAST;
    case kSoSndBuf: return SO_SNDBUF;
    case kSoRcvBuf: return SO_RCVBUF;
    case kSoError: return SO_ERROR;
#if defined(SO_REUSEPORT)
    case kSoReusePort: return SO_REUSEPORT;
#endif
    default: return -1;
    }
}

void set_timeout_option(Host& h, int name, const uint8_t* val, uint64_t len) {
    if (len < 16) return;
    int64_t t[2];
    std::memcpy(t, val, 16);  // timeval {s64 sec, s64 usec}
    if (h.type == kSockDgram) {
        const int64_t us = std::clamp<int64_t>(t[0], 0, 1'000'000'000) * 1'000'000 + std::clamp<int64_t>(t[1], 0, 999'999);
        (name == kSoRcvTimeo ? h.rcv_us : h.snd_us) = us;
        return;
    }
    const int opt = name == kSoRcvTimeo ? SO_RCVTIMEO : SO_SNDTIMEO;
#ifdef _WIN32
    const DWORD v = DWORD(t[0] * 1000 + (t[1] + 999) / 1000);  // rounded up: 0 would be no timeout
#else
    const timeval v{time_t(t[0]), suseconds_t(t[1])};
#endif
    setsockopt(h.s, SOL_SOCKET, opt, reinterpret_cast<const char*>(&v), sizeof v);
}

}  // namespace

static std::atomic<int64_t> g_local_ended_ms{0};  // local_play_error

void hostnet_local_play_ended() { g_local_ended_ms = std::max<int64_t>(log_ms(), 1); }

bool hostnet_error_is_online() { return hostnet_active() && !local_play_error(g_local_ended_ms, log_ms()); }

bool hostnet_active() { return nextendo::online_services_active() && !ldn_enabled(); }

bool hostnet_owns_fd(int fd) { return lookup(fd) != kBadSock; }

void hostnet_Socket(CPU& c) {
    if (!hostnet_active()) return ret(c, fail(kENETDOWN));
    net_init();
    const int type = int(c.x[1]) & 0xFF;
    if (type != kSockStream && type != kSockDgram) return ret(c, fail(kEPROTONOSUPPORT));
    const int st = type == kSockStream ? SOCK_STREAM : SOCK_DGRAM;
    sock_t s = dual_stack() ? ::socket(AF_INET6, st, 0) : kBadSock;
    if (s != kBadSock) {
        int off = 0;
        if (setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&off), sizeof off) != 0) {
            sock_close(s);
            s = kBadSock;
        }
    }
    const bool v6 = s != kBadSock;
    if (!v6) s = ::socket(AF_INET, st, 0);  // an IPv4 server, or a host without IPv6
    if (s == kBadSock) return ret(c, host_fail());
    no_sigpipe(s);
#ifdef _WIN32
    if (type == kSockDgram) {
        // Windows reports an ICMP "port unreachable" from an earlier datagram as WSAECONNRESET on the next recvfrom;
        // BSD (the Switch) does not, and Pia takes the error as fatal.
        BOOL off = FALSE;
        DWORD got = 0;
        WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
    }
#endif
    const auto h = std::make_shared<Host>(s, type, v6);
    if (type == kSockDgram) {
        set_nonblocking(s, true);
        h->udp = std::make_shared<UdpStats>();
        h->udp->nat1 = ntohl(inet_addr(nextendo::server_ip().c_str()));
        h->udp->nat2 = ntohl(inet_addr(nextendo::nat_ip().c_str()));
    }
    std::lock_guard lk(g_mu);
    for (int i = 0; i < kMaxSocks; i++) {
        if (g_socks[size_t(i)]) continue;
        g_socks[size_t(i)] = h;
        g_local_ended_ms = 0;  // online again: Local Play's errors are over
        return ret(c, i + kFdBase);
    }
    sock_close(s);
    ret(c, fail(kEINVAL));
}

namespace {

// Pia probes the NAT-check servers from a UDP socket bound to port P, closes it, and at once binds a new socket to P
// for the session. A closed, bound, unconnected UDP socket is kept for a few seconds and becomes the next socket bound
// to its address and port, so that P does not close in between (commit a4f096d: visits were turned down without this).
constexpr auto kKeepFor = std::chrono::seconds(3);
constexpr int kMaxKept = 16;

sockaddr_in local_name(sock_t s) {  // zeros when it has none
    sockaddr_storage host{};
    socklen_t l = sizeof host;
    sockaddr_in me{};
    if (getsockname(s, reinterpret_cast<sockaddr*>(&host), &l) != 0 || !from_host(host, me)) return sockaddr_in{};
    return me;
}

// Closes the kept sockets on time. It runs while there are any and waits with g_mu released; what it uses is never
// destroyed, so the process may end under it. A later socket's time is never earlier, so nothing has to wake it.
bool g_expiring = false;  // under g_mu

void expire_kept() {
    static std::condition_variable& timer = *new std::condition_variable;  // nobody notifies it
    std::unique_lock lk(g_mu);
    for (;;) {
        sweep_retired();
        auto next = Clock::time_point::max();
        for (const Retired& r : g_retired)
            if (r.keep) next = std::min(next, std::max(r.until, Clock::now() + std::chrono::milliseconds(kSliceMs)));
        if (next == Clock::time_point::max()) break;
        timer.wait_until(lk, next);
    }
    g_expiring = false;
}

bool start_expiring() {  // g_mu held; false: nothing would close them
    if (g_expiring) return true;
    try {
        std::thread(expire_kept).detach();
    } catch (const std::system_error&) {
        return false;
    }
    return g_expiring = true;
}

void retire(const std::shared_ptr<Host>& h, const sockaddr_in& me) {  // g_mu held
    sockaddr_storage peer{};
    socklen_t l = sizeof peer;
    const uint16_t port = ntohs(me.sin_port);
    const bool connected = getpeername(h->s, reinterpret_cast<sockaddr*>(&peer), &l) == 0;  // a real teardown
    // Not in a Local Play session, whose sockets may need the port: hostnet_release_kept takes g_mu after it began.
    const bool keep = port && !connected && !h->no_keep && !ldn_enabled() &&
                      std::ranges::count_if(g_retired, [](const Retired& r) { return r.keep; }) < kMaxKept &&
                      start_expiring();
    for (Retired& r : g_retired)
        if (keep && r.port == port) r.keep = false;  // the last one closed is the one to keep
    g_retired.push_back({h, port, keep, Clock::now() + kKeepFor});
    sweep_retired();
}

// Whether both have the same SO_REUSEADDR and SO_REUSEPORT. They count when a socket is bound, so a kept one cannot
// take them later: with others, its port is bound again instead. A socket that had one set once bound is not kept
// (no_keep).
bool same_reuse(sock_t a, sock_t b) {
    const auto set = [](sock_t s, int opt) {
        int v = 0;
        socklen_t n = sizeof v;
        getsockopt(s, SOL_SOCKET, opt, reinterpret_cast<char*>(&v), &n);
        return v != 0;
    };
#if defined(SO_REUSEPORT)
    if (set(a, SO_REUSEPORT) != set(b, SO_REUSEPORT)) return false;
#endif
    return set(a, SO_REUSEADDR) == set(b, SO_REUSEADDR);
}

// Makes a kept socket into the one the game just made: that one's SO_BROADCAST and buffer sizes (the game sets them
// before Bind) as far as the host takes them (the timeouts and the mode are ours, in Host), and an empty queue, as a
// datagram that came to the closed socket is lost on a console. False when the queue did not empty.
bool renew(sock_t kept, sock_t fresh) {
    for (int opt : {SO_BROADCAST, SO_RCVBUF, SO_SNDBUF}) {
        int v = 0;
        socklen_t n = sizeof v;
        if (getsockopt(fresh, SOL_SOCKET, opt, reinterpret_cast<char*>(&v), &n) != 0) continue;
#if defined(__linux__)
        if (opt != SO_BROADCAST) v /= 2;  // Linux reports twice the size it was given
#endif
        setsockopt(kept, SOL_SOCKET, opt, reinterpret_cast<const char*>(&v), sizeof v);
    }
    int error = 0;
    socklen_t n = sizeof error;
    getsockopt(kept, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &n);  // reading it clears it
    char byte;
    for (int i = 0; i < 4096; i++) {  // bounded: a peer may be sending all along
        if (recv(kept, &byte, 1, 0) >= 0) continue;
#ifdef _WIN32
        if (WSAGetLastError() == WSAEMSGSIZE) continue;  // longer than a byte: taken off the queue all the same
#endif
        return host_errno() == kEAGAIN;
    }
    return false;
}

// Before Bind to a port: no call is left on a socket the game closed there, so that none takes the new one's data and
// the port is free. True when a kept socket became this one, which is then bound; the others at the port are closed.
bool take_kept(Host& h, const sockaddr_in& in) {
    const uint16_t port = ntohs(in.sin_port);
    std::unique_lock lk(g_mu);
    // Those calls end within a slice (wait_ready); the limit only keeps Bind from ever hanging on one that does not.
    g_idle.wait_for(lk, std::chrono::milliseconds(500), [&] {
        return h.closed || std::ranges::none_of(g_retired, [&](const Retired& r) { return r.port == port && r.h->calls; });
    });
    if (h.closed) return false;
    sweep_retired();
    bool taken = false;
    for (Retired& r : g_retired) {
        if (r.port != port) continue;
        // Only for a new socket no other call is using, at the very address the kept one has.
        if (!taken && r.keep && !r.h->calls && h.calls == 1 && !local_name(h.s).sin_port &&
            local_name(r.h->s).sin_addr.s_addr == in.sin_addr.s_addr && same_reuse(r.h->s, h.s) &&
            renew(r.h->s, h.s)) {
            std::swap(r.h->s, h.s);
            taken = true;
        }
        r.keep = false;
    }
    sweep_retired();
    return taken;
}

}  // namespace

namespace {

// The sockets the game closes and the reports made for its errors (hostnet_report) have a limit each, by time: a long
// session with many sockets still logs what a later error needs.
bool log_allowed(LogLimit& limit) {
    static std::mutex& mu = *new std::mutex;
    std::lock_guard lk(mu);
    return limit.take(log_ms());
}

// A UDP socket's traffic, one line (two with a NAT check's answers); nothing when it carried none.
void report_udp(UdpStats& u, const sockaddr_in& me, const char* when, bool limited) {
    const uint16_t port = ntohs(me.sin_port);
    const uint32_t at = ntohl(me.sin_addr.s_addr);
    std::lock_guard lk(u.mu);
    std::vector<UdpStats::Peer> peers = u.peers;
    if (u.others.sent || u.others.received) peers.push_back(u.others);
    if (peers.empty() && !u.first_error) return;
    static LogLimit closed{100, 10'000};
    if (limited && !log_allowed(closed)) return;
    std::string who;
    for (const UdpStats::Peer& p : peers) {
        who += who.empty() ? "" : "; ";
        who += !p.ip ? "other addresses" : p.ip == u.nat1 ? "Nextendo's server" : p.ip == u.nat2
            ? "Nextendo's second NAT address" : masked_address(p.ip);
        who += " " + std::to_string(p.sent) + " sent, " + std::to_string(p.received) + " received";
    }
    std::string error;
    if (u.first_error) {
        error = "; first error " + std::to_string(u.first_error);
        if (u.error_sending && !u.error_ip) error += " sending, with no address";
        else if (u.error_sending) error += " sending to " + masked_address(u.error_ip);
        else error += " receiving";
    }
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - u.since);
    // on every address or on one: Windows' firewall asks about a program for the first
    log("online: UDP port %u on %s%s %s after %d s: %s%s", unsigned(port),
        at ? (std::string("one address, ") + address_class(at)).c_str() : "every address",
        u.kept ? " (kept from the socket before)" : "", when, int(secs.count()),
        who.empty() ? "no traffic" : who.c_str(), error.c_str());
    if (const std::string nat = u.nat.text(port); !nat.empty())
        log("online: NAT check on UDP port %u: %s", unsigned(port), nat.c_str());
}

}  // namespace

void hostnet_release_kept() {
    std::unique_lock lk(g_mu);
    for (Retired& r : g_retired) r.keep = false;
    sweep_retired();
    g_idle.wait_for(lk, std::chrono::milliseconds(500), [] { return g_retired.empty(); });  // calls ending: a slice
}

void hostnet_report() {
    static LogLimit errors{10, 10'000};
    if (!log_allowed(errors)) return;
    log("online: this device's address: %s", masked_address(ntohl(hostnet_local_ip())).c_str());
    std::vector<std::pair<std::shared_ptr<UdpStats>, sockaddr_in>> open;
    {
        std::lock_guard lk(g_mu);
        for (const auto& h : g_socks)
            if (h && h->udp) open.emplace_back(h->udp, local_name(h->s));
    }
    for (const auto& [udp, me] : open) report_udp(*udp, me, "still open", false);
}

void hostnet_Close(CPU& c) {
    std::shared_ptr<Host> h;
    sockaddr_in me{};
    {
        std::lock_guard lk(g_mu);
        const int i = int(c.x[0]) - kFdBase;
        if (i >= 0 && i < kMaxSocks) h = std::move(g_socks[size_t(i)]);
        if (!h) return ret(c, fail(kEBADF));
        h->closed = true;
        if (h->type == kSockDgram) {
            me = local_name(h->s);
            retire(h, me);
        } else {
            sock_close(h->s);
        }
    }
    if (h->udp) report_udp(*h->udp, me, "closed", true);
    ret(c, 0);
}

void hostnet_Bind(CPU& c) {
    const Call h(int(c.x[0]));
    if (!h) return ret(c, fail(kEBADF));
    sockaddr_in in;
    if (!read_sockaddr(c.x[1], c.x[2], in)) return ret(c, fail(kEINVAL));
    if (h->type == kSockDgram && in.sin_port && take_kept(*h, in)) {
        std::lock_guard ul(h->udp->mu);
        h->udp->kept = true;
        return ret(c, 0);
    }
    if (h->closed) return ret(c, fail(kEBADF));
    sockaddr_storage host;
    const socklen_t hl = to_host(*h, in, host);
    if (bind(h->s, reinterpret_cast<sockaddr*>(&host), hl) != 0) return ret(c, call_fail(*h));
    ret(c, 0);
}

// A TCP connection that could not be made, by its error alone.
static void log_connect_failure(int e) {
    static std::atomic<int> logged{0};
    if (logged++ < 20) log("online: a TCP connection failed, error %d", e);
}

void hostnet_Connect(CPU& c) {
    const Call h(int(c.x[0]));
    if (!h) return ret(c, fail(kEBADF));
    sockaddr_in in;
    if (!read_sockaddr(c.x[1], c.x[2], in)) return ret(c, fail(kEINVAL));
    sockaddr_storage host;
    const socklen_t hl = to_host(*h, in, host);
    if (connect(h->s, reinterpret_cast<sockaddr*>(&host), hl) == 0) {
        h->peer = ntohl(in.sin_addr.s_addr);
        return ret(c, 0);
    }
    int e = host_errno();
    if (h->closed) return ret(c, fail(kEBADF));
    if (e == kEAGAIN) e = kEINPROGRESS;  // Windows: a non-blocking connect reports WSAEWOULDBLOCK
    if (e != kEINPROGRESS && e != kEALREADY && e != kEISCONN) log_connect_failure(e);
    ret(c, fail(e));
}

namespace {

// A blocking stream socket asked for MSG_DONTWAIT: the host flag does not exist on Windows, so look first.
bool would_block(const Host& h, int flags, bool write) {
    return h.type != kSockDgram && (flags & kMsgDontWait) && !h.nonblock && !wait_socket(h.s, write, 0);
}

// After a datagram call that would have waited: false when the game's call goes on (its error set), true to try again.
bool wait_datagram(const Host& h, int flags, bool write, Clock::time_point start) {
    if (h.nonblock || (flags & kMsgDontWait)) {
        fail(h.closed ? kEBADF : kEAGAIN);
        return false;
    }
    const Ready r = wait_ready(h, write, start, write ? h.snd_us : h.rcv_us);
    if (r != Ready::Yes) fail(r == Ready::Closed ? kEBADF : kEAGAIN);
    return r == Ready::Yes;
}

int64_t do_send(int fd, uint64_t buf, uint64_t n, int flags, uint64_t to, uint64_t tolen) {
    const Call h(fd);
    if (!h) return fail(kEBADF);
    if (would_block(*h, flags, true)) return fail(kEAGAIN);
    sockaddr_in in;
    const bool has_to = to && read_sockaddr(to, tolen, in);
    sockaddr_storage host;
    const socklen_t hl = has_to ? to_host(*h, in, host) : 0;
    const auto start = Clock::now();
    for (;;) {
        if (h->closed) return fail(kEBADF);
        const int r = has_to ? int(sendto(h->s, reinterpret_cast<const char*>(buf), int(n), MSG_NOSIGNAL,
                                          reinterpret_cast<sockaddr*>(&host), hl))
                             : int(send(h->s, reinterpret_cast<const char*>(buf), int(n), MSG_NOSIGNAL));
        const int64_t res = r < 0 ? call_fail(*h) : r;
        if (h->type == kSockDgram && r < 0 && t_errno == kEAGAIN) {
            if (!wait_datagram(*h, flags, true, start)) return -1;
            continue;
        }
        if (h->udp)
            h->udp->sent(has_to ? ntohl(in.sin_addr.s_addr) : h->peer.load(), reinterpret_cast<const void*>(buf), res);
        return res;
    }
}

// One read. An old descriptor's reader takes nothing that came after its Close: `closed` is looked at before each
// try, a datagram try never waits, and Bind hands the socket on only once no call is left on it (take_kept).
int64_t do_recv(int fd, uint64_t buf, uint64_t n, int flags, uint64_t from, uint64_t fromlen) {
    const Call h(fd);
    if (!h) return fail(kEBADF);
    if (would_block(*h, flags, false)) return fail(kEAGAIN);
    const bool datagram = h->type == kSockDgram;
    int host_flags = flags & kMsgPeek ? MSG_PEEK : 0;
    if (!datagram && (flags & kMsgWaitAll)) host_flags |= MSG_WAITALL;  // a datagram comes whole; Windows refuses it
    const auto start = Clock::now();
    for (;;) {
        if (h->closed) return fail(kEBADF);
        sockaddr_storage host{};
        socklen_t inlen = sizeof host;
        const int r = int(recvfrom(h->s, reinterpret_cast<char*>(buf), int(n), host_flags,
                                   reinterpret_cast<sockaddr*>(&host), &inlen));
        sockaddr_in in{};
        const bool ipv4_source = r >= 0 && inlen > 0 && from_host(host, in);
        int64_t res = r;
#ifdef _WIN32
        // A datagram bigger than the buffer: Windows fails, the Switch (BSD) truncates.
        if (r < 0 && WSAGetLastError() == WSAEMSGSIZE) res = int64_t(n);
#endif
        if (res < 0) res = call_fail(*h);
        else if (datagram && h->closed) return fail(kEBADF);  // closed during the read
        if (datagram && res < 0 && t_errno == kEAGAIN) {
            if (!wait_datagram(*h, flags, false, start)) return -1;
            continue;
        }
        if (h->udp && !(flags & kMsgPeek))
            h->udp->received(ipv4_source ? ntohl(in.sin_addr.s_addr) : h->peer.load(),
                             reinterpret_cast<const void*>(buf), res);
        if (r >= 0 && from && ipv4_source) write_sockaddr(from, fromlen, in);
        return res;
    }
}

}  // namespace

void hostnet_Send(CPU& c) { ret(c, do_send(int(c.x[0]), c.x[1], c.x[2], int(c.x[3]), 0, 0)); }
void hostnet_SendTo(CPU& c) { ret(c, do_send(int(c.x[0]), c.x[1], c.x[2], int(c.x[3]), c.x[4], c.x[5])); }
void hostnet_Recv(CPU& c) { ret(c, do_recv(int(c.x[0]), c.x[1], c.x[2], int(c.x[3]), 0, 0)); }
void hostnet_RecvFrom(CPU& c) { ret(c, do_recv(int(c.x[0]), c.x[1], c.x[2], int(c.x[3]), c.x[4], c.x[5])); }

// GetAddrInfo(node, service, hints, AddrInfo** out): one IPv4 answer.
void hostnet_GetAddrInfo(CPU& c) {
    constexpr uint64_t kEaiNoName = 8, kEaiFail = 4;
    const char* node = reinterpret_cast<const char*>(c.x[0]);
    const char* service = reinterpret_cast<const char*>(c.x[1]);
    const auto* hints = as<AddrInfo>(c.x[2]);
    const uint64_t out = c.x[3];
    if (!hostnet_active() || !out) {
        c.x[0] = kEaiFail;
        return;
    }
    uint32_t ip = 0;
    if (node && node[0] && !resolve_host(node, ip)) {
        c.x[0] = kEaiNoName;
        return;
    }
    const uint16_t port = htons(uint16_t(service ? std::atoi(service) : 0));
    int32_t socktype = kSockStream, protocol = 0;
    if (hints) {
        socktype = hints->socktype ? hints->socktype : int32_t(kSockStream);
        protocol = hints->protocol;
    }
    struct Result {
        AddrInfo info;
        SockAddrIn address;
    };
    static_assert(sizeof(Result) <= kSlotSize);
    auto* r = as<Result>(resolver_slot());
    r->address = {sizeof r->address, kAfInet, port, ip, {}};
    r->info = {
        .family = kAfInet,
        .socktype = socktype,
        .protocol = protocol,
        .address_length = sizeof r->address,
        .address = &r->address,
        .posix_address = &r->address,
    };
    st<uint64_t>(out, uint64_t(&r->info));
    c.x[0] = 0;
}

void hostnet_FreeAddrInfo(CPU& c) { c.x[0] = 0; }

// GetHostByName(name[, options, count]) -> hostent* (BSD layout with 64-bit pointers), null when unknown.
void hostnet_GetHostByName(CPU& c) {
    const char* name = reinterpret_cast<const char*>(c.x[0]);
    uint32_t ip = 0;
    if (!hostnet_active() || !name || !resolve_host(name, ip)) {
        c.x[0] = 0;
        return;
    }
    struct Result {
        HostEnt ent;
        uint32_t address;
        uint32_t* addresses[2];
        char* aliases[1];
        char name[kSlotSize - 0x40];
    };
    static_assert(sizeof(Result) == kSlotSize);
    auto* r = as<Result>(resolver_slot());  // zeroed: the lists end with a null
    r->address = ip;
    r->addresses[0] = &r->address;
    std::strncpy(r->name, name, sizeof r->name - 1);
    r->ent = {r->name, r->aliases, kAfInet, sizeof r->address, r->addresses};
    c.x[0] = uint64_t(&r->ent);
}

void hostnet_GetLastErrno(CPU& c) { c.x[0] = uint64_t(uint32_t(t_errno)); }
void hostnet_SetLastErrno(CPU& c) {
    t_errno = int(c.x[0]);
    c.x[0] = 0;
}

void hostnet_Shutdown(CPU& c) {
    const Call h(int(c.x[0]));
    if (!h) return ret(c, fail(kEBADF));
    h->no_keep = true;  // whatever the host answers: Linux says ENOTCONN and shuts it all the same
    // SHUT_RD/WR/RDWR are 0/1/2 on the Switch and on every host (SD_RECEIVE/SEND/BOTH on Windows).
    if (shutdown(h->s, int(c.x[1])) != 0) return ret(c, call_fail(*h));
    ret(c, 0);
}

void hostnet_SetSockOpt(CPU& c) {
    const int fd = int(c.x[0]), level = int(c.x[1]), name = int(c.x[2]);
    const auto* val = reinterpret_cast<const uint8_t*>(c.x[3]);
    const uint64_t len = c.x[4];
    const Call h(fd);
    if (!h) return ret(c, fail(kEBADF));
    if (level == kSolSocket && name == kSoNonblock && len >= 4) {
        uint32_t v;
        std::memcpy(&v, val, 4);
        set_nonblock(*h, v != 0);
        return ret(c, 0);
    }
    if (level == kSolSocket && (name == kSoRcvTimeo || name == kSoSndTimeo)) {
        set_timeout_option(*h, name, val, len);
        return ret(c, 0);
    }
    if (level == kSolSocket && name == kSoLinger && len >= 8) {
        int32_t v[2];
        std::memcpy(v, val, 8);
        linger l{};
        l.l_onoff = decltype(l.l_onoff)(v[0]);
        l.l_linger = decltype(l.l_linger)(v[1]);
        setsockopt(h->s, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&l), sizeof l);
        return ret(c, 0);
    }
    const int opt = map_option(level, name);
    if (opt >= 0 && len >= 4) {
        int32_t v;
        std::memcpy(&v, val, 4);
        if (level == kSolSocket && (name == kSoReuseAddr || name == kSoReusePort) && local_name(h->s).sin_port)
            h->no_keep = true;  // set once bound: what it was bound with is not what it says now
        setsockopt(h->s, map_level(level), opt, reinterpret_cast<const char*>(&v), sizeof v);
    }
    ret(c, 0);  // options the host lacks (IP TTL/TOS, ...) are accepted, as they only tune the link
}

void hostnet_GetSockOpt(CPU& c) {
    const int fd = int(c.x[0]), level = int(c.x[1]), name = int(c.x[2]);
    auto* plen = reinterpret_cast<uint32_t*>(c.x[4]);
    const Call h(fd);
    if (!h) return ret(c, fail(kEBADF));
    int32_t v = 0;
    if (level == kSolSocket && name == kSoType) {
        v = h->type;
    } else if (level == kSolSocket && name == kSoNonblock) {
        v = h->nonblock;
    } else if (level == kSolSocket && name == kSoError) {
        int e = 0;
        socklen_t l = sizeof e;
        getsockopt(h->s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&e), &l);
        if (e) {
#ifdef _WIN32
            WSASetLastError(e);
#else
            errno = e;
#endif
            v = host_errno();
            if (h->type == kSockStream) log_connect_failure(v);
        }
    } else if (const int opt = map_option(level, name); opt >= 0) {
        socklen_t l = sizeof v;
        getsockopt(h->s, map_level(level), opt, reinterpret_cast<char*>(&v), &l);
    }
    if (c.x[3] && plen && *plen >= 4) {
        std::memcpy(reinterpret_cast<void*>(c.x[3]), &v, 4);
        *plen = 4;
    }
    ret(c, 0);
}

void hostnet_GetSockName(CPU& c) {
    const Call h(int(c.x[0]));
    if (!h) return ret(c, fail(kEBADF));
    sockaddr_storage host{};
    socklen_t l = sizeof host;
    if (getsockname(h->s, reinterpret_cast<sockaddr*>(&host), &l) != 0) return ret(c, call_fail(*h));
    sockaddr_in in{};
    from_host(host, in);
    write_sockaddr(c.x[1], c.x[2], in);
    ret(c, 0);
}

void hostnet_GetPeerName(CPU& c) {
    const Call h(int(c.x[0]));
    if (!h) return ret(c, fail(kEBADF));
    sockaddr_storage host{};
    socklen_t l = sizeof host;
    if (getpeername(h->s, reinterpret_cast<sockaddr*>(&host), &l) != 0) return ret(c, call_fail(*h));
    sockaddr_in in{};
    from_host(host, in);
    write_sockaddr(c.x[1], c.x[2], in);
    ret(c, 0);
}

// Poll(PollFd*, count, timeout ms).
void hostnet_Poll(CPU& c) {
    auto* fds = as<PollFd>(c.x[0]);
    const uint64_t n = c.x[1];
    const int timeout = int(c.x[2]);
    // poll(nullptr, 0, ms) is a sleep (libcurl waits for its resolver thread this way): returning at once turned that
    // wait into a busy loop that starved the resolver until curl's timeout (CURLE_OPERATION_TIMEDOUT, ens 2219-1028).
    if (n == 0) {
        if (timeout > 0) std::this_thread::sleep_for(std::chrono::milliseconds(timeout));
        return ret(c, 0);
    }
    const auto start = Clock::now();
    std::vector<pollfd> host(n);
    std::vector<Call> calls;
    calls.reserve(n);
    bool datagrams = false;
    for (uint64_t i = 0; i < n; i++) {
        const uint16_t ev = fds[i].events;
        const Call& h = calls.emplace_back(fds[i].fd);
        datagrams |= h && h->type == kSockDgram;
        host[i].fd = h ? h->s : kBadSock;
        host[i].events = 0;
        if (ev & (kPollIn | kPollRdNorm)) host[i].events |= POLLRDNORM;
        if (ev & (kPollOut | kPollWrNorm)) host[i].events |= POLLWRNORM;
        host[i].revents = 0;
    }
    // Unknown descriptors: poll/WSAPoll skip a negative fd, reported as invalid below. With a datagram socket the wait
    // goes in slices, as wait_ready's: one closed meanwhile must not hold its port.
    const auto closed = [&] { return std::ranges::any_of(calls, [](const Call& h) { return h && h->closed; }); };
    int r;
    for (;;) {
        int ms = timeout;
        if (timeout > 0) {
            const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
            ms = int(std::max<int64_t>(timeout - spent, 0));
        }
        const bool last = !datagrams || (ms >= 0 && ms <= kSliceMs);
        if (!last) ms = kSliceMs;
#ifdef _WIN32
        r = WSAPoll(host.data(), ULONG(n), ms);
#else
        r = ::poll(host.data(), nfds_t(n), ms);
#endif
        if (r || last || closed()) break;
    }
    if (r < 0 && !closed()) return ret(c, host_fail());
    int ready = 0;
    for (uint64_t i = 0; i < n; i++) {
        const int32_t fd = fds[i].fd;
        const uint16_t ev = fds[i].events;
        uint16_t re = 0;
        const short h = host[i].revents;
        if (fd >= 0 && host[i].fd == kBadSock) re = kPollNval;
        if (h & POLLRDNORM) re |= ev & (kPollIn | kPollRdNorm);
        if (h & POLLWRNORM) re |= ev & (kPollOut | kPollWrNorm);
        if (h & POLLERR) re |= kPollErr;
        if (h & POLLHUP) re |= kPollHup | (ev & (kPollIn | kPollRdNorm));  // a closed peer reads as 0 bytes
        if (h & POLLNVAL) re |= kPollNval;
        if (calls[i] && calls[i]->closed) re = kPollNval;
        fds[i].revents = re;
        if (re) ready++;
    }
    ret(c, ready);
}

void hostnet_Fcntl(CPU& c) {
    const int fd = int(c.x[0]), cmd = int(c.x[1]);
    const Call h(fd);
    if (!h) return ret(c, fail(kEBADF));
    if (cmd == kGetFl) return ret(c, h->nonblock ? kNonblock : 0);
    if (cmd == kSetFl) set_nonblock(*h, (int(c.x[2]) & kNonblock) != 0);
    ret(c, 0);
}

hostnet_sock_t hostnet_native_fd(int guest_fd) { return hostnet_sock_t(lookup(guest_fd)); }

bool hostnet_is_nonblocking(int guest_fd) {
    const Call h(guest_fd);
    return h && h->nonblock;
}

namespace {
// The interface the host would use to reach `target`: connect a UDP socket (sends nothing) and read its address.
uint32_t interface_ip_toward(const char* target) {
    sock_t s = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s == kBadSock) return 0;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(443);
    to.sin_addr.s_addr = inet_addr(target);
    sockaddr_in me{};
    socklen_t l = sizeof me;
    uint32_t ip = 0;
    if (connect(s, reinterpret_cast<sockaddr*>(&to), sizeof to) == 0 &&
        getsockname(s, reinterpret_cast<sockaddr*>(&me), &l) == 0)
        ip = me.sin_addr.s_addr;
    sock_close(s);
    return ip;
}
}  // namespace

uint32_t hostnet_local_ip() {
    net_init();
    const std::string server = nextendo::server_ip();
    // An IPv6 server says nothing about the IPv4 interface Pia reports: ask toward the internet instead.
    const uint32_t ip = interface_ip_toward(server.find(':') != std::string::npos ? "8.8.8.8" : server.c_str());
    // A server on this computer (Rustendo on 127.0.0.1) would make the console's address loopback, which Pia never
    // reports as its own (no ReplaceURL, so visitors get no port): use the LAN interface instead. Sends nothing.
    if ((ip & 0xFF) == 127)
        if (const uint32_t lan = interface_ip_toward("8.8.8.8")) return lan;
    return ip;
}

}  // namespace nx
