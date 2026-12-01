// config.ini (runtime/src/config.cpp): saving never loses the settings that were in the file, also when it couldn't be
// read, when the disk is full, or with long lines.
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>

#include "config.h"
#include "ini_file.h"
#include "platform.h"

namespace fs = std::filesystem;

static std::string g_root;
namespace nx {
void log(const char* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    std::vprintf(fmt, a);
    va_end(a);
    std::printf("\n");
}
void game_clock_apply_config() {}
void mods_fetch() {}
namespace plat {
std::string data_root() { return g_root; }
std::string device_locale() { return ""; }
FILE* fopen_utf8(const std::string& path, const char* mode) { return std::fopen(path.c_str(), mode); }
}  // namespace plat
}  // namespace nx

static int failures = 0;
#define CHECK(c) ((c) ? void() : void((std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), failures++)))

static std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}
static void put(const fs::path& p, const std::string& data) { std::ofstream(p, std::ios::binary | std::ios::trunc) << data; }
static bool has(const fs::path& p, const std::string& part) { return read(p).find(part) != std::string::npos; }

int main() {
    const fs::path dir = fs::temp_directory_path() / ("nx_config_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    g_root = dir.string();
    const fs::path ini = dir / "config.ini", tmp = dir / "config.ini.tmp";
    using namespace nx;

    // read_ini: there, empty, missing, or there but no file that can be read.
    std::string text = "old";
    CHECK(read_ini(ini, text) == IniRead::Missing && text.empty());
    CHECK(read_ini(dir / "none" / "config.ini", text) == IniRead::Missing);
    put(ini, "");
    CHECK(read_ini(ini, text) == IniRead::Ok && text.empty());
    put(ini, std::string("a\0b\r\n", 5));
    CHECK(read_ini(ini, text) == IniRead::Ok && text == std::string("a\0b\r\n", 5));
    text = "old";
    CHECK(read_ini(dir, text) == IniRead::Failed && text.empty());

    // No file: the settings are saved.
    fs::remove(ini);
    config_load();
    config_set("audio.volume", "70");
    CHECK(config_save() && has(ini, "[audio]\nvolume = 70\n") && !fs::exists(tmp));

    // Every setting stays, with lines of any length and either line end.
    const std::string name(5000, 'n');
    put(ini, "# comment\r\n[game]\r\nmods = " + name + "\r\nlanguage=en\r\n\r\n[other]\nx = y = z\n; no\nno value\n[audio]\nvolume = 40");
    config_load();
    CHECK(config_get("game.mods") == name && config_get("other.x") == "y = z" && config_get("audio.volume") == "40");
    config_set("input.rumble", "0");
    CHECK(config_save());
    config_load();
    CHECK(config_get("game.mods") == name && config_get("game.language") == "en" && config_get("other.x") == "y = z");
    CHECK(config_get("audio.volume") == "40" && config_get("input.rumble") == "0");

    // There but not readable: nothing is replaced. Once it can be read, its settings are kept, with what was set since.
    fs::remove(ini);
    fs::create_directories(ini / "x");
    config_load();
    CHECK(config_get("audio.volume", "100") == "100");
    config_set("input.rumble", "1");
    config_set("video.fullscreen", "1");
    CHECK(!config_save() && !config_save() && fs::is_directory(ini / "x") && !fs::exists(tmp));
    fs::remove_all(ini);
    CHECK(!config_save() && !fs::exists(ini));  // gone, not read: it may come back (a card that was taken out)
    put(ini, "[audio]\nvolume = 40\n[input]\nrumble = 0\ndeadzone = 12\n");
    CHECK(config_save() && config_save());
    CHECK(has(ini, "volume = 40\n") && has(ini, "deadzone = 12\n") && has(ini, "rumble = 1\n") && !has(ini, "rumble = 0"));
    CHECK(has(ini, "fullscreen = 1\n") && config_get("audio.volume") == "40" && config_get("input.rumble") == "1");
    config_set("audio.volume", "50");
    CHECK(config_save() && has(ini, "volume = 50\n") && has(ini, "deadzone = 12\n"));

#if defined(__linux__)
    // A full disk: the file before stays whole, whether it shows in the last write or in an earlier one.
    for (size_t length : {10, 100000}) {
        const std::string before = read(ini);
        std::error_code ec;
        fs::create_symlink("/dev/full", tmp, ec);
        if (ec) break;
        config_set("game.mods", std::string(length, 'm'));
        CHECK(!config_save() && read(ini) == before && !fs::is_symlink(fs::symlink_status(tmp)));
        CHECK(config_save() && has(ini, std::string(length, 'm')) && has(ini, "deadzone = 12\n"));
    }
#endif

    fs::remove_all(dir);
    std::printf(failures ? "%d failures\n" : "config: ok\n", failures);
    return failures != 0;
}
