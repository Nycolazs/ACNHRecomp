// The game's sockets on the host (runtime/src/hle_hostnet.cpp), called as the game calls them, against plain sockets
// on loopback: Pia's NAT check and session on one port, options, errno values. Contacts nothing outside this computer.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nx/cpu.h>

#include "hle_hostnet.h"
#include "ldn_net.h"
#include "nextendo.h"
#include "online_diag.h"

static std::string g_log;
static std::mutex g_log_mu;
static std::atomic<bool> g_local_play{false}, g_online{true};

namespace nx {
void log(const char* fmt, ...) {
    char line[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    std::lock_guard lk(g_log_mu);
    g_log += std::string(line) + "\n";
}
uint64_t kernel_alloc(uint64_t size, uint64_t) { return uint64_t(std::calloc(1, size)); }
bool ldn_enabled() { return g_local_play; }
namespace nextendo {
bool online_services_active() { return g_online; }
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
enum { kEBADF = 9, kEACCES = 13, kEAGAIN = 11, kEDESTADDRREQ = 89, kENOTCONN = 107 };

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
    // Only a plain IPv4 address is shown at all: no byte of an IPv6 one, also when it holds an IPv4 one.
    const uint8_t v4[4] = {203, 0, 113, 42};
    const uint8_t v6[16] = {0x20, 0x01, 0x0d, 0xb8, 203, 0, 113, 42, 1, 2, 3, 4, 5, 6, 7, 8};
    const uint8_t mapped[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 203, 0, 113, 42};
    CHECK(masked_address(v4, sizeof v4) == "203.0.x.x (public)");
    CHECK(masked_address(v6, sizeof v6) == "an address that is not IPv4");
    CHECK(masked_address(mapped, sizeof mapped) == "an address that is not IPv4");
    CHECK(masked_address(v4, 3) == "an address that is not IPv4" && masked_address(nullptr, 4) == "an address that is not IPv4");

    CHECK(error_code_text(2618, 513) == "2618-0513" && error_code_text(2306, 802) == "2306-0802");
    CHECK(error_code_text(0, 0).empty() && error_code_text(2618, 10000).empty());
    CHECK(online_problem("2306-0802") == OnlineProblem::Login && online_problem("2618-0513") == OnlineProblem::Peer);
    CHECK(online_problem("2618-0519") == OnlineProblem::Peer && online_problem("2306-0819") == OnlineProblem::Other);

    CHECK(result_code_text(0x1778db) == "2219-3004" && result_code_text(0).empty());

    // An answer's status, in any number of pieces, once a request; nothing that isn't an HTTP/1.x status line.
    const auto sent = [](HttpStatusWatch& w, const std::string& s) { w.sent(reinterpret_cast<const uint8_t*>(s.data()), s.size()); };
    const auto got = [](HttpStatusWatch& w, const std::string& s) { return w.received(reinterpret_cast<const uint8_t*>(s.data()), s.size()); };
    const auto statuses = [&](const std::string& answer, size_t piece, const char* request = "GET /secret HTTP/1.1") {
        HttpStatusWatch w;
        sent(w, request);
        std::string out;
        for (size_t at = 0; at < answer.size(); at += piece)
            if (const int s = got(w, answer.substr(at, piece))) out += std::to_string(s) + ";";
        return out + (w.unanswered() ? "waiting" : "");
    };
    for (size_t piece : {1, 2, 5, 12, 13, 14, 25, 1000}) {
        CHECK(statuses("HTTP/1.1 403 Forbidden\r\nX: secret\r\n\r\nHTTP/1.1 500 in the body", piece) == "403;");
        CHECK(statuses("HTTP/1.0 200\r\n\r\n", piece) == "200;" && statuses("HTTP/1.1 503 \r\n\r\n", piece) == "503;");
        CHECK(statuses("HTTP/1.1 4032 no\r\n", piece).empty() && statuses("HTTP/2 200 xxxxxxxx", piece).empty());
        CHECK(statuses("HTTP/1.1 999 no\r\n", piece).empty() && statuses("token=secret-value", piece).empty());
        // 100 Continue, with headers or none, and a \r that ends nothing; 101 is the last answer
        CHECK(statuses("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 403 Forbidden\r\n\r\n", piece, "POST /x") == "403;");
        CHECK(statuses("HTTP/1.1 100\r\n\r\nHTTP/1.1 500 no\r\n", piece, "PUT /x") == "500;");
        CHECK(statuses("HTTP/1.1 103 Hints\r\nA: b\r\r\nC: d\r\n\r\nHTTP/1.1 100 Go\r\n\r\nHTTP/1.1 200 OK\r\n", piece) == "200;");
        CHECK(statuses("HTTP/1.1 100 Continue\r\nA: HTTP/1.1 500 no\r\n", piece) == "waiting");
        CHECK(statuses("HTTP/1.1 101 Switching\r\n\r\nHTTP/1.1 500 in a frame", piece) == "101;");
        // not a request: the rest of a body, a WebSocket frame, NEX; nothing is read or waited for
        for (const char* other : {"", "GE", "get /x", "{\"a\":1}", "\x81\x85xxxx"})
            CHECK(statuses("HTTP/1.1 200 OK\r\n", piece, other).empty());
    }
    HttpStatusWatch two;  // two requests on a connection, the second with its body in other writes
    sent(two, "GET /a");
    CHECK(two.unanswered() && got(two, "HTTP/1.1 200 OK\r\n\r\n{}") == 200 && !two.unanswered() && !got(two, "more"));
    sent(two, "POST /b");
    sent(two, "the body");
    CHECK(got(two, "HTTP/1") == 0);
    sent(two, "more of the body");
    CHECK(got(two, ".1 401 Una") == 401 && !two.unanswered() && got(two, "HTTP/1.1 500 no") == 0);
    sent(two, "the rest of a body after an early answer");
    CHECK(!two.unanswered());
    sent(two, "GET /c");  // a line cut short before it is not taken for this one's
    CHECK(got(two, "HTTP/1") == 0);
    sent(two, "GET /d");
    CHECK(got(two, "HTTP/1.1 204 No") == 204);

    // Only names of servers: no address, port or anything else.
    for (const char* name : {"api.example.com", "a-b_c.d1.example", "EXAMPLE.net", "1.2.example"}) CHECK(server_label(name) == name);
    for (const char* other : {"", "localhost", "1", "a", "..", "a..", ".", ".com", "example.", "203.0.113.7", "203.0.113.7:443", "example.com:443",
                              "2001:db8::7", "::ffff:203.0.113.7", "[2001:db8::7]", "0xCB007107", "0xCB.0x0.0x71.0x7", "1.2.3.4a",
                              "user@example.com", "example.com/path", "a b.com", "exa\nmple.com", "ex\xc3\xa4mple.com", "a.b%20c"})
        CHECK(server_label(other) == "a server not given by name");
    CHECK(server_label(std::string("exa\0mple.com", 12)) != std::string("exa\0mple.com", 12));
    CHECK(server_label(std::string(250, 'a') + ".com") == "a server not given by name");

    // The kind of request: its method and one word, and nothing that could be an id, a name or a secret.
    const auto kind = [](const std::string& r, bool word = true) {
        return request_label(reinterpret_cast<const uint8_t*>(r.data()), r.size(), word);
    };
    const auto get = [&](const std::string& target) { return kind("GET " + target + " HTTP/1.1\r\nCookie: secret\r\n"); };
    CHECK(get("/api/v1/friends") == "GET /api/v1/friends" && kind("GET /api/v1/friends HTTP/1.0\r\n") == "GET /api/v1/friends");
    CHECK(kind("POST /api/v1/friend_requests?target_user_id=123 HTTP/1.1\r\n") == "POST /api/v1/friend_requests?*");
    CHECK(get("/api/v12/lands/0123abcd/secretname/x?token=secret/a?b") == "GET /api/v12/lands/*/*/*?*");
    CHECK(kind("DELETE /api/v1/lands/ HTTP/1.1\r\n") == "DELETE /api/v1/lands/*" && get("/api/v1/a?") == "GET /api/v1/a?*");
    CHECK(get("/api/v1/a/b/c/d/e/f") == "GET /api/v1/a/*/*/*/*/*");  // 8 parts
    CHECK(get("/api/v1/a/b/c/d/e/f/g") == "GET /api/v1/a/*/*/*/*/*/...");
    CHECK(get("/api/v1/" + std::string(32, 's')) == "GET /api/v1/" + std::string(32, 's'));
    CHECK(get("/api/v1/" + std::string(33, 's')) == "GET /api/v1/*");
    for (const char* path : {"/api/v1/123", "/api/v1/deadbeef0", "/api/v1/Name", "/api/v1/a-b", "/api/v1/a%20b",
                             "/api/v1/a@b", "/api/v1/", "/api/v1/..", "/api/v1/a;b=c", "/api/v1/a#b", "/api/v1/\xc3\xa9"})
        CHECK(get(path) == "GET /api/v1/*");
    for (const char* path : {"", "/", "/secret", "/api", "/api/v1", "/api/secret/a", "/api/v/a", "/api/v123/a", "*",
                             "/api/v1x/a", "/secret/v1/a", "/API/v1/a", "//api/v1/a", "/api//v1/a", "/x/../api/v1/a",
                             "https://user:secret@host/api/v1/a", "api/v1/a", "?/api/v1/a"})
        CHECK(get(path) == "GET /*");
    CHECK(get(std::string("/api/v1/a\0b", 11)) == "GET /api/v1/*");
    // Another server, or a request still waiting: never the word.
    CHECK(kind("GET /api/v1/secret HTTP/1.1\r\n", false) == "GET /*" && kind("{}", false).empty());
    // Not a whole request line: a body can start like one.
    for (const char* r : {"GET /api/v1/secret", "GET /api/v1/secret ", "GET /api/v1/secret and more", "GET /api/v1/secret\r\n",
                          "GET /api/v1/secret HTTP/1.1", "GET /api/v1/secret HTTP/1.1\r", "GET /api/v1/secret HTTP/1.1\n",
                          "GET /api/v1/secret HTTP/2\r\n", "GET /api/v1/secret HTTP/1.1 x\r\n", "GET  /api/v1/secret HTTP/1.1\r\n",
                          "GET /api/v1/secret\r\n HTTP/1.1\r\n", "GET /api/v1/secret x HTTP/1.1\r\n"})
        CHECK(kind(r) == "GET /*");
    for (const char* other : {"", "GET", "get /a HTTP/1.1", "CONNECT host:443 HTTP/1.1", "{\"secret\": 1}", " GET /a",
                              "GETS /a", "Bearer secret"})
        CHECK(kind(other).empty());
    for (size_t extra : {0, 1, 2}) {  // the line's end is the 1023rd, 1024th or 1025th byte
        const std::string start = "GET /api/v1/lands/", end = " HTTP/1.1\r\n";
        const std::string r = start + std::string(1023 + extra - start.size() - end.size(), 's') + end;
        CHECK(r.size() == 1023 + extra && kind(r) == (extra < 2 ? "GET /api/v1/lands/*" : "GET /*"));
    }
    // Every way to cut each method's request: HttpStatusWatch and the label agree on what starts one, and the word is
    // only there with the whole line.
    for (const char* method : {"GET", "POST", "PUT", "PATCH", "DELETE", "HEAD", "OPTIONS", "CONNECT", "TRACE"}) {
        const std::string line = std::string(method) + " /api/v1/lands/secret?id=secret HTTP/1.1\r\n";
        const std::string whole = line + "Authorization: secret\r\n\r\n";
        for (size_t n = 0; n <= whole.size(); n++) {
            HttpStatusWatch w;
            const std::string r = whole.substr(0, n), k = kind(r);
            CHECK(w.sent(reinterpret_cast<const uint8_t*>(r.data()), n) == !k.empty());
            if (!k.empty()) CHECK(k == std::string(method) + (n < line.size() ? " /*" : " /api/v1/lands/*?*"));
        }
    }

    // A connection's line in the log: how far its last request got, and how the connection ended. The bytes go through
    // HttpStatusWatch, as in hle_ssl.cpp.
    OnlineTrace trace;
    HttpStatusWatch w1;
    const auto line = [&](int id, int64_t now) { return trace.line(id, now); };
    const auto write = [&](int id, HttpStatusWatch& w, const std::string& data, int64_t now) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(data.data());
        const bool word = !w.unanswered() && !w.overlapped();  // as hle_ssl.cpp, for the game's server
        trace.sent(id, w.sent(bytes, data.size()) ? request_label(bytes, data.size(), word) : "", now);
    };
    const auto read = [&](int id, HttpStatusWatch& w, const std::string& data, int64_t now) {
        const int status = w.received(reinterpret_cast<const uint8_t*>(data.data()), data.size());
        trace.received(id, data.size(), status, w.unanswered(), w.interim(), now);
    };
    const int c1 = trace.open("api.example", 1000);
    CHECK(line(c1, 13000) == "#1 api.example: opened 12.0 s ago, TLS not done; nothing sent; open");
    trace.connected(c1, 1200);
    CHECK(line(c1, 13000) == "#1 api.example: opened 12.0 s ago, TLS after 0.2 s; nothing sent; open");
    trace.write_waits(c1);
    CHECK(has(line(c1, 13000), "nothing sent, a write waits; open"));
    write(c1, w1, "POST /secret HTTP/1.1\r\n", 2000);
    CHECK(has(line(c1, 13000), "; request 1 (POST /*) sent 11.0 s ago, no answer; open"));
    write(c1, w1, "the body", 2500);
    trace.write_waits(c1);
    CHECK(has(line(c1, 13000), "; request 1 (POST /*) sent 11.0 s ago (in 0.5 s), no answer, a write waits; open"));
    write(c1, w1, "more of it", 2600);
    read(c1, w1, "", 2700);
    CHECK(has(line(c1, 13000), "(in 0.6 s), no answer; open"));
    read(c1, w1, "HTTP/", 3000);  // not the whole status line
    CHECK(has(line(c1, 13000), "(in 0.6 s), only 5 bytes of an answer; open"));
    read(c1, w1, "1.1 403 Forbidden\r\n\r\n", 3500);
    read(c1, w1, std::string(73, 'x'), 4000);
    CHECK(has(line(c1, 13000), ", answer 403 after 1.0 s, 99 bytes, the last 9.0 s ago; open"));
    write(c1, w1, "GET /api/v1/next/secret?id=1 HTTP/1.1\r\n", 5000);  // on the same connection: nothing is left of the first
    CHECK(has(line(c1, 13000), "; request 2 (GET /api/v1/next/*?*) sent 8.0 s ago, no answer; open"));
    trace.end(c1, "closed by the server", 12500);
    trace.end(c1, "closed by the game", 12900);
    CHECK(has(line(c1, 13000), ", no answer; closed by the server 0.5 s ago"));
    write(c1, w1, "OPTIONS /x", 12950);
    CHECK(has(line(c1, 13000), "; request 3 (OPTIONS /*) sent") && !has(line(c1, 13000), "answer 403"));

    CHECK(trace.request(c1) == "OPTIONS /*" && trace.request(99).empty());

    // The last answers, in order, with their requests; also when the connection isn't kept any more. A body, or a
    // second request before the first one's answer, doesn't show its word.
    OnlineTrace order;
    HttpStatusWatch w4;
    const int api = order.open("api.example", 0);
    const auto ask = [&](const std::string& data, int64_t now) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(data.data());
        const bool word = !w4.unanswered() && !w4.overlapped();
        order.sent(api, w4.sent(bytes, data.size()) ? request_label(bytes, data.size(), word) : "", now);
    };
    const auto answer = [&](const std::string& data, int64_t now) {
        const int status = w4.received(reinterpret_cast<const uint8_t*>(data.data()), data.size());
        order.received(api, data.size(), status, w4.unanswered(), w4.interim(), now);
    };
    ask("GET /api/v1/lands/1 HTTP/1.1\r\n\r\n", 1000), answer("HTTP/1.1 404 No\r\n\r\n", 1500);
    ask("GET /api/v1/friends HTTP/1.1\r\n\r\n", 2000), answer("HTTP/1.1 100 Go\r\n\r\nHTTP/1.1 200 OK\r\n\r\n", 2500);
    ask("POST /api/v1/up HTTP/1.1\r\n\r\n", 3000), ask("GET /api/v1/secret HTTP/1.1\r\n\r\n", 3100);
    answer("HTTP/1.1 503 No\r\n\r\n", 3500), answer("body", 3600);
    // A, B, A's answer, then B's body: no request's answer is due as far as the status says, but B still has its own.
    {
        HttpStatusWatch w;
        OnlineTrace t;
        const int id = t.open("api.example", 0);
        std::string labels;
        const auto put = [&](const std::string& data) {
            const auto* bytes = reinterpret_cast<const uint8_t*>(data.data());
            const bool word = !w.unanswered() && !w.overlapped();
            const std::string l = w.sent(bytes, data.size()) ? request_label(bytes, data.size(), word) : "";
            t.sent(id, l, 0);
            labels += l + ";";
        };
        const auto take = [&](const std::string& data) {
            const int status = w.received(reinterpret_cast<const uint8_t*>(data.data()), data.size());
            t.received(id, data.size(), status, w.unanswered(), w.interim(), 0);
        };
        const std::string ok = "HTTP/1.1 200 OK\r\n\r\n";
        put("GET /api/v1/first HTTP/1.1\r\n\r\n"), take(ok);  // one after the other: both words
        put("GET /api/v1/second HTTP/1.1\r\n\r\n");
        CHECK(!w.overlapped());
        put("POST /api/v1/secret HTTP/1.1\r\n\r\n"), take(ok);
        CHECK(!w.unanswered() && w.overlapped());
        put("GET /api/v1/secretword HTTP/1.1\r\n\r\n"), take(ok), take(ok);  // its body, and the answers
        put("GET /api/v1/secretlater HTTP/1.1\r\n\r\n"), take(ok);
        CHECK(labels == "GET /api/v1/first;GET /api/v1/second;POST /*;GET /*;GET /*;");
        for (const std::string& l : t.report(1000)) CHECK(!has(l, "secret"));
    }
    // The rest of A's answer is read after B's headers were sent: it isn't a status, and B's body is still to come.
    {
        HttpStatusWatch w;
        std::string labels;
        const auto put = [&](const std::string& data) {
            const auto* bytes = reinterpret_cast<const uint8_t*>(data.data());
            const bool word = !w.unanswered() && !w.overlapped();
            labels += (w.sent(bytes, data.size()) ? request_label(bytes, data.size(), word) : "") + ";";
        };
        const auto take = [&](const std::string& data) {
            return w.received(reinterpret_cast<const uint8_t*>(data.data()), data.size());
        };
        put("GET /api/v1/first HTTP/1.1\r\n\r\n");
        CHECK(take("HTTP/1.1 200 OK\r\nContent-Length: 40\r\n\r\n") == 200 && !w.overlapped());
        put("POST /api/v1/second HTTP/1.1\r\n\r\n");
        CHECK(!w.overlapped() && take("the rest of the first answer") == 0 && !w.unanswered() && w.overlapped());
        put("GET /api/v1/secretword HTTP/1.1\r\n\r\n");
        CHECK(labels == "GET /api/v1/first;POST /api/v1/second;GET /*;");
    }
    // An answer with no request known has no label.
    OnlineTrace unasked;
    unasked.received(unasked.open("api.example", 0), 10, 404, false, false, 0);
    CHECK(unasked.report(100).back() == "answer 404, 0.1 s ago (connection #1 api.example)");
    const std::vector<std::string> said = order.report(4000);
    CHECK(said.size() == 4 && said[0].starts_with("connection #1 api.example: opened 4.0 s ago") && !has(said[0], "secret"));
    CHECK(said[1] == "answer 404 to GET /api/v1/lands/*, 2.5 s ago (connection #1 api.example)");
    CHECK(said[2] == "answer 200 to GET /api/v1/friends, 1.5 s ago (connection #1 api.example)");
    CHECK(said[3] == "answer 503 to GET /*, 0.5 s ago (connection #1 api.example)");
    for (int i = 0; i < 12; i++) order.open("more.example", 5000);
    CHECK(order.line(api, 5000).empty() && order.request(api).empty() && order.report(5000).size() == 12 + 3);
    for (int i = 0; i < 12; i++) {  // 12 answers are kept
        const int id = order.open("more.example", 6000 + i);
        order.sent(id, "GET /*", 6000 + i), order.received(id, 20, 200 + i, false, false, 6000 + i);
    }
    const std::vector<std::string> full = order.report(7000);
    CHECK(full.size() == 24 && full[12].starts_with("answer 200 ") && full[23].starts_with("answer 211 "));

    // 100 Continue isn't the answer: in its own read, in pieces, or with the final one in the same read.
    const std::string go = "HTTP/1.1 100 Continue\r\n\r\n", busy = "HTTP/1.1 503 Busy\r\n\r\n";
    for (size_t piece : {1, 7, 13, 14, 1000}) {
        OnlineTrace t;
        HttpStatusWatch w;
        const int id = t.open("api.example", 0);
        const auto feed = [&](const std::string& data, int64_t now) {
            for (size_t at = 0; at < data.size(); at += piece) {
                const std::string part = data.substr(at, piece);
                const int status = w.received(reinterpret_cast<const uint8_t*>(part.data()), part.size());
                t.received(id, part.size(), status, w.unanswered(), w.interim(), now);
            }
        };
        w.sent(reinterpret_cast<const uint8_t*>("POST /x"), 7), t.sent(id, "POST /*", 0);
        feed(go, 100);
        CHECK(has(t.line(id, 11000), "sent 11.0 s ago, a 1xx answer after 0.1 s, no final answer; open"));
        feed(busy, 10500);
        CHECK(has(t.line(id, 11000), ", a 1xx answer after 0.1 s, answer 503 after 10.5 s, "));
        w.sent(reinterpret_cast<const uint8_t*>("GET /y"), 6), t.sent(id, "GET /*", 12000);
        CHECK(has(t.line(id, 12000), "request 2 (GET /*) sent 0.0 s ago, no answer; open"));
        feed(go + busy, 12500);
        CHECK(has(t.line(id, 13000), ", a 1xx answer after 0.5 s, answer 503 after 0.5 s, "));
    }
    // A WebSocket: what is written after its 101 isn't part of the request.
    OnlineTrace sockets;
    HttpStatusWatch w2;
    const int ws = sockets.open("nex.example", 0);
    w2.sent(reinterpret_cast<const uint8_t*>("GET /ws"), 7), sockets.sent(ws, "GET /*", 0);
    const std::string up = "HTTP/1.1 101 Switching\r\n\r\n";
    const int switched = w2.received(reinterpret_cast<const uint8_t*>(up.data()), up.size());
    sockets.received(ws, up.size(), switched, w2.unanswered(), w2.interim(), 200);
    sockets.sent(ws, "", 60000);
    sockets.received(ws, 10, 0, w2.unanswered(), w2.interim(), 61000);
    CHECK(has(sockets.line(ws, 62000), "request 1 (GET /*) sent 62.0 s ago, answer 101 after 0.2 s, 36 bytes, the last 1.0 s ago, "
                                       "another write 2.0 s ago; open"));

    HttpStatusWatch w3;
    const int c2 = trace.open("nex.example", 1000);  // not HTTP
    write(c2, w3, "\x01\x02", 2000);
    write(c2, w3, "\x03", 4000);
    CHECK(has(line(c2, 5000), "; data that isn't a known request sent 3.0 s ago (in 2.0 s), no answer; open"));
    read(c2, w3, "abc", 4500);
    CHECK(has(line(c2, 5000), ", answer after 2.5 s, 3 bytes, the last 0.5 s ago; open"));
    trace.end(c2, "closed by the game", 900);  // a clock that went back: no negative time
    CHECK(has(line(c2, 500), "opened 0.0 s ago") && has(line(c2, 500), "closed by the game 0.0 s ago"));

    // 12 are kept. The one that ended longest ago goes first: not the oldest, which may have just failed. With none
    // ended, the oldest goes. One that went, or 0 (no connection yet), changes nothing.
    OnlineTrace many;
    std::vector<int> ids;
    for (int i = 0; i < 12; i++) ids.push_back(many.open("more.example", 1000));
    for (int i = 11; i > 0; i--) many.end(ids[size_t(i)], "closed by the game", 2000 + 12 - i);
    many.end(ids[0], "closed by the game", 600000);
    many.open("more.example", 600100), many.open("more.example", 600100);
    CHECK(many.report(600200).size() == 12 && !many.line(ids[0], 600200).empty());
    CHECK(many.line(ids[11], 600200).empty() && many.line(ids[10], 600200).empty() && !many.line(ids[9], 600200).empty());
    OnlineTrace opened;
    for (int i = 0; i < 14; i++) opened.open("more.example", 1000);
    CHECK(opened.report(2000).size() == 12 && opened.line(2, 2000).empty() && !opened.line(3, 2000).empty());
    const std::vector<std::string> kept = opened.report(7000);
    for (int id : {0, 1, 2, 99}) {
        opened.connected(id, 6500), opened.sent(id, "GET /*", 6500), opened.write_waits(id);
        opened.received(id, 5, 200, false, false, 6500), opened.end(id, "closed", 6500);
        CHECK(opened.line(id, 7000).empty());
    }
    CHECK(opened.report(7000) == kept);

    LogLimit limit{3, 1000};  // 3 lines, then one a second
    CHECK(limit.take(5000) && limit.take(5000) && limit.take(5999) && !limit.take(5999));
    CHECK(limit.take(6000) && !limit.take(6000) && !limit.take(6999) && limit.take(7000));  // counted from the first
    CHECK(limit.take(99999) && limit.take(99999) && limit.take(99999) && !limit.take(99999));  // full again, no more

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

using Ms = std::chrono::milliseconds;
static int64_t ms_since(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration_cast<Ms>(std::chrono::steady_clock::now() - t).count();
}

// A thread waits in a call on a socket (Recv with or without a timeout, or Poll) while another closes it and binds its
// port again, at another address or the same one. The call ends with EBADF, Bind works, and what comes is the new
// socket's. timeout_ms 0: none.
static void closed_under_a_call(sock_t peer, bool poll, int timeout_ms, uint32_t again_at) {
    const int old = guest_socket();
    guest_timeout(old, timeout_ms / 1000, timeout_ms % 1000 * 1000);
    CHECK(guest_bind(old, 0) == 0);
    const uint16_t port = guest_port(old);
    int64_t got = 0;
    int error = 0;
    uint16_t events = 0;
    std::thread t([&] {
        char b[64];
        PollFd p = {old, 1, 0};  // POLLIN
        got = poll ? guest(hostnet_Poll, &p, 1, timeout_ms ? timeout_ms : -1) : guest(hostnet_Recv, old, b, sizeof b, 0);
        error = guest_errno();
        events = p.revents;
    });
    std::this_thread::sleep_for(Ms(60));
    auto t0 = std::chrono::steady_clock::now();
    CHECK(guest(hostnet_Close, old) == 0);
    CHECK(ms_since(t0) < 15);  // Close waits for nothing
    const int next = guest_socket();
    CHECK(next == old);  // the same number, another socket
    SockAddrIn at = {sizeof at, kAfInet, htons(port), htonl(again_at), {}};
    t0 = std::chrono::steady_clock::now();
    CHECK(guest(hostnet_Bind, next, &at, sizeof at) == 0);
    CHECK(ms_since(t0) < 400);  // a slice (20 ms), with room for a busy computer
    const sockaddr_in to = ipv4(INADDR_LOOPBACK, port);
    sendto(peer, "fresh", 5, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
    std::this_thread::sleep_for(Ms(50));  // time enough for the old call to take it
    char buf[64];
    guest_timeout(next, 0, 500000);
    CHECK(guest(hostnet_Recv, next, buf, sizeof buf, 0) == 5);
    t.join();
    if (poll) CHECK(got == 1 && events == 0x20);  // POLLNVAL
    else CHECK(got == -1 && error == kEBADF);
    CHECK(guest(hostnet_Close, next) == 0);
}

// Waits end when the game's timeout says, and a datagram ends one at once, not at the end of a slice.
static void wait_test(sock_t peer) {
    const int fd = guest_socket();
    CHECK(guest_bind(fd, 0) == 0);
    const sockaddr_in to = ipv4(INADDR_LOOPBACK, guest_port(fd));
    char b[64];
    for (const int ms : {7, 50, 130}) {  // under a slice, and over
        guest_timeout(fd, 0, ms * 1000);
        auto t0 = std::chrono::steady_clock::now();
        CHECK(guest(hostnet_Recv, fd, b, sizeof b, 0) == -1 && guest_errno() == kEAGAIN);
        CHECK(std::chrono::steady_clock::now() - t0 >= Ms(ms));
        CHECK(ms_since(t0) < ms + 100);
        PollFd p = {fd, 1, 0};
        t0 = std::chrono::steady_clock::now();
        CHECK(guest(hostnet_Poll, &p, 1, ms) == 0);
        CHECK(ms_since(t0) >= ms - 1 && ms_since(t0) < ms + 100);
    }
    guest_timeout(fd, 2, 0);
    int64_t best = 1000000;  // the best of a few: a busy computer may be late once
    for (int i = 0; i < 10; i++) {
        std::chrono::steady_clock::time_point sent;
        std::thread t([&] {
            std::this_thread::sleep_for(Ms(25));
            sent = std::chrono::steady_clock::now();
            sendto(peer, "x", 1, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
        });
        CHECK(guest(hostnet_Recv, fd, b, sizeof b, 0) == 1);
        const auto now = std::chrono::steady_clock::now();
        t.join();
        best = std::min(best, int64_t(std::chrono::duration_cast<std::chrono::microseconds>(now - sent).count()));
    }
    CHECK(best < 5000);
    guest(hostnet_Close, fd);
}

// SO_REUSEADDR and SO_REUSEPORT count when a socket is bound: the new socket has its own, whichever the kept one had.
static void reuse_test() {
#ifndef _WIN32  // there, SO_REUSEADDR alone lets any two sockets share a port, and there is no SO_REUSEPORT
    std::vector<int> options = {0x4};
#ifdef SO_REUSEPORT
    options.push_back(0x200);
#endif
    for (const int option : options)
        for (const bool before : {false, true})
            for (const bool after : {false, true}) {
                const int old = guest_socket();
                if (before) guest_set(old, option, 1);
                CHECK(guest_bind(old, 0) == 0);
                const uint16_t port = guest_port(old);
                guest(hostnet_Close, old);
                const int next = guest_socket();
                if (after) guest_set(next, option, 1);
                CHECK(guest_bind(next, port) == 0);
                CHECK((guest_option(next, option) != 0) == after);
                const int second = guest_socket();  // shares the port only with a socket that had the option at Bind
                guest_set(second, option, 1);
                CHECK((guest_bind(second, port) == 0) == after);
                guest(hostnet_Close, second);
                guest(hostnet_Close, next);
            }
    // Set once bound: too late for that socket, and not what a new one starts from.
    const int late = guest_socket();
    CHECK(guest_bind(late, 0) == 0);
    const uint16_t port = guest_port(late);
    guest_set(late, options.back(), 1);
    guest(hostnet_Close, late);
    const int next = guest_socket();
    guest_set(next, options.back(), 1);
    CHECK(guest_bind(next, port) == 0);
    const int second = guest_socket();
    guest_set(second, options.back(), 1);
    CHECK(guest_bind(second, port) == 0);
    guest(hostnet_Close, second);
    guest(hostnet_Close, next);
#endif
}

// A socket that went through Shutdown reads as closed for good: the next one at its port does not start from it.
static void shutdown_test() {
    for (const int how : {0, 1, 2}) {
        const int old = guest_socket();
        CHECK(guest_bind(old, 0) == 0);
        const uint16_t port = guest_port(old);
        guest(hostnet_Shutdown, old, how);  // ENOTCONN on Linux, which shuts it all the same
        guest(hostnet_Close, old);
        const int next = guest_socket();
        guest_timeout(next, 0, 50000);
        CHECK(guest_bind(next, port) == 0);
        char b[8];
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(guest(hostnet_Recv, next, b, sizeof b, 0) == -1 && guest_errno() == kEAGAIN);
        CHECK(ms_since(t0) >= 49);
        SockAddrIn self = loopback(port);
        CHECK(guest(hostnet_SendTo, next, "x", 1, 0, &self, sizeof self) == 1);
        CHECK(guest(hostnet_Recv, next, b, sizeof b, 0) == 1);
        guest(hostnet_Close, next);
    }
}

static bool port_free(uint16_t port) {  // to a socket that is not the game's, as Local Play's are
    const sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    const sockaddr_in a = ipv4(INADDR_LOOPBACK, port);
    const bool ok = bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0;
    sock_close(s);
    return ok;
}

// A kept socket's port is free again after 3 s with no other call, and at once when Local Play starts.
static void release_test() {
    const auto closed_port = [] {
        const int fd = guest_socket();
        CHECK(guest_bind(fd, 0) == 0);
        const uint16_t port = guest_port(fd);
        guest(hostnet_Close, fd);
        return port;
    };
    hostnet_release_kept();
    const uint16_t first = closed_port();
    std::this_thread::sleep_for(Ms(1500));
    const uint16_t second = closed_port();  // its 3 s are its own
    std::this_thread::sleep_for(Ms(1000));
    CHECK(!port_free(first) && !port_free(second));  // 2.5 s and 1 s
    std::this_thread::sleep_for(Ms(1000));
    CHECK(port_free(first) && !port_free(second));  // 3.5 s and 2 s
    std::this_thread::sleep_for(Ms(1500));
    CHECK(port_free(second));  // 3.5 s
    const uint16_t third = closed_port();  // after the expiry went idle
    CHECK(!port_free(third));
    hostnet_release_kept();
    CHECK(port_free(third));

    // Local Play starts with a call still on a closed socket, and another socket is closed after that.
    const int busy = guest_socket();
    CHECK(guest_bind(busy, 0) == 0);
    const uint16_t busy_port = guest_port(busy);
    const int open = guest_socket();
    CHECK(guest_bind(open, 0) == 0);
    const uint16_t open_port = guest_port(open);
    std::thread t([&] {
        char b[8];
        CHECK(guest(hostnet_Recv, busy, b, sizeof b, 0) == -1 && guest_errno() == kEBADF);
    });
    std::this_thread::sleep_for(Ms(60));
    guest(hostnet_Close, busy);
    g_local_play = true;
    const auto t0 = std::chrono::steady_clock::now();
    hostnet_release_kept();
    CHECK(ms_since(t0) < 400);
    CHECK(port_free(busy_port));
    guest(hostnet_Close, open);
    CHECK(port_free(open_port));
    g_local_play = false;
    t.join();
}

// Many closed sockets use up their own lines in the log, not those of the report made when the game shows an error.
static void report_limit_test() {
    SockAddrIn nowhere = loopback(9);
    for (int i = 0; i < 300; i++) {
        const int fd = guest_socket();
        guest(hostnet_SendTo, fd, "x", 1, 0, &nowhere, sizeof nowhere);
        guest(hostnet_Close, fd);
    }
    const int fd = guest_socket();
    guest(hostnet_SendTo, fd, "x", 1, 0, &nowhere, sizeof nowhere);
    g_log.clear();
    hostnet_report();
    CHECK(has(g_log, "still open") && has(g_log, "1 sent, 0 received"));
    for (int i = 0; i < 100; i++) hostnet_report();
    g_log.clear();
    hostnet_report();
    CHECK(g_log.empty());  // limited too
    guest(hostnet_Close, fd);
}

// Whether an error the game shows is about online play: not during Local Play, nor just after it ended, until the
// game goes online again (opens a socket) or 10 s have passed.
static void whose_error_test() {
    CHECK(!local_play_error(0, 5000));  // no Local Play yet
    CHECK(local_play_error(5000, 5000) && local_play_error(5000, 14999) && !local_play_error(5000, 15000));
    CHECK(hostnet_error_is_online());
    g_local_play = true;
    CHECK(!hostnet_error_is_online());
    hostnet_local_play_ended();  // as ldn::Finalize does, before the session is over
    CHECK(!hostnet_error_is_online());
    g_local_play = false;
    CHECK(!hostnet_error_is_online());  // the error shown after Finalize
    CHECK(!hostnet_error_is_online());  // and another one
    const int fd = guest_socket();
    CHECK(hostnet_error_is_online());
    guest(hostnet_Close, fd);
    g_online = false;  // signed out, or Nextendo off
    CHECK(!hostnet_error_is_online());
    g_online = true;
}

// Calls, closes, binds and reports at once: for ThreadSanitizer and AddressSanitizer.
static void stress_test() {
    const int fixed = guest_socket();
    CHECK(guest_bind(fixed, 0) == 0);
    guest_timeout(fixed, 0, 1000);
    SockAddrIn to = loopback(guest_port(fixed));
    std::atomic<bool> stop{false};
    std::atomic<int> shared{fixed};
    std::vector<std::thread> threads;
    for (int i = 0; i < 2; i++)
        threads.emplace_back([&] {
            char b[64];
            while (!stop) {
                guest(hostnet_SendTo, fixed, "abc", 3, 0, &to, sizeof to);
                guest(hostnet_Recv, fixed, b, sizeof b, 0);
                guest(hostnet_Recv, shared.load(), b, sizeof b, 0x80);  // MSG_DONTWAIT, maybe as it closes
                PollFd p = {shared.load(), 1, 0};
                guest(hostnet_Poll, &p, 1, 1);
            }
        });
    threads.emplace_back([&] {
        while (!stop) hostnet_report(), std::this_thread::sleep_for(Ms(1));
    });
    threads.emplace_back([&] {
        while (!stop) {
            const int a = guest_socket();
            shared = a;
            guest_bind(a, 0);
            const uint16_t port = guest_port(a);
            guest(hostnet_Close, a);
            const int b = guest_socket();
            shared = b;
            if (port) CHECK(guest_bind(b, port) == 0);
            guest(hostnet_SendTo, b, "z", 1, 0, &to, sizeof to);
            guest(hostnet_Close, b);
        }
    });
    std::this_thread::sleep_for(Ms(1500));
    stop = true;
    for (auto& t : threads) t.join();
    guest(hostnet_Close, fixed);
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

    for (const int timeout_ms : {2000, 0})
        for (const uint32_t at : {uint32_t(INADDR_ANY), uint32_t(INADDR_LOOPBACK)})
            for (const bool poll : {false, true}) closed_under_a_call(peer, poll, timeout_ms, at);
    wait_test(peer);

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
    int s = guest_socket();
    CHECK(guest(hostnet_Send, s, "x", 1, 0) == -1);
#ifdef __linux__  // elsewhere: ENOTCONN
    CHECK(guest_errno() == kEDESTADDRREQ);
    g_log.clear();
    hostnet_report();
    CHECK(has(g_log, "first error 89 sending, with no address"));
    guest(hostnet_Close, s);
    s = guest_socket();
    SockAddrIn all = {sizeof all, kAfInet, htons(9), htonl(0x7FFFFFFF), {}};  // loopback's: needs no network
    CHECK(guest(hostnet_SendTo, s, "x", 1, 0, &all, sizeof all) == -1);
    CHECK(guest_errno() == kEACCES);  // no SO_BROADCAST: refused here, nothing is sent
    g_log.clear();
    hostnet_report();
    CHECK(has(g_log, "first error 13 sending to 127.255.x.x (loopback)"));
#else
    CHECK(guest_errno() == kENOTCONN || guest_errno() == kEDESTADDRREQ);
#endif
    guest(hostnet_Close, s);

    // A connected socket's sends count for the address it is connected to.
    const int linked = guest_socket();
    CHECK(guest(hostnet_Connect, linked, &to_peer, sizeof to_peer) == 0);
    CHECK(guest(hostnet_Send, linked, "a", 1, 0) == 1 && guest(hostnet_Send, linked, "b", 1, 0) == 1);
    const sockaddr_in linked_at = ipv4(INADDR_LOOPBACK, guest_port(linked));
    sendto(peer, "c", 1, 0, reinterpret_cast<const sockaddr*>(&linked_at), sizeof linked_at);
    guest_timeout(linked, 1, 0);
    CHECK(guest(hostnet_Recv, linked, buf, sizeof buf, 0) == 1);
    g_log.clear();
    guest(hostnet_Close, linked);
    CHECK(has(g_log, "127.0.x.x (loopback) 2 sent, 1 received"));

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
    whose_error_test();
    report_limit_test();
    release_test();  // none is kept after it: there is room for the next ones
    reuse_test();
    shutdown_test();
    stress_test();
    if (!g_failed) std::printf("hostnet_test: all passed\n");
    return g_failed ? 1 : 0;
}
