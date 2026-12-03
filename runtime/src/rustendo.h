// Rustendo: a self-hostable server for ACNH's online play, chosen as online.mode = rustendo (an alternative to
// Nextendo). It speaks a variant of Nextendo's account API, so sign-in, friends and presence run through nextendo.cpp,
// which asks this file wherever Rustendo differs: its addresses, OAuth paths and scopes, account file, game token,
// friend fields and TLS key. Island Backups (hle_olsc.cpp) and the BCAT delivery cache (hle_bcat.cpp) are Rustendo's
// alone and live here.
//
// The live server: website https://rustendo.network (browser sign-in, API), game servers 188.40.72.254, second NAT
// check 188.40.72.239. With
// online.rustendo.custom = 1 another server: website online.rustendo_api, game servers online.rustendo.server.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nextendo.h"

namespace nx::rustendo {

bool active();  // online.mode = rustendo (or env RUSTENDO_API)
bool custom();  // a custom server instead of the live one: online.rustendo.custom, or env RUSTENDO_API
void set_api_override(const std::string& base);  // launcher: its game ini's online.rustendo_api
void set_custom_override(bool custom);           // launcher: its game ini's online.rustendo.custom

std::string api();        // the website: https://rustendo.network, or the custom one (default http://127.0.0.1:8090)
std::string server_ip();  // where the Nintendo names go (RUSTENDO_SERVER_IP / online.rustendo.server)
std::string nat_ip();     // second NAT-check address (RUSTENDO_NAT_IP / online.rustendo.nat)
std::string client_id();  // the live server's registered app id; any name on a custom server
// Its own sign-in file under the data root, apart from Nextendo's and the live server's apart from a custom one's,
// so switching never sends one server's tokens to another.
const char* account_file();

// Where its account API differs from Nextendo's.
constexpr const char* kAuthorizePath = "/oauth/authorize";
constexpr const char* kTokenPath = "/oauth/token";
constexpr const char* kUserInfoPath = "/api/me";
// It refuses a scope its app registration lacks: the id_token needs `game`, Island Backups `saves`.
constexpr const char* kScope = "identity friends presence game saves";
constexpr const char* kNsaField = "baas_id";  // GET /api/me and friend entries
constexpr const char* kIncomingField = "incoming", * kOutgoingField = "outgoing";  // GET /api/friends
constexpr const char* kTlsPinsKey = "online.rustendo.tls_pins";  // config: a custom server's keys

// GET /api/game/id-token: the game's id_token, signed by the server, kept in a.nex_token (baas_id_token hands it to
// the game as is). False with error set when refused.
bool fetch_id_token(nextendo::Account& a, std::string& error);
// A friend entry's Rustendo fields: baas_id, and "playing"/"online_play" in place of Nextendo's presence object.
void read_friend(const std::string& obj, nextendo::Friend& f);
bool send_friend_request(const std::string& friend_code, std::string& message);
bool answer_friend_request(uint64_t pid, bool accept, std::string& message);  // by friend code, from the request list
// A game-server key (sha256 of the public key, base64) the server vouches for: the live server's built-in one, else
// one its website announces at GET /api/tls-pins over HTTPS (asked when a key is refused: blocking HTTP).
bool pinned(const std::string& key);

// ---- Island Backups (runtime only) -----------------------------------------------------------------------------

// /api/saves: one archive per title for the signed-in account, with a short info text the client chooses. Blocking
// HTTP: call from a worker thread. False (error says why) when not signed in, or the server did not take it / has none.
bool cloud_save_put(uint64_t title_id, const std::string& bytes, const std::string& info, std::string& error);
bool cloud_save_get(uint64_t title_id, std::string& bytes, std::string& error);
struct CloudSave {
    uint64_t modified = 0;  // posix time the server stored it
    std::string info;
};
// found: false when the account has no save for this title. Returns false when the server could not be asked.
bool cloud_save_info(uint64_t title_id, bool& found, CloudSave& out);
// The last Island Backup request's refusal as a coded line (RUS-201: Discord not linked...), "" after a success.
std::string cloud_error();

// ---- Server status (runtime only, rustendo_status.cpp) ----------------------------------------------------------

struct ServerStatus {
    struct Service {
        std::string name, state;  // state: operational, degraded or outage
    };
    int http = 0;          // GET /api/status: 0 without an answer
    std::string overall;   // the worst service's state
    std::vector<Service> services;
    int game = 0;          // the game servers from this computer: any HTTP status = up
};
ServerStatus check_status();  // blocking HTTP: call from a worker thread

// ---- BCAT (runtime only) ---------------------------------------------------------------------------------------

// /api/bcat: the delivery cache files the server delivers today (no sign-in needed). Blocking HTTP.
struct BcatFile {
    std::string directory, name;
    uint64_t size = 0;
    std::string digest;  // 32 hex digits
};
// out empty when the server delivers nothing for the title. False (error says why) when it could not be asked.
bool bcat_list(uint64_t title_id, std::vector<BcatFile>& out, std::string& error);
bool bcat_get(uint64_t title_id, const std::string& directory, const std::string& name, std::string& bytes,
              std::string& error);

}  // namespace nx::rustendo
