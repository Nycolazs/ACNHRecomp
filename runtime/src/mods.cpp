// modkit's host in this runtime (mods.h): guest memory is host memory, guest functions run on the calling thread.
#include "mods.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nx/runtime.h>

#include "config.h"
#include "platform.h"
#include "ui/ui.h"

namespace nx {

namespace {

mk_state* g_mods = nullptr;
std::vector<std::pair<uint64_t, uint64_t>> g_allocs;  // address, size: memory vm_query does not know
std::thread::id g_load_thread;
constexpr char kCallbackName[] = "mod callback ";
thread_local std::exception_ptr g_guest_exception;  // a guest longjmp out of a mod's call: it goes on once Lua is done

std::string g_last_log;

void host_log(void*, const char* text) {
    g_last_log = text;
    log("mods: %s", text);
}

void* host_map(void*, uint64_t address, uint64_t size, int write) {
    const VmInfo info = vm_query(address);
    const uint64_t left = info.addr + info.size - address;
    const uint32_t wanted = write ? 3 : 1;  // 1 read, 2 write
    if (info.state != kMemFree && (info.perm & wanted) == wanted && size <= left) return reinterpret_cast<void*>(address);

    for (const auto& [at, bytes] : g_allocs)
        if (address - at < bytes && size <= bytes - (address - at)) return reinterpret_cast<void*>(address);
    return nullptr;
}

uint64_t host_alloc(void*, uint64_t size) {
    const uint64_t address = kernel_alloc(size);
    g_allocs.emplace_back(address, size);
    return address;
}

void set_args(CPU& c, const mk_regs& r) {
    std::memcpy(c.x, r.x, sizeof r.x);
    for (int k = 0; k < 8; k++) c.v[k].u64[0] = r.v[k];
}

void get_regs(const CPU& c, mk_regs* r) {
    std::memcpy(r->x, c.x, sizeof r->x);
    for (int k = 0; k < 8; k++) r->v[k] = c.v[k].u64[0];
}

int host_call(void*, uint64_t address, mk_regs* regs) {
    const LoadedModule* m = module_at(address);
    if (g_guest_exception || !m || (address & 3)) return 0;

    CPU& c = current_cpu();
    const CPU saved = c;
    set_args(c, *regs);
    try {
        call(c, address);
        get_regs(c, regs);
    } catch (...) {
        g_guest_exception = std::current_exception();
    }
    // As nvn::guest_call: the hooked instruction goes on with its registers
    std::memcpy(c.x, saved.x, sizeof c.x);
    std::memcpy(c.v, saved.v, sizeof c.v);
    c.nf = saved.nf, c.zf = saved.zf, c.cf = saved.cf, c.vf = saved.vf;
    return !g_guest_exception;
}

void rethrow() {
    if (g_guest_exception) std::rethrow_exception(std::exchange(g_guest_exception, nullptr));
}

struct Call {
    CPU& c;
    uint64_t address;
    Fn fn;  // null: a callback
    uint64_t x8, lr, sp;
};

void run_original(void* user, mk_regs* regs) {
    auto& call = *static_cast<Call*>(user);
    if (g_guest_exception) return;

    if (!call.fn) {
        call.c.x[0] = 0, call.c.v[0] = {};
        get_regs(call.c, regs);
        return;
    }

    set_args(call.c, *regs);
    call.c.x[8] = call.x8, call.c.x[30] = call.lr, call.c.x[31] = call.sp;
    try {
        call_past_detour(call.c, call.address, call.fn);
    } catch (...) {
        g_guest_exception = std::current_exception();
    }
    get_regs(call.c, regs);
}

void run_mods(CPU& c, int slot, uint64_t address, Fn fn) {
    Call call{c, address, fn, c.x[8], c.x[30], c.x[31]};
    mk_regs regs;
    get_regs(c, &regs);
    const int changed = mk_on_hook(g_mods, slot, &regs, run_original, &call);
    rethrow();
    if (changed & 1) c.x[0] = regs.x[0];
    for (int k = 0; k < (changed & 4 ? 3 : changed & 2 ? 1 : 0); k++) c.v[k] = {}, c.v[k].u64[0] = regs.v[k];
}

void on_hook(CPU& c, uint64_t address, Fn original, int slot) { run_mods(c, slot, address, original); }

void on_callback(CPU& c) { run_mods(c, std::atoi(hle_current_name() + sizeof kCallbackName - 1), 0, nullptr); }

int host_hook(void*, uint64_t address, int slot) { return set_detour(address, on_hook, slot); }

uint64_t host_callback(void*, int slot) {
    return hle_address_or((kCallbackName + std::to_string(slot)).c_str(), on_callback);
}

// In config.ini's [mod:<mod>], which a dot would end (ini_key.h); the settings screen writes the file
std::string setting_key(const std::string& key) {
    const size_t id = key.rfind('.');
    std::string mod = key.substr(0, id);
    std::replace(mod.begin(), mod.end(), '.', '_');
    return "mod:" + mod + key.substr(id);
}

int host_load_setting(void*, const char* key, char* text, size_t size) {
    const std::string value = config_get(setting_key(key));
    std::snprintf(text, size, "%s", value.c_str());
    return !value.empty();
}

void host_save_setting(void*, const char* key, const char* text) { config_set(setting_key(key), text); }

// game.data: user/mod_data/<mod>.json, beside the island's save (user/device_save)
std::filesystem::path data_file(const char* mod) {
    return std::filesystem::u8path(plat::data_root() + "/user/mod_data/" + mod + ".json");
}

size_t host_load_data(void*, const char* mod, char* text, size_t size) {
    std::ifstream file(data_file(mod), std::ios::binary);
    const std::string all{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (size) std::memcpy(text, all.data(), std::min(size, all.size()));
    return all.size();
}

// Whole or not at all: a new file, then in the old one's place
void host_save_data(void*, const char* mod, const char* text, size_t size) {
    const auto path = data_file(mod);
    auto part = path;
    part += ".part";
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    {
        std::ofstream file(part, std::ios::binary | std::ios::trunc);
        file.write(text, std::streamsize(size));
        if (!file.flush()) {
            log("mods: %s's game.data was not saved", mod);
            return;
        }
    }
    std::filesystem::rename(part, path, ec);
    if (ec) log("mods: %s's game.data was not saved: %s", mod, ec.message().c_str());
}

std::string field(std::string text) {
    for (char& c : text)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return '\t' + text;
}

std::string field(double value) {
    char text[32];
    std::snprintf(text, sizeof text, "\t%.10g", value);
    return text;
}

// What the launcher's Mods window shows of a mod, which only running it tells (mod_manager.cpp read_luau)
void write_loaded(const std::string& folder, const std::string& mod, bool good) {
    std::ofstream file(std::filesystem::u8path(folder + "/.modkit"), std::ios::binary | std::ios::trunc);
    if (!good) file << "failed" << field(g_last_log) << '\n';
    for (size_t k = 0; k < mods_setting_count(); k++) {
        const mk_setting s = mods_setting(k);
        if (mod != s.mod) continue;
        constexpr const char* kinds[] = {"heading", "toggle", "number", "choice"};
        file << kinds[s.kind] << field(s.id) << field(s.name) << field(s.info);
        if (s.kind == MK_CHOICE) file << field(s.options[size_t(s.initial)]);
        else file << field(s.initial);
        if (s.kind == MK_NUMBER) file << field(s.min) << field(s.max) << field(s.step);
        for (size_t o = 0; o < s.option_count; o++) file << field(s.options[o]);
        file << '\n';
    }
}

std::string g_dir;
std::vector<std::string> g_names;
std::mutex g_changed_lock;
std::set<std::string> g_changed;  // mods whose files did, with mods.reload

bool load_mod(const std::string& name) {
    const bool good = mk_load(g_mods, name.c_str());
    if (good) log("mods: %s loaded", name.c_str());
    rethrow();
    write_loaded(g_dir + "/" + name, name, good);
    return good;
}

// What changes when one of its .luau files does
std::string files_of(const std::string& mod) {
    std::set<std::string> files;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(std::filesystem::u8path(g_dir + "/" + mod), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code gone;
        if (it->path().extension() != ".luau") continue;
        const auto time = it->last_write_time(gone).time_since_epoch().count();
        const auto name = it->path().u8string();
        files.insert(std::string(name.begin(), name.end()) + " " + std::to_string(time) + " " + std::to_string(it->file_size(gone)));
    }
    std::string all;
    for (const std::string& file : files) all += file + "\n";
    return all;
}

void watch_files() {
    std::map<std::string, std::string> loaded, last;
    for (const std::string& name : g_names) loaded[name] = last[name] = files_of(name);
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        if (!config_get_bool("mods.reload", false)) continue;
        for (const std::string& name : g_names) {
            std::string files = files_of(name);
            // Once they are the same twice: an editor may write several, or one in parts
            if (files == last[name] && files != loaded[name]) {
                loaded[name] = files;
                std::lock_guard lock(g_changed_lock);
                g_changed.insert(name);
            }
            last[name] = std::move(files);
        }
    }
}

void reload_changed() {
    std::set<std::string> changed;
    {
        std::lock_guard lock(g_changed_lock);
        changed.swap(g_changed);
    }
    for (const std::string& name : changed) ui::ui_notice(load_mod(name) ? name + " loaded again" : g_last_log.substr(0, g_last_log.find('\n')));
}

}  // namespace

void mods_load(const char* version, uint64_t base, const mk_lib* libs, size_t lib_count) {
    g_dir = plat::data_root() + "/mods";
    const char* e = std::getenv("NX_MODS");
    const std::string list = e ? e : "";
    for (size_t at = 0; at < list.size();) {
        const size_t end = std::min(list.find(',', at), list.size());
        std::string name = list.substr(at, end - at);
        at = end + 1;
        while (name.ends_with(' ')) name.pop_back();
        while (name.starts_with(' ')) name.erase(0, 1);
        std::error_code ec;
        const bool good = !name.empty() && name.find("..") == name.npos;
        if (good && std::filesystem::exists(std::filesystem::u8path(g_dir + "/" + name + "/main.luau"), ec)) g_names.push_back(name);
    }
    if (g_names.empty()) return;

    mk_host host{};
    host.version = version;
    host.base = base;
    host.mods_dir = g_dir.c_str();
    host.libs = libs;
    host.lib_count = lib_count;
    host.log = host_log;
    host.map = host_map;
    host.call = host_call;
    host.alloc = host_alloc;
    host.hook = host_hook;
    host.callback = host_callback;
    host.load_setting = host_load_setting;
    host.save_setting = host_save_setting;
    host.load_data = host_load_data;
    host.save_data = host_save_data;
    g_load_thread = std::this_thread::get_id();
    g_mods = mk_create(&host);
    for (const std::string& name : g_names) load_mod(name);
    std::thread(watch_files).detach();
}

void mods_frame() {
    if (!g_mods) return;

    static uint64_t last = UINT64_MAX;
    if (std::this_thread::get_id() != g_load_thread || std::exchange(last, g_frame.load()) == g_frame) return;

    reload_changed();
    mk_frame(g_mods);
    rethrow();
}

void mods_save() {
    if (g_mods) mk_save(g_mods);
}

bool mods_have_ui() { return g_mods && mk_has_ui(g_mods); }

void mods_draw_ui(const mk_ui& ui) { mk_draw_ui(g_mods, &ui); }

size_t mods_times(mk_time* times, size_t room) { return g_mods ? mk_times(g_mods, times, room) : 0; }

bool mods_loaded() { return g_mods; }

size_t mods_setting_count() { return g_mods ? mk_setting_count(g_mods) : 0; }

mk_setting mods_setting(size_t index) { return mk_get_setting(g_mods, index); }

void mods_set_setting(size_t index, double value) { mk_set_setting(g_mods, index, value); }

}  // namespace nx
