// The Online page's "Server status" check on Rustendo: the server's own status page, and whether this computer
// reaches its game servers.
#include "rustendo.h"

#include "nextendo_http.h"

namespace nx::rustendo {

ServerStatus check_status() {
    ServerStatus s;
    // The status service probes each part of the server every 30 s (Rustendo's status.rs):
    // {"overall": "...", "services": [{"name": "...", "state": "operational" | "degraded" | "outage"}, ...]}.
    const auto r = nextendo::http_request("GET", api() + "/api/status", {{"Accept", "application/json"}});
    s.http = r.status;
    if (r.status == 200) {
        s.overall = nextendo::json_str(r.body, "overall");
        for (const std::string& o : nextendo::json_objects(nextendo::json_member(r.body, "services")))
            s.services.push_back({nextendo::json_str(o, "name"), nextendo::json_str(o, "state")});
    }
    // The status page sees the servers from inside; this sees them from here (a firewall, a blocked address). Any
    // HTTP answer from the island services' name means that machine is up.
    const char* host = "api.hac.lp1.acbaa.srv.nintendo.net";
    nextendo::game_server_get(host, std::string("GET / HTTP/1.1\r\nHost: ") + host + "\r\nAccept: */*\r\n\r\n", &s.game);
    return s;
}

}  // namespace nx::rustendo
