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
#include <vector>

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
    bool waiting_ = false, skipping_ = false, interim_ = false, overlapped_ = false;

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
    bool sent(const uint8_t* p, size_t size) {  // whether it is the start of a request
        const std::string_view text(reinterpret_cast<const char*>(p), std::min<size_t>(size, 8));
        for (const char* method : {"GET ", "POST ", "PUT ", "PATCH ", "DELETE ", "HEAD ", "OPTIONS "})
            if (text.starts_with(method)) {
                std::fill(std::begin(line_), std::end(line_), '\0');
                overlapped_ = overlapped_ || waiting_;
                n_ = end_ = 0, waiting_ = true, skipping_ = interim_ = false;
                return true;
            }
        return false;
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
                skipping_ = interim_ = true;
                continue;
            }
            waiting_ = false;
            if (!status) overlapped_ = true;  // not a status: maybe the rest of the answer before this request's
            return status;
        }
        return 0;
    }
    bool interim() const { return interim_; }  // a 1xx answer came for the last request
    // A request was sent while another waited for its answer, or a body looked like one, or an answer didn't start with
    // a status. For good: from then on, an answer may be to any request, and one without its own may still be sending
    // its body.
    bool overlapped() const { return overlapped_; }
    bool unanswered() const { return waiting_; }  // a request was sent, and its last answer's status hasn't come
};

// A server's name for the log. Only what is clearly a name ("api.example.com"): no address in any form, no port, and
// nothing else a host name could be made to hold.
inline std::string server_label(const std::string& host) {
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    const size_t dot = host.rfind('.');
    bool name = dot != std::string::npos && dot > 0 && dot + 1 < host.size() && host.size() <= 253;
    for (size_t i = 0; name && i < host.size(); i++) {
        const char c = host[i];
        name = letter(c) || i == dot || (i < dot && ((c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'));
    }
    return name ? host : "a server not given by name";
}

// The game's API server (Orville, the design portal...): the only one whose requests' first word is shown.
inline constexpr std::string_view kGameApiHost = "api.hac.lp1.acbaa.srv.nintendo.net";

// What kind of request the start of one asks for, without anything of whose it is: its method and, with `word`, after
// "/api/v<n>/" the first word of the path ("GET /api/v1/friends/*?*"). Any other part of the path is "*", also a word,
// as it may be a name or an id; what follows the "?" is one "*". Other paths are "/*": their first part may be
// anything. So are all without `word`, and those whose whole line ("... HTTP/1.1" and its end) isn't in these bytes
// (the first 1024): they may not be a request's. "" when there is no known method.
inline std::string request_label(const uint8_t* p, size_t size, bool word) {
    const std::string_view text(reinterpret_cast<const char*>(p), std::min<size_t>(size, 1024));
    const size_t space = text.find(' ');
    const std::string_view method = text.substr(0, space);
    bool known = false;
    for (const char* m : {"GET", "POST", "PUT", "PATCH", "DELETE", "HEAD", "OPTIONS"}) known = known || method == m;
    if (space == std::string_view::npos || !known) return {};
    const std::string any = std::string(method) + " /*";
    const std::string_view rest = text.substr(space + 1);
    const size_t line = rest.find("\r\n"), end = rest.find(' ');
    if (!word || line == std::string_view::npos || end >= line) return any;
    if (const std::string_view v = rest.substr(end, line - end); v != " HTTP/1.1" && v != " HTTP/1.0") return any;
    const std::string_view target = rest.substr(0, end), path = target.substr(0, target.find('?'));
    std::vector<std::string_view> parts;
    for (size_t at = 1; path.starts_with('/') && at <= path.size();) {
        const size_t slash = std::min(path.find('/', at), path.size());
        parts.push_back(path.substr(at, slash - at));
        at = slash + 1;
    }
    const auto only = [](std::string_view s, size_t most, const char* chars) {
        return !s.empty() && s.size() <= most && s.find_first_not_of(chars) == std::string_view::npos;
    };
    if (parts.size() < 3 || parts[0] != "api" || !parts[1].starts_with('v')) return any;
    if (!only(parts[1].substr(1), 2, "0123456789")) return any;
    std::string out = std::string(method) + " /api/" + std::string(parts[1]);
    out += only(parts[2], 32, "abcdefghijklmnopqrstuvwxyz_") ? "/" + std::string(parts[2]) : "/*";
    for (size_t i = 3; i < parts.size() && i < 8; i++) out += "/*";
    if (parts.size() > 8) out += "/...";
    return out + (path.size() < target.size() ? "?*" : "");
}

// What the log says about a TLS connection and the last request on it: times, counts, the status and how it ended.
// Of what was sent it is only given request_label's text, and of what was received, the status. Times are in ms, from
// any start.
struct OnlineConn {
    int id = 0;
    std::string host;
    int64_t opened = 0, connected = -1;  // its first handshake call; the handshake done
    int64_t sent = -1, wrote = -1;       // the request: its start and its last bytes
    int64_t early = -1;                  // the first bytes received for it, a 1xx answer's too
    int64_t first = -1, last = -1;       // the answer: its start and its last bytes
    int64_t later = -1;                  // the last write since the answer began (WebSocket frames after a 101)
    int64_t ended = -1;
    int requests = 0, status = 0;
    uint64_t early_bytes = 0, bytes = 0;  // headers included; the answer's are from the read that had its status on
    bool write_waits = false, http = false, interim = false;  // interim: a 1xx answer came first (100 Continue)
    std::string request;  // its request_label
    std::string end;

    // "#3 <host>: opened 14.1 s ago, TLS after 0.2 s; request 2 (GET /api/v1/x/*) sent 11.9 s ago, no answer; open"
    std::string text(int64_t now) const {
        const auto s = [](int64_t ms) {
            char b[32];
            std::snprintf(b, sizeof b, "%.1f s", double(ms < 0 ? 0 : ms) / 1000);
            return std::string(b);
        };
        std::string t = "#" + std::to_string(id) + " " + host + ": opened " + s(now - opened) + " ago, ";
        t += connected < 0 ? "TLS not done" : "TLS after " + s(connected - opened);
        if (sent < 0)
            t += "; nothing sent";
        else {
            t += http ? "; request " + std::to_string(requests) + " (" + request + ")"
                      : std::string("; data that isn't a known request");
            t += " sent " + s(now - sent) + " ago" + (wrote > sent ? " (in " + s(wrote - sent) + ")" : "");
            if (interim) t += ", a 1xx answer after " + s(early - sent);
            if (first >= 0)
                t += ", answer " + (status ? std::to_string(status) + " " : std::string()) + "after " +
                     s(first - sent) + ", " + std::to_string(bytes) + " bytes, the last " + s(now - last) + " ago";
            else if (interim)
                t += ", no final answer";
            else
                t += early_bytes ? ", only " + std::to_string(early_bytes) + " bytes of an answer" : ", no answer";
            if (later >= 0) t += ", another write " + s(now - later) + " ago";
        }
        if (write_waits) t += ", a write waits";
        return t + "; " + (ended < 0 ? std::string("open") : end + " " + s(now - ended) + " ago");
    }
};

// The last connections, oldest first. Not locked: its user's lock covers it.
class OnlineTrace {
    static constexpr size_t kKept = 12;
    struct Answer {
        int conn, status;
        std::string host, request;
        int64_t at;
    };
    std::vector<OnlineConn> conns_;
    std::vector<Answer> answers_;  // the last ones' final statuses, also of connections that were left out since
    int next_ = 0;

    OnlineConn* find(int id) {
        for (OnlineConn& c : conns_)
            if (c.id == id) return &c;
        return nullptr;  // none, or left out since
    }

public:
    int open(const std::string& label, int64_t now) {
        // Full: the one that ended longest ago goes (the first one opened may have just failed), else the oldest, whose
        // later answers aren't kept.
        if (conns_.size() >= kKept) {
            auto out = conns_.end();
            for (auto c = conns_.begin(); c != conns_.end(); ++c)
                if (c->ended >= 0 && (out == conns_.end() || c->ended < out->ended)) out = c;
            conns_.erase(out != conns_.end() ? out : conns_.begin());
        }
        OnlineConn c;
        c.id = ++next_, c.host = label, c.opened = now;
        conns_.push_back(c);
        return c.id;
    }
    void connected(int id, int64_t now) {
        if (OnlineConn* c = find(id)) c->connected = now;
    }
    // Bytes went out: the start of a request (its request_label), or the rest of one or something else ("").
    void sent(int id, const std::string& label, int64_t now) {
        OnlineConn* c = find(id);
        if (!c) return;
        c->write_waits = false;
        const bool request = !label.empty();
        if (request || c->sent < 0) {
            c->request = label;
            c->sent = c->wrote = now, c->early = c->first = c->last = c->later = -1;
            c->status = 0, c->early_bytes = c->bytes = 0, c->http = request, c->interim = false;
            c->requests += request;
        } else if (c->first >= 0) {
            c->later = now;
        } else {
            c->wrote = now;
        }
    }
    void write_waits(int id) {
        if (OnlineConn* c = find(id)) c->write_waits = true;
    }
    // Bytes came in. `status`, `waiting` and `interim` are HttpStatusWatch's after them: while it waits for the final
    // status, they are no answer yet.
    void received(int id, size_t bytes, int status, bool waiting, bool interim, int64_t now) {
        OnlineConn* c = find(id);
        if (!c || !bytes) return;
        if (c->first < 0 && c->early < 0) c->early = now;
        if (interim) c->interim = true;
        if (waiting) return void(c->early_bytes += bytes);
        if (c->first < 0) {
            c->first = c->interim ? now : c->early;
            if (!c->interim) c->bytes = c->early_bytes;
        }
        c->last = now, c->bytes += bytes;
        if (!status) return;
        c->status = status;
        if (answers_.size() >= kKept) answers_.erase(answers_.begin());
        answers_.push_back({id, status, c->host, c->request, now});
    }
    // The last request's label, "" when there is none or the connection was left out.
    std::string request(int id) const {
        for (const OnlineConn& c : conns_)
            if (c.id == id) return c.request;
        return {};
    }
    // Only the first end counts: the game closes its side after any other.
    void end(int id, const std::string& how, int64_t now) {
        if (OnlineConn* c = find(id); c && c->ended < 0) c->ended = now, c->end = how;
    }
    std::string line(int id, int64_t now) const {
        for (const OnlineConn& c : conns_)
            if (c.id == id) return c.text(now);
        return {};
    }
    std::vector<std::string> report(int64_t now) const {
        std::vector<std::string> out;
        for (const OnlineConn& c : conns_) out.push_back("connection " + c.text(now));
        for (const Answer& a : answers_) {
            char age[32];
            std::snprintf(age, sizeof age, "%.1f", double(std::max<int64_t>(now - a.at, 0)) / 1000);
            out.push_back("answer " + std::to_string(a.status) + (a.request.empty() ? "" : " to ") + a.request +
                          ", " + age + " s ago (connection #" + std::to_string(a.conn) + " " + a.host + ")");
        }
        return out;
    }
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
