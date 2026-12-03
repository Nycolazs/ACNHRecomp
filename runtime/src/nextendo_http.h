// Minimal HTTPS helper for Nextendo API / OAuth: a curl subprocess (as the launcher's update check), and on Android,
// which has no curl, HttpURLConnection (platform_android.cpp).
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace nx::nextendo {

struct HttpResponse {
    int status = 0;
    std::string body;
    std::string error;
};

// GET or POST. headers: name -> value. body empty => GET.
HttpResponse http_request(const std::string& method, const std::string& url,
                          const std::map<std::string, std::string>& headers = {},
                          const std::string& body = "", const std::string& content_type = "",
                          int max_seconds = 45);

// ---- nextendo.cpp's helpers, shared with rustendo.cpp ---------------------------------------------------------

std::string trim(const std::string& s);
std::string env_or(const char* name, const std::string& fallback);
std::string json_escape(const std::string& v);
std::string json_member(const std::string& obj, const char* key);  // raw value at the top level, "" if absent
std::string json_str(const std::string& obj, const char* key);     // strings unquoted
uint64_t json_u64(const std::string& obj, const char* key);
std::vector<std::string> json_objects(const std::string& arr);
uint64_t parse_hex16(const std::string& v);  // 16 hex digits, else 0
uint64_t now_unix();
// An IP for env, else config key (nullptr: none), else builtin; a host name is resolved once (IPv4 first).
std::string address_of(const char* env, const char* key, const char* builtin);
// The account API with the access token: one retry when no answer came back, one refresh and retry on 401.
HttpResponse api_get(const std::string& path);
bool api_post(const std::string& path, const std::string& body, std::string& message);  // JSON; message: the server's
HttpResponse api_request(const std::string& method, const std::string& path, const std::string& body,
                         const std::string& content_type, const std::map<std::string, std::string>& extra_headers,
                         int max_seconds);

}  // namespace nx::nextendo
