// What the log and the Online page say about an online visit that failed (hle_hostnet.cpp, hle_net.cpp). Players post
// their logs: no whole address goes in, nor anything of a datagram but the counts.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <string>
#include <string_view>

namespace nx {

// Addresses in host byte order.
inline const char* address_class(uint32_t ip) {
    const uint32_t a = ip >> 24, b = (ip >> 16) & 255;
    if (!ip) return "none";
    if (a == 127) return "loopback";
    if (a == 10 || (a == 172 && b >= 16 && b < 32) || (a == 192 && b == 168)) return "private";
    if (a == 169 && b == 254) return "link-local";
    if (a == 100 && b >= 64 && b < 128) return "CGNAT";  // the provider's NAT, or a VPN such as Tailscale
    if (a == 192 && b == 0 && ((ip >> 8) & 255) == 0) return "IPv6-only network";  // 192.0.0.0/24: Android's 464XLAT
    if (a >= 224) return "multicast or broadcast";
    return "public";
}

// The game's sockets are IPv4 only (the Switch has no IPv6). masked_address(ip) takes a plain IPv4 address; from raw
// bytes, anything else (IPv6, an IPv4 address inside one too) is not shown at all.
inline std::string masked_address(uint32_t ip) {  // "203.0.x.x (public)"
    char b[64];
    std::snprintf(b, sizeof b, "%u.%u.x.x (%s)", ip >> 24, (ip >> 16) & 255, address_class(ip));
    return b;
}

inline std::string masked_address(const uint8_t* bytes, size_t n) {  // in network byte order
    if (!bytes || n != 4) return "an address that is not IPv4";
    return masked_address(uint32_t(bytes[0]) << 24 | uint32_t(bytes[1]) << 16 | uint32_t(bytes[2]) << 8 | bytes[3]);
}

// The NAT check's answers on one socket: four big-endian words {kind, outside port, outside address, the address the
// question gave}. That layout was never seen against a server here, so an answer only counts when it repeats the
// address of the question; the others are counted as not understood, and nothing is said from them.
struct NatAnswers {
    uint32_t asked = 0;  // the address in the question
    uint32_t port = 0, ip = 0;
    int understood = 0, other = 0;
    bool port_changed = false, ip_changed = false;

    static uint32_t word(const uint8_t* p, int i) {
        p += i * 4;
        return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
    }
    void question(const void* data, size_t n) {
        if (n == 16) asked = word(static_cast<const uint8_t*>(data), 3);
    }
    void answer(const void* data, size_t n) {
        const auto* p = static_cast<const uint8_t*>(data);
        if (n != 16 || !asked || word(p, 3) != asked || !word(p, 1) || word(p, 1) > 0xFFFF || !word(p, 2)) {
            other++;
            return;
        }
        if (understood++) {
            port_changed |= word(p, 1) != port;
            ip_changed |= word(p, 2) != ip;
        } else {
            port = word(p, 1), ip = word(p, 2);
        }
    }
    std::string text(uint16_t local_port) const {  // "" without answers
        if (!understood) return other ? std::to_string(other) + " answers, not understood" : "";
        std::string s = std::to_string(understood) + " answers, seen from outside as " + masked_address(ip);
        if (ip_changed) s += ", then as another address";
        if (port_changed) return s + ", on a port that changes (symmetric NAT: direct connections often fail)";
        if (understood == 1) return s + ", on one port (a single answer cannot tell the kind of NAT)";
        return s + (port == local_port ? ", always on this port" : ", always on one other port");
    }
};

// How often something may go in the log: `burst` times at once, and once more every `every_ms` after that.
struct LogLimit {
    int burst;
    int64_t every_ms;
    int left = burst;
    int64_t since = 0;  // when the count last changed
    bool take(int64_t now_ms) {
        if (left < burst) {
            const int64_t more = (now_ms - since) / every_ms;
            if (more > 0) left = int(left + more < burst ? left + more : burst), since += more * every_ms;
        }
        if (left <= 0) return false;
        if (left == burst) since = now_ms;
        left--;
        return true;
    }
};

// An error code the game shows, "2618-0513": its two numbers, else "" when they are not a code's.
inline std::string error_code_text(uint32_t category, uint32_t number) {
    if (category < 2000 || category > 9999 || number > 9999) return "";
    char b[16];
    std::snprintf(b, sizeof b, "%04u-%04u", category, number);
    return b;
}

// A Result as the code the console shows for it: "2<module>-<description>" (2219-3004), or "" for success.
inline std::string result_code_text(uint32_t result) {
    const uint32_t module = result & 0x1ff, description = result >> 9 & 0x1fff;
    return module ? error_code_text(2000 + module, description) : "";
}

// The status of a server's answers to HTTP/1.x requests over a TLS connection: the three digits of each "HTTP/1.x NNN"
// line, and nothing else of the request or the answer is kept. The line can come in any number of pieces. Answers
// before the last (100 Continue) are passed over; what isn't an HTTP request (NEX, WebSocket frames) is not looked at.
class HttpStatusWatch {
    char line_[13] = {};  // "HTTP/1.1 200" and what ends the number
    size_t n_ = 0;
    size_t end_ = 0;  // how much of the "\r\n\r\n" that ends a 1xx answer was read
    bool waiting_ = false, skipping_ = false;

    int take_line() {
        const std::string_view l(line_, sizeof line_);
        const bool digits = l[9] >= '1' && l[9] <= '5' && l[10] >= '0' && l[10] <= '9' && l[11] >= '0' && l[11] <= '9';
        const int status = l.starts_with("HTTP/1.") && l[8] == ' ' && digits && (l[12] == ' ' || l[12] == '\r')
                               ? (l[9] - '0') * 100 + (l[10] - '0') * 10 + (l[11] - '0') : 0;
        end_ = l[12] == '\r';
        std::fill(std::begin(line_), std::end(line_), '\0');
        n_ = 0;
        return status;
    }

public:
    // The game sends something. Only the start of a request counts, by its method: the rest of one, or of its body,
    // changes nothing.
    void sent(const uint8_t* p, size_t size) {
        const std::string_view text(reinterpret_cast<const char*>(p), std::min<size_t>(size, 8));
        for (const char* method : {"GET ", "POST ", "PUT ", "PATCH ", "DELETE ", "HEAD "})
            if (text.starts_with(method)) {
                std::fill(std::begin(line_), std::end(line_), '\0');
                n_ = end_ = 0, waiting_ = true, skipping_ = false;
                return;
            }
    }
    // Bytes received: the status once the last answer's line has been read, else 0.
    int received(const uint8_t* p, size_t size) {
        for (; waiting_ && size; p++, size--) {
            const char ch = char(*p);
            if (skipping_) {
                end_ = ch == "\r\n\r\n"[end_] ? end_ + 1 : size_t(ch == '\r');
                if (end_ == 4) skipping_ = false, end_ = 0;
                continue;
            }
            line_[n_++] = ch;
            if (n_ < sizeof line_) continue;
            const int status = take_line();
            if (status / 100 == 1 && status != 101) {
                skipping_ = true;
                continue;
            }
            waiting_ = false;
            return status;
        }
        return 0;
    }
    bool unanswered() const { return waiting_; }  // a request was sent, and its last answer's status hasn't come
};

// Whether an error shown now is Local Play's, when that ended at ended_ms (0: no session, or the game has opened an
// online socket since). The game shows a session's error after ldn::Finalize, so it counts for 10 s. Both limits end
// it: a later error is an online one, even one that comes before any socket (a refused token).
inline bool local_play_error(int64_t ended_ms, int64_t now_ms) { return ended_ms && now_ms - ended_ms < 10'000; }

// What is known of a code, only for those seen in players' reports: Login is the server refusing the login
// (the log ends at its connection), Peer the game not reaching the other player once both were signed in.
enum class OnlineProblem { Other, Login, Peer };
inline OnlineProblem online_problem(const std::string& code) {
    if (code == "2306-0802") return OnlineProblem::Login;
    if (code == "2618-0513" || code == "2618-0519") return OnlineProblem::Peer;
    return OnlineProblem::Other;
}

std::string online_last_error();  // hle_net.cpp: the last code the game showed while online, "" without one

}  // namespace nx
