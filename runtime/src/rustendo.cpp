// Rustendo server support (rustendo.h).
#include "rustendo.h"

#include "nextendo_http.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>

#if !defined(NX_LAUNCHER_UI)
#include <nx/runtime.h>
#include "config.h"
#else
namespace nx {
void log(const char* fmt, ...);
}
#endif

namespace nx::rustendo {

using namespace nextendo;

namespace {

// The live server. Its website is behind Cloudflare, which passes only HTTPS for that name, so the game's Nintendo
// names go to the server's own address. The NAT check needs two different addresses, both on UDP 10025.
constexpr const char* kLiveApi = "https://rustendo.network";
constexpr const char* kLiveIp = "188.40.72.254";
constexpr const char* kLiveNatIp = "188.40.72.239";
constexpr const char* kLiveClientId = "c986427c429b4ae3";
// The live server's key (December 2026): one certificate (the Rustendo CA's, from the servers' shared certs) for
// every name it answers, the NEX secure server's port included.
constexpr const char* kLivePins[] = {"d92ieP/oIuQo9TWafDriGUGSfNJHVKYv8VfV8k16OTw="};
constexpr const char* kDefaultCustomApi = "http://127.0.0.1:8090";

std::mutex g_mu;
std::string g_api_override;
std::atomic<int> g_custom_override{-1};  // -1: config

bool env_set(const char* name) {
    const char* e = std::getenv(name);
    return e && e[0];
}

std::string error_text(const HttpResponse& r) {
    return r.status ? "server answered " + std::to_string(r.status) : (r.error.empty() ? "no answer" : r.error);
}

// What the account API refused, as a coded line the player can look up (docs/RUSTENDO.md, "Error codes"). The
// server's reasons are matched by their text: it gives no codes of its own.
std::string refusal(const HttpResponse& r, const std::string& what) {
    const std::string why = json_str(r.body, "error");
    const auto says = [&](const char* s) { return why.find(s) != std::string::npos; };
    if (!r.status) return "RUS-104: Rustendo did not answer (" + error_text(r) + "). Check your connection and the server status.";
    if (r.status == 401) return "RUS-103: your Rustendo sign-in has expired. Sign out, then sign in again.";
    if (says("verify your email"))
        return "RUS-101: online play needs a confirmed e-mail address. Confirm it on rustendo.network, then restart the game.";
    if (says("suspended")) return "RUS-102: this Rustendo account is suspended.";
    if (says("Discord")) return "RUS-201: Island Backups need your Discord linked to your account (rustendo.network, Settings).";
    if (says("insufficient_scope"))
        return "RUS-105: the sign-in lacks a permission the game needs. Sign out, then sign in again and allow all.";
    return "RUS-199: Rustendo refused " + what + (why.empty() ? " (HTTP " + std::to_string(r.status) + ")." : ": " + why);
}

std::string g_cloud_error;  // the last Island Backup refusal, "" after a success (g_mu)

std::string title_path(const char* api, uint64_t title_id) {
    char id[17];
    std::snprintf(id, sizeof id, "%016llx", (unsigned long long)title_id);
    return std::string(api) + id;
}

}  // namespace

bool active() { return mode() == Mode::Rustendo; }

bool custom() {
    if (env_set("RUSTENDO_API")) return true;
    if (const int o = g_custom_override.load(); o >= 0) return o == 1;
#if !defined(NX_LAUNCHER_UI)
    return config_get("online.rustendo.custom", "0") == "1";
#else
    return false;
#endif
}

void set_api_override(const std::string& base) {
    std::lock_guard lk(g_mu);
    g_api_override = base;
}

void set_custom_override(bool on) { g_custom_override = on ? 1 : 0; }

// Named explicitly by the player, so any http(s) address is taken as given.
std::string api() {
    if (!custom()) return kLiveApi;
    std::string b = env_or("RUSTENDO_API", "");
    if (b.empty()) {
        std::lock_guard lk(g_mu);
        b = g_api_override;
    }
#if !defined(NX_LAUNCHER_UI)
    if (b.empty()) b = config_get("online.rustendo_api", "");
#endif
    b = trim(b);
    while (!b.empty() && b.back() == '/') b.pop_back();
    if (!b.empty() && b.rfind("http://", 0) != 0 && b.rfind("https://", 0) != 0) {
        log("rustendo: ignoring rustendo_api=%s (needs http:// or https://)", b.c_str());
        b.clear();
    }
    return b.empty() ? kDefaultCustomApi : b;
}

std::string server_ip() {
    return custom() ? address_of("RUSTENDO_SERVER_IP", "online.rustendo.server", "127.0.0.1")
                    : address_of("RUSTENDO_SERVER_IP", nullptr, kLiveIp);
}

std::string nat_ip() {  // a custom server's must differ from its server_ip
    return custom() ? address_of("RUSTENDO_NAT_IP", "online.rustendo.nat", "127.0.0.2")
                    : address_of("RUSTENDO_NAT_IP", nullptr, kLiveNatIp);
}

// A custom server needs no registration (any loopback app may ask), so the name is only a label there.
std::string client_id() { return custom() ? "acnhrecomp" : kLiveClientId; }

const char* account_file() { return custom() ? "rustendo_account.json" : "rustendo_network_account.json"; }

// GET /api/game/id-token: {id_token, expires_in, nickname}.
bool fetch_id_token(Account& a, std::string& error) {
    const auto r = api_get("/api/game/id-token");
    a.nex_token = r.status == 200 ? json_str(r.body, "id_token") : std::string();
    if (a.nex_token.empty()) {
        error = refusal(r, "a game token");
        return false;
    }
    const uint64_t ttl = json_u64(r.body, "expires_in");
    a.nex_expires_unix = now_unix() + (ttl ? ttl : 3600);
    return true;
}

void read_friend(const std::string& o, Friend& f) {
    if (!f.nsa) f.nsa = parse_hex16(json_str(o, kNsaField));
    if (const std::string playing = json_str(o, "playing"); !playing.empty()) {  // the title being played
        f.status = json_str(o, "online_play") == "true" ? 2 : 1;  // 2: in online play (gates open, visiting)
        f.app_id = playing;
    }
}

bool send_friend_request(const std::string& friend_code, std::string& message) {
    return api_post("/api/friends/request", "{\"friend_code\":\"" + json_escape(friend_code) + "\"}", message);
}

bool answer_friend_request(uint64_t pid, bool accept, std::string& message) {
    std::string code;
    for (const Friend& f : friend_lists_cached().incoming)
        if (f.pid == pid) code = f.friend_code;
    if (code.empty()) return message = "That request is no longer there.", false;
    return api_post(accept ? "/api/friends/accept" : "/api/friends/remove",
                    "{\"friend_code\":\"" + json_escape(code) + "\"}", message);
}

namespace {

// The keys the server announces at GET /api/tls-pins, so a replaced game-server certificate needs no new build.
// Asked when a key is refused, at most once a minute; only over HTTPS, where the website's own certificate vouches
// for the answer (plain HTTP would let anyone on the path name their own key).
std::mutex g_pins_mu;  // held while asking, so a handshake waits for the answer another one asked for
std::vector<std::string> g_fetched_pins;
uint64_t g_pins_asked = 0;

bool fetched_pinned(const std::string& key) {
    std::lock_guard lk(g_pins_mu);
    const auto known = [&] {
        for (const std::string& pin : g_fetched_pins)
            if (key == pin) return true;
        return false;
    };
    if (known() || now_unix() - g_pins_asked < 60) return known();
    g_pins_asked = now_unix();
    const std::string base = api();
    if (base.rfind("https://", 0) != 0) return false;
    const auto r = http_request("GET", base + "/api/tls-pins", {}, "", "", 15);
    if (r.status != 200) {
        log("rustendo: could not fetch the game servers' keys (%s)", error_text(r).c_str());
        return false;
    }
    // {"pins": ["<base64>", ...]}: base64 has no quotes or escapes.
    const std::string arr = json_member(r.body, "pins");
    g_fetched_pins.clear();
    for (size_t i = arr.find('"'); i != std::string::npos; i = arr.find('"', i)) {
        const size_t e = arr.find('"', i + 1);
        if (e == std::string::npos) break;
        g_fetched_pins.push_back(arr.substr(i + 1, e - i - 1));
        i = e + 1;
    }
    return known();
}

}  // namespace

bool pinned(const std::string& key) {
    if (!custom())
        for (const char* pin : kLivePins)
            if (key == pin) return true;
    return fetched_pinned(key);
}

// ---- Island Backups ---------------------------------------------------------------------------------------------

namespace {

// A save is 10-40 MB: far longer than the 45 s an API call gets.
constexpr int kCloudSaveSeconds = 600;

HttpResponse cloud_request(const std::string& method, const std::string& path, const std::string& body,
                           const std::map<std::string, std::string>& extra, std::string& error) {
    if (!active() || account().access_token.empty()) {
        error = "not signed in to Rustendo";
        return {};
    }
    auto r = api_request(method, path, body, body.empty() ? "" : "application/octet-stream", extra, kCloudSaveSeconds);
    const bool ok = r.status >= 200 && r.status < 300;
    if (!ok) error = refusal(r, "the Island Backup");
    if (ok || r.status != 404) {  // 404: no backup stored yet, not a problem
        std::lock_guard lk(g_mu);
        g_cloud_error = ok ? std::string() : error;
    }
    return r;
}

}  // namespace

std::string cloud_error() {
    std::lock_guard lk(g_mu);
    return g_cloud_error;
}

bool cloud_save_put(uint64_t title_id, const std::string& bytes, const std::string& info, std::string& error) {
    if (bytes.empty()) return error = "empty save", false;
    const auto r = cloud_request("PUT", title_path("/api/saves/", title_id), bytes, {{"X-Save-Info", info}}, error);
    return r.status >= 200 && r.status < 300;
}

bool cloud_save_get(uint64_t title_id, std::string& bytes, std::string& error) {
    auto r = cloud_request("GET", title_path("/api/saves/", title_id), "", {}, error);
    if (r.status != 200) return false;
    bytes = std::move(r.body);
    return true;
}

// GET /api/saves: {"saves":[{application_id, size, modified, info}, ...]}.
bool cloud_save_info(uint64_t title_id, bool& found, CloudSave& out) {
    found = false;
    std::string error;
    const auto r = cloud_request("GET", "/api/saves", "", {}, error);
    if (r.status != 200) return false;
    const std::string id = title_path("", title_id);
    for (const std::string& o : json_objects(json_member(r.body, "saves"))) {
        if (json_str(o, "application_id") != id) continue;
        out.modified = json_u64(o, "modified");
        out.info = json_str(o, "info");
        found = true;
    }
    return true;
}

// ---- BCAT -------------------------------------------------------------------------------------------------------

// GET /api/bcat/<title>: {"set": "<date>", "files": [{directory, name, size, digest}, ...]}. 404: nothing delivered.
bool bcat_list(uint64_t title_id, std::vector<BcatFile>& out, std::string& error) {
    out.clear();
    if (!active()) return error = "not playing on Rustendo", false;
    const auto r = http_request("GET", api() + title_path("/api/bcat/", title_id));
    if (r.status == 404) return true;
    if (r.status != 200) return error = error_text(r), false;
    for (const std::string& o : json_objects(json_member(r.body, "files")))
        out.push_back({json_str(o, "directory"), json_str(o, "name"), json_u64(o, "size"), json_str(o, "digest")});
    return true;
}

bool bcat_get(uint64_t title_id, const std::string& directory, const std::string& name, std::string& bytes,
              std::string& error) {
    auto r = http_request("GET", api() + title_path("/api/bcat/", title_id) + "/" + directory + "/" + name);
    if (r.status != 200) return error = error_text(r), false;
    bytes = std::move(r.body);
    return true;
}

}  // namespace nx::rustendo
