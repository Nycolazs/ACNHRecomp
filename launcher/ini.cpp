// ini.h. Without SDL: tests/launcher_ini_test.cpp builds it alone.
#include "ini.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

#include "ini_file.h"
#include "ini_key.h"

namespace launcher {

namespace fs = std::filesystem;

namespace {

fs::path u8(const std::string& p) { return fs::path(reinterpret_cast<const char8_t*>(p.c_str())); }
std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

}  // namespace

void Ini::load(const std::string& path) {
    path_ = path;
    entries_.clear();
    std::string text;
    unread_ = nx::read_ini(u8(path), text) == nx::IniRead::Failed;
    parse(text);
}

void Ini::parse(const std::string& text) {
    std::istringstream f(text);
    std::string line, section;
    while (std::getline(f, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = trim(line.substr(1, line.size() - 2));
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        bool legacy = false;
        k = nx::ini_full_key(section, k, &legacy);  // as the game reads it (runtime/src/ini_key.h)
        if (legacy && get(k, "\x01") != "\x01") continue;
        set(k, v);
    }
}

bool Ini::save() {
    if (unread_) {
        std::string text;
        if (nx::read_ini(u8(path_), text) != nx::IniRead::Ok) return false;
        const auto since = std::move(entries_);
        entries_.clear();
        parse(text);
        for (const auto& [k, v] : since) set(k, v);
        unread_ = false;
    }
    std::error_code ec;
    fs::create_directories(u8(path_).parent_path(), ec);
    std::vector<std::string> sections;
    for (const auto& [k, v] : entries_) {
        std::string s = k.substr(0, k.find('.'));
        if (std::find(sections.begin(), sections.end(), s) == sections.end()) sections.push_back(s);
    }
    std::ofstream f(u8(path_ + ".tmp"), std::ios::trunc);
    if (!f) return false;
    f << "# Project Dodo settings\n";
    for (const auto& s : sections) {
        f << "\n[" << s << "]\n";
        for (const auto& [k, v] : entries_)
            if (k.compare(0, s.size() + 1, s + ".") == 0) f << k.substr(s.size() + 1) << " = " << v << "\n";
    }
    f.close();
    if (!f) return false;
    fs::rename(u8(path_ + ".tmp"), u8(path_), ec);
    return !ec;
}

std::string Ini::get(const std::string& key, const std::string& fallback) const {
    for (const auto& [k, v] : entries_)
        if (k == key) return v;
    return fallback;
}

void Ini::set(const std::string& key, const std::string& value) {
    for (auto& [k, v] : entries_)
        if (k == key) {
            v = value;
            return;
        }
    entries_.emplace_back(key, value);
}

void Ini::set_changed(const std::string& key, const std::string& value, std::string& shown) {
    if (value != shown) set(key, value), shown = value;
}

}  // namespace launcher
