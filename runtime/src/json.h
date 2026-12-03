// JSON, read: a value as it is written (a number is its text).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace nx::json {

struct JsonMember;

struct Json {
    enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
    std::string str;
    std::vector<Json> arr;
    // Not std::pair<std::string, Json>: libstdc++ wants a pair's types complete, and Json is not yet.
    std::vector<JsonMember> obj;
    const Json* get(const char* key) const;
};

struct JsonMember {
    std::string first;
    Json second;
};

inline const Json* Json::get(const char* key) const {
    for (auto& [k, v] : obj)
        if (k == key) return &v;
    return nullptr;
}

inline void put_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += char(cp);
    } else if (cp < 0x800) {
        out += char(0xC0 | cp >> 6), out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += char(0xE0 | cp >> 12), out += char(0x80 | (cp >> 6 & 0x3F)), out += char(0x80 | (cp & 0x3F));
    } else {
        out += char(0xF0 | cp >> 18), out += char(0x80 | (cp >> 12 & 0x3F)), out += char(0x80 | (cp >> 6 & 0x3F)),
            out += char(0x80 | (cp & 0x3F));
    }
}

struct Parser {
    const std::string& s;
    size_t i = 0;
    std::string error;

    bool fail(const char* what) {
        if (error.empty()) {
            size_t line = 1 + size_t(std::count(s.begin(), s.begin() + std::min(i, s.size()), '\n'));
            error = std::string(what) + " at line " + std::to_string(line);
        }
        return false;
    }
    void ws() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
    }
    bool hex4(uint32_t& v) {
        if (i + 4 > s.size()) return fail("a short \\u escape");
        v = 0;
        for (int k = 0; k < 4; k++) {
            char c = s[i++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f') v |= uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= uint32_t(c - 'A' + 10);
            else return fail("a bad \\u escape");
        }
        return true;
    }
    bool string(std::string& out) {
        i++;  // the opening quote
        for (;;) {
            if (i >= s.size()) return fail("an unterminated string");
            char c = s[i++];
            if (c == '"') return true;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (i >= s.size()) return fail("an unterminated string");
            switch (char e = s[i++]) {
                case '"': case '\\': case '/': out += e; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    uint32_t cp;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800 && cp < 0xDC00 && s.compare(i, 2, "\\u") == 0) {
                        uint32_t lo;
                        i += 2;
                        if (!hex4(lo)) return false;
                        if (lo >= 0xDC00 && lo < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        else return fail("a lone surrogate");
                    }
                    put_utf8(out, cp);
                    break;
                }
                default: return fail("an unknown escape");
            }
        }
    }
    bool value(Json& v, int depth = 0) {
        if (depth > 64) return fail("nesting too deep");
        ws();
        if (i >= s.size()) return fail("a missing value");
        char c = s[i];
        if (c == '"') {
            v.kind = Json::String;
            return string(v.str);
        }
        if (c == '[') {
            v.kind = Json::Array;
            i++;
            ws();
            if (i < s.size() && s[i] == ']') return ++i, true;
            for (;;) {
                v.arr.emplace_back();
                if (!value(v.arr.back(), depth + 1)) return false;
                ws();
                if (i < s.size() && s[i] == ',') { i++; continue; }
                if (i < s.size() && s[i] == ']') return ++i, true;
                return fail("expected , or ]");
            }
        }
        if (c == '{') {
            v.kind = Json::Object;
            i++;
            ws();
            if (i < s.size() && s[i] == '}') return ++i, true;
            for (;;) {
                ws();
                if (i >= s.size() || s[i] != '"') return fail("expected a key");
                v.obj.emplace_back();
                if (!string(v.obj.back().first)) return false;
                ws();
                if (i >= s.size() || s[i] != ':') return fail("expected :");
                i++;
                if (!value(v.obj.back().second, depth + 1)) return false;
                ws();
                if (i < s.size() && s[i] == ',') { i++; continue; }
                if (i < s.size() && s[i] == '}') return ++i, true;
                return fail("expected , or }");
            }
        }
        for (const char* lit : {"true", "false", "null"})
            if (s.compare(i, std::strlen(lit), lit) == 0) {
                v.kind = lit[0] == 'n' ? Json::Null : Json::Bool;
                v.str = lit;
                i += std::strlen(lit);
                return true;
            }
        size_t start = i;
        while (i < s.size() && std::strchr("+-0123456789.eE", s[i])) i++;
        if (i == start) return fail("an unexpected character");
        v.kind = Json::Number;
        v.str = s.substr(start, i - start);  // its text: 30 is an integer, 30.0 and 3e1 floats (serde_json's rule)
        return true;
    }
};

}  // namespace nx::json
