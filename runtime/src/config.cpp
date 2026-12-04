// <data root>/config.ini: see config.h.
#include "config.h"

#include <cerrno>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <sstream>

#include <nx/runtime.h>

#include "brand.h"
#include "game_clock.h"
#include "ini_file.h"
#include "ini_key.h"
#include "platform.h"

#if !defined(_WIN32)
extern char** environ;
#endif

namespace nx {

namespace {

std::mutex g_lock;
std::vector<ConfigEntry> g_entries;  // file order
std::atomic<uint64_t> g_generation{1};
bool g_loaded = false;
bool g_unread = false;  // config.ini is there but couldn't be read: g_entries only has what was set since

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

std::string path() { return plat::data_root() + "/config.ini"; }

// Adds `text`'s settings to `out`, or changes them there.
void parse(const std::string& text, std::vector<ConfigEntry>& out) {
    const auto at = [&](const std::string& key) {
        return std::find_if(out.begin(), out.end(), [&](const ConfigEntry& e) { return e.key == key; });
    };
    std::istringstream f(text);
    std::string section, line;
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
        k = ini_full_key(section, k, &legacy);  // the key bindings came back to their defaults without it
        const auto e = at(k);
        if (legacy && e != out.end()) continue;
        if (e != out.end())
            e->value = v;
        else
            out.push_back({k, v});
    }
}

ConfigEntry* find(const std::string& key) {
    for (auto& e : g_entries)
        if (e.key == key) return &e;
    return nullptr;
}

std::set<std::string> g_env_from_config;  // the variables config_apply set (under g_lock): not overrides

void set_env_default(const char* name, const std::string& value) {
    if (std::getenv(name)) return;  // set by hand or by a preset: it wins
#if defined(_WIN32)
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 0);
#endif
    g_env_from_config.insert(name);
}

void unset_env(const char* name) {
    g_env_from_config.insert(name);  // config_apply's doing: not an override either
#if defined(_WIN32)
    _putenv_s(name, "");  // an empty value removes the variable
#else
    unsetenv(name);
#endif
}

// Settings that become a runtime switch. `map` turns the setting's value into the variable's ("" = leave unset).
struct Mapping {
    const char* key;
    const char* env;
    std::string (*map)(const std::string&);
    bool restart;
};

std::string same(const std::string& v) { return v; }
std::string on_off(const std::string& v) { return v == "1" || v == "on" || v == "true" ? "1" : ""; }
std::string on_or_zero(const std::string& v) { return v.empty() ? "" : on_off(v).empty() ? "0" : "1"; }  // off says so
std::string off_is_zero(const std::string& v) { return v == "0" || v == "off" || v == "false" ? "0" : ""; }
std::string auto_empty(const std::string& v) { return v == "auto" ? "" : v; }
std::string off_empty(const std::string& v) { return v == "off" ? "" : v; }
std::string game_empty(const std::string& v) { return v == "game" ? "" : v; }

// pt-BR / vi are not console languages: pt-BR layers over European Spanish ("es") and Vietnamese layers over
// European Dutch ("nl"); the selected translation's files are layered over the RomFS (hle_fs.cpp, game.mods).
std::string game_language(const std::string& v) {
    if (v.empty() || v == "auto") return "";
    if (v == "pt-BR") return "es";
    if (v == "vi") return "nl";
    return v;
}
std::string handheld(const std::string& v) { return v == "handheld" ? "1" : "0"; }
std::string fsr(const std::string& v) { return v == "fsr" ? "1" : "0"; }
std::string fps_cap(const std::string& v) { return v == "30" ? "30" : ""; }
// "60native": the game's logic steps at 60 Hz too (games/acnh/native60.cpp, docs/NATIVE60.md).
// "60": tmouh's SpeedFix (tools/setup_60fps.sh) rescales the game for 60 updates a second; without it, 60 presents a
// second would run the game twice as fast, so "60" stays at 30 until it is installed.
bool speedfix_installed() {
    std::error_code ec;
    return std::filesystem::is_directory(std::filesystem::u8path(plat::data_root() + "/mods/speedfix60/romfs"), ec);
}
std::string speedfix(const std::string& v) { return v == "60" && speedfix_installed() ? "1" : ""; }
std::string interval(const std::string& v) { return (v == "60" && speedfix_installed()) || v == "60native" ? "1" : ""; }
std::string native60(const std::string& v) { return v == "60native" ? "1" : ""; }
// lsfg-vk is a Vulkan layer of its own. "off" says so: frame generation is on by default on Android.
std::string framegen(const std::string& v) { return v == "builtin" ? "1" : v.empty() ? "" : "0"; }
std::string ffx_framegen(const std::string& v) { return v == "fsr" ? "1" : ""; }  // nvn_temporal.cpp
// The screen's 0..100% sharpness -> FSR's RCAS attenuation in stops (0 sharpest, 2 softest).
std::string fsr_sharpness(const std::string& v) {
    if (v.empty()) return "";
    char b[16];
    std::snprintf(b, sizeof b, "%.2f", (100 - std::clamp(std::atoi(v.c_str()), 0, 100)) / 50.0);
    return b;
}

// video.aspect and video.resolution are read live (nvn_ultrawide.cpp); NX_ULTRAWIDE / NX_RENDER_HEIGHT override them.
const Mapping kMappings[] = {
    {"game.language", "NX_LANGUAGE", game_language, true},
    {"video.fullscreen", "NX_FULLSCREEN", on_off, false},
    {"video.show_fps", "NX_SHOW_FPS", on_off, false},
    {"video.window", "NX_RESOLUTION", auto_empty, true},
    {"video.mode", "NX_HANDHELD", handheld, true},
    {"video.upscaler", "NX_FSR", fsr, true},
    {"video.fsr_sharpness_pct", "NX_FSR_SHARP", fsr_sharpness, true},
    {"video.antialiasing", "NX_AA", off_empty, true},  // fxaa (nvn_present.cpp), ssaa15 / ssaa2 (nvn_ultrawide.cpp)
    {"video.temporal", "NX_TEMPORAL", off_empty, false},  // fsr / dlaa (nvn_temporal.cpp): read live
    {"video.anisotropy", "NX_ANISOTROPY", game_empty, true},  // 2 .. 16 (nvn_sampler.cpp)
    {"video.gpu", "NX_GPU", auto_empty, true},
    {"video.frame_rate", "NX_PRESENT_INTERVAL", interval, true},
    {"video.frame_rate", "NX_NATIVE60", native60, true},
    {"video.frame_rate", "NX_SPEEDFIX", speedfix, true},
    {"video.frame_cap", "NX_FPS_CAP", fps_cap, true},
    {"video.frame_gen", "NX_FRAMEGEN", framegen, true},
    {"video.frame_gen", "NX_FFX_FRAMEGEN", ffx_framegen, false},  // AMD's: read live (nvn_temporal.cpp)
    {"video.async_shaders", "NX_ASYNC_PIPELINES", on_or_zero, true},  // on by default on Android
    {"video.vsync", "NX_VSYNC", off_is_zero, true},
    {"video.vsync_pacing", "NX_VSYNC_PACING", off_is_zero, true},  // only by hand, for tests: 0, the timer (nvn_vk.cpp)
    {"video.hdr", "NX_HDR", off_empty, true},  // scrgb / hdr10 (nvn_present.cpp); the brightness keys are read live
    {"video.shader_prepare", "NX_PIPE_PREWARM", off_is_zero, true},
    {"audio.reverb", "NX_AUDIO_REVERB", off_is_zero, false},  // also read live (hle_audio.cpp)
    {"audio.surround", "NX_AUDIO_SURROUND", off_is_zero, true},  // next device open/restart; ignored on Android
    {"video.root_clocks", "NX_ROOT_CLOCKS", on_off, true},  // Android, rooted phones (perf_hint.cpp)
};

// video.preset: a named group of the settings that cost the most (measured on an M1, intro scene, GPU time per frame:
// TV mode 1080p 14.9 ms, handheld 720p 9.4 ms, TV mode at 540p 6.8 ms; the audio reverb ~1 CPU core). Choosing one on the
// settings screen writes its keys; in config.ini a preset fills only the keys the file leaves out, so a hand-set
// key still wins. "custom" (or none): nothing.
struct Preset {
    const char* name;
    std::vector<std::pair<const char*, const char*>> keys;
};
const std::vector<Preset>& presets() {
    static const std::vector<Preset> p = {
        {"quality", {{"video.mode", "docked"}, {"video.resolution", "native"}, {"video.upscaler", "linear"},
                     {"audio.reverb", "1"}}},
        {"balanced", {{"video.mode", "handheld"}, {"video.resolution", "native"}, {"video.upscaler", "fsr"},
                      {"audio.reverb", "1"}}},
        // Weak PCs (dual/quad-core CPUs, Intel UHD/Iris, old APUs, 4-6 GB): TV mode drawn at 540 rows (half of 1080)
        // and upscaled with FSR 1, no frame generation, the CPU-rendered reverb bypassed. TV mode at 540 measured
        // cheaper on the GPU than handheld mode at the same 540 rows (6.8 vs 8.2 ms; handheld's 720p native: 9.4 ms).
        {"low", {{"video.mode", "docked"}, {"video.resolution", "540"}, {"video.upscaler", "fsr"},
                 {"video.frame_gen", "off"}, {"audio.reverb", "0"}}},
    };
    return p;
}
const Preset* preset_named(const std::string& name) {
    for (const Preset& p : presets())
        if (name == p.name) return &p;
    return nullptr;
}

// "auto" (or no setting): the system's locale picks among the game's languages; Portuguese / Vietnamese get their
// fan translation when installed (the game itself has neither), else English.
std::string system_game_language() {
    // Android keeps the phone's language in the Java locale, not in LANG. Desktop builds report "" here and use the
    // variables below.
    std::string loc = plat::device_locale();
    if (loc.empty()) {
        const char* vars[] = {"LC_ALL", "LC_MESSAGES", "LANG"};
        for (const char* v : vars)
            if (const char* e = std::getenv(v); e && *e && std::string(e) != "C" && std::string(e) != "POSIX") {
                loc = e;
                break;
            }
    }
#if defined(__APPLE__)
    if (loc.empty()) loc = "en_US";
#endif
    loc = loc.substr(0, loc.find_first_of(".@"));
    std::string lang, script, region, rest = loc;
    for (int part = 0; !rest.empty(); part++) {
        size_t cut = rest.find_first_of("-_");
        std::string sub = rest.substr(0, cut);
        rest = cut == std::string::npos ? std::string() : rest.substr(cut + 1);
        for (char& c : sub) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (part == 0)
            lang = sub;
        else if (sub.size() == 4 && script.empty() && region.empty())
            script = sub;  // zh-Hans-CN
        else if ((sub.size() == 2 || sub.size() == 3) && region.empty())
            region = sub;
    }
    if (lang == "pt") {
        std::error_code ec;
        bool ptbr = std::filesystem::is_directory(std::filesystem::u8path(plat::data_root() + "/mods/ptbr/romfs"), ec);
        return ptbr ? "pt-BR" : "en-US";
    }
    if (lang == "vi") {
        std::error_code ec;
        bool vi = std::filesystem::is_directory(std::filesystem::u8path(plat::data_root() + "/mods/vi/romfs"), ec);
        return vi ? "vi" : "en-US";
    }
    if (lang == "en") return region == "us" || region.empty() ? "en-US" : "en-GB";
    if (lang == "fr") return region == "ca" ? "fr-CA" : "fr";
    if (lang == "es") return region == "es" || region.empty() ? "es" : "es-419";
    if (lang == "zh") {
        bool traditional = script == "hant" || (script != "hans" && (region == "tw" || region == "hk" || region == "mo"));
        return traditional ? "zh-TW" : "zh-CN";
    }
    for (const char* l : {"de", "it", "nl", "ru", "ja", "ko"})
        if (lang == l) return l;
    return "en-US";
}

bool has_mod_token(const std::string& csv, const char* id) {
    size_t pos = 0;
    while (pos <= csv.size()) {
        size_t comma = csv.find(',', pos);
        size_t end = (comma == std::string::npos) ? csv.size() : comma;
        while (pos < end && csv[pos] == ' ') ++pos;
        while (end > pos && csv[end - 1] == ' ') --end;
        if (csv.compare(pos, end - pos, id) == 0) return true;
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return false;
}

}  // namespace

void config_load() {
    g_generation.fetch_add(1, std::memory_order_acq_rel);
    std::lock_guard lk(g_lock);
    g_entries.clear();
    g_loaded = true;
    std::string text;
    const IniRead r = read_ini(std::filesystem::u8path(path()), text);
    g_unread = r == IniRead::Failed;
    if (g_unread) log("config: cannot read %s: the defaults are used, and it isn't replaced", path().c_str());
    if (r != IniRead::Ok) return;
    parse(text, g_entries);
    // A preset named in the file supplies the keys the file leaves out (in memory: written back only if changed).
    if (ConfigEntry* e = find("video.preset"))
        if (const Preset* p = preset_named(e->value))
            for (auto& [k, v] : p->keys)
                if (!find(k)) g_entries.push_back({k, v});
}

std::vector<std::pair<std::string, std::string>> config_preset(const std::string& name) {
    std::vector<std::pair<std::string, std::string>> out;
    if (const Preset* p = preset_named(name))
        for (auto& [k, v] : p->keys) out.push_back({k, v});
    return out;
}

namespace {

// The NX_* variables (and Mesa/Turnip's TU_*, MESA_*, FD_*) set before the game (a .bat's `set`, a script, the launcher, config.txt on Android), as the
// player sees them: whether a switch reached it shows in the log (issue #49: one that did not looked tested).
void log_environment() {
#if defined(_WIN32)
    (void)std::getenv("NX_LOG");  // the CRT makes its narrow table on demand (a wide entry point): now
    char** env = _environ;
#else
    char** env = environ;
#endif
    std::string list;
    for (char** e = env; e && *e; e++)
        if (std::strncmp(*e, "NX_", 3) == 0 || std::strncmp(*e, "TU_", 3) == 0 || std::strncmp(*e, "MESA_", 5) == 0 ||
            std::strncmp(*e, "FD_", 3) == 0) {  // Turnip's switches too (config.txt on Android): a test shows it ran
            std::string v = *e;
            if (v.size() > 120) v = v.substr(0, 117) + "...";
            list += (list.empty() ? "" : " ") + v;
        }
    log(NX_PRODUCT_NAME " %s", NX_VERSION_STRING);  // the first line: which release a log a player sends came from
    log("config: environment: %s", list.empty() ? "no NX_* variables" : list.c_str());
}

}  // namespace

void config_apply() {
    if (!g_loaded) config_load();
    log_environment();  // before set_env_default adds the settings' own
    mods_fetch();  // before the language and the frame rate look for them
    // Game language "auto": from the system, unless a language file or NX_LANGUAGE says otherwise. Only applied:
    // the entry keeps "auto", so the choice stays automatic.
    std::string game_lang = config_get("game.language", "auto");
    // On Android the phone locale wins for "auto", and an explicit choice in the settings wins too. A language.txt
    // or NX_LANGUAGE= left in the game folder by the computer that prepared it would otherwise keep the game in
    // English on a Chinese phone. Elsewhere the environment and language.txt still win, as before.
    bool language_from_phone = false;
    {
        std::error_code ec;
        bool file = std::filesystem::exists(std::filesystem::u8path(plat::data_root() + "/language.txt"), ec);
        const bool automatic = game_lang.empty() || game_lang == "auto";
#if defined(__ANDROID__)
        if (automatic && !plat::device_locale().empty()) {
            game_lang = system_game_language();
            language_from_phone = true;
            log("config: game language from the phone: %s", game_lang.c_str());
        } else if (!automatic) {
            language_from_phone = true;
        } else
#endif
            if (automatic && !file && !std::getenv("NX_LANGUAGE")) {
            game_lang = system_game_language();
            log("config: game language from the system: %s", game_lang.c_str());
        }
    }
    std::unique_lock lk(g_lock);
    for (const Mapping& m : kMappings) {
        ConfigEntry* e = find(m.key);
        std::string value = std::string(m.key) == "game.language" ? game_lang : e ? e->value : std::string();
        // No frame rate chosen: 30. 60 (the SpeedFix) is asked for in the settings: game folders get its code from
        // ACNHRecomp-Importer 1.0.6 on, and the loader keeps 30 when a folder's code lacks it.
        if (value.empty()) continue;
        std::string v = m.map(value);
        if (std::string(m.env) == "NX_HANDHELD") {
            if (v == "0") unset_env("NX_HANDHELD");
            else if (v == "1") set_env_default("NX_HANDHELD", "1");
        } else if (std::string(m.env) == "NX_FSR") {
            if (v == "0") unset_env("NX_FSR");
            else if (v == "1") set_env_default("NX_FSR", "1");
        } else if (!v.empty() && std::string(m.env) == "NX_LANGUAGE" && language_from_phone) {
#if defined(__ANDROID__)
            setenv("NX_LANGUAGE", v.c_str(), 1);  // replace the folder's NX_LANGUAGE=
            g_env_from_config.insert("NX_LANGUAGE");
#endif
        } else if (!v.empty()) {
            set_env_default(m.env, v);
        }
    }
    // Fan translations are mods: enable them with the language (game.mods can list more, comma separated).
    std::string mods;
    if (ConfigEntry* e = find("game.mods")) mods = e->value;
    if (game_lang == "pt-BR" && !has_mod_token(mods, "ptbr"))
        mods = mods.empty() ? "ptbr" : mods + ",ptbr";
    if (game_lang == "vi" && !has_mod_token(mods, "vi"))
        mods = mods.empty() ? "vi" : mods + ",vi";
    if (const char* sf = std::getenv("NX_SPEEDFIX"); sf && sf[0] == '1')  // its parameter files go with its code
        mods = mods.empty() ? "speedfix60" : mods + ",speedfix60";
    if (!mods.empty()) set_env_default("NX_MODS", mods);
    const size_t count = g_entries.size();
    lk.unlock();  // the clock reads the settings itself
    game_clock_apply_config();
    log("config: %zu settings from %s", count, path().c_str());
}

bool config_save() {
    std::lock_guard lk(g_lock);
    if (g_unread) {  // the file's settings, with what was set since on top; not read yet: it stays as it is
        std::string text;
        if (read_ini(std::filesystem::u8path(path()), text) != IniRead::Ok) return false;
        std::vector<ConfigEntry> all;
        parse(text, all);
        for (const ConfigEntry& e : g_entries) {
            const auto at = std::find_if(all.begin(), all.end(), [&](const ConfigEntry& a) { return a.key == e.key; });
            if (at != all.end()) at->value = e.value;
            else all.push_back(e);
        }
        g_entries = std::move(all), g_unread = false;
        g_generation.fetch_add(1, std::memory_order_acq_rel);  // for those that keep a setting until it changes
        log("config: %s can be read now: its settings are kept", path().c_str());
    }
    // Grouped by section, sections in first-seen order.
    std::vector<std::string> sections;
    for (const auto& e : g_entries) {
        std::string s = e.key.substr(0, e.key.find('.'));
        if (std::find(sections.begin(), sections.end(), s) == sections.end()) sections.push_back(s);
    }
    std::string tmp = path() + ".tmp";
    FILE* f = plat::fopen_utf8(tmp, "wb");
    if (!f) {  // logged once per reason: settings that "don't stay" (a folder that can't be written) show up in nx.log
        static int logged = 0;
        if (logged != errno) logged = errno, log("config: cannot write %s (%s): settings are not saved", tmp.c_str(), std::strerror(errno));
        return false;
    }
    std::fprintf(f, "# Project Dodo settings (edited by the settings screen; F1 or Minus+Plus in game)\n");
    for (const auto& s : sections) {
        std::fprintf(f, "\n[%s]\n", s.c_str());
        for (const auto& e : g_entries)
            if (e.key.compare(0, s.size() + 1, s + ".") == 0)
                std::fprintf(f, "%s = %s\n", e.key.substr(s.size() + 1).c_str(), e.value.c_str());
    }
    // A full disk can show in an earlier write only, and not in fclose.
    bool ok = std::fflush(f) == 0 && !std::ferror(f);
    ok = std::fclose(f) == 0 && ok;
    if (!ok) {
        std::error_code ec;
        std::filesystem::remove(std::filesystem::u8path(tmp), ec);
        static bool logged_write = false;
        if (!logged_write) logged_write = true, log("config: cannot write all of %s: settings are not saved", tmp.c_str());
    }
    if (ok) {  // std::filesystem::rename replaces the old file on Windows too (std::rename fails there if it exists)
        std::error_code ec;
        std::filesystem::rename(std::filesystem::u8path(tmp), std::filesystem::u8path(path()), ec);
        ok = !ec;
        static int logged_rename = 0;  // once per reason: the faster clock saves every 10 s
        if (ec && logged_rename != ec.value())
            logged_rename = ec.value(), log("config: cannot replace %s (%s): settings are not saved", path().c_str(), ec.message().c_str());
    }
    return ok;
}

std::string config_get(const std::string& key, const std::string& fallback) {
    if (!g_loaded) config_load();
    std::lock_guard lk(g_lock);
    ConfigEntry* e = find(key);
    return e ? e->value : fallback;
}

int config_get_int(const std::string& key, int fallback) {
    std::string v = config_get(key);
    return v.empty() ? fallback : std::atoi(v.c_str());
}

int64_t config_get_int64(const std::string& key, int64_t fallback) {
    std::string v = config_get(key);
    return v.empty() ? fallback : std::strtoll(v.c_str(), nullptr, 10);
}

float config_get_float(const std::string& key, float fallback) {
    std::string v = config_get(key);
    return v.empty() ? fallback : float(std::atof(v.c_str()));
}

bool config_get_bool(const std::string& key, bool fallback) {
    std::string v = config_get(key);
    if (v.empty()) return fallback;
    return v == "1" || v == "on" || v == "true" || v == "yes";
}

uint64_t config_generation() { return g_generation.load(std::memory_order_acquire); }

const char* config_env_override(const char* name) {
    const char* e = std::getenv(name);
    if (!e || !*e) return nullptr;
    std::lock_guard lk(g_lock);
    return g_env_from_config.count(name) ? nullptr : e;
}

bool config_show_fps() {
    static std::atomic<uint64_t> s_last_gen{0};
    static std::atomic<bool> s_cached{false};
    uint64_t gen = config_generation();
    if (s_last_gen.load(std::memory_order_relaxed) != gen) {
        bool val = false;
        std::string v = config_get("video.show_fps");
        if (!v.empty()) {
            val = (v == "1" || v == "on" || v == "true" || v == "yes");
        } else {
            const char* env = std::getenv("NX_SHOW_FPS");
            val = env && (std::string(env) == "1" || std::string(env) == "true" || std::string(env) == "on");
        }
        s_cached.store(val, std::memory_order_relaxed);
        s_last_gen.store(gen, std::memory_order_relaxed);
    }
    return s_cached.load(std::memory_order_relaxed);
}

bool config_is_handheld() {
    if (const char* e = std::getenv("NX_HANDHELD")) {
        return *e != '\0' && *e != '0' && std::string(e) != "false" && std::string(e) != "off";
    }
    std::string m = config_get("video.mode");
    return m == "handheld";
}

void config_set(const std::string& key, const std::string& value) {
    // The generation goes up once the value is in (below): a reader that sees the new one reads the new value.
    struct Bump {
        ~Bump() { g_generation.fetch_add(1, std::memory_order_acq_rel); }
    } bump;
    std::lock_guard lk(g_lock);
    if (ConfigEntry* e = find(key))
        e->value = value;
    else
        g_entries.push_back({key, value});
}

std::vector<ConfigEntry> config_all() {
    std::lock_guard lk(g_lock);
    return g_entries;
}

bool config_needs_restart(const std::string& key) {
    for (const Mapping& m : kMappings)
        if (key == m.key) return m.restart;
    return key == "game.mods" || key == "video.gpu_driver" || key == "controls.glyphs" || key == "input.layout" || key == "video.preset";  // icons: read at boot
}

}  // namespace nx
