// The mod loader: one Luau state, each mod in its own sandboxed thread, and the API the mods see (mem, game, ui).
#include "modkit.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "lua.h"
#include "luacode.h"
#include "lualib.h"

namespace {

using Clock = std::chrono::steady_clock;

// A mod or library as its files were once: loading it again makes another
struct Load {
    std::string name;
    size_t order;        // of what hooks the same: libraries first, then the mods as they are listed
    int modules;         // a table of what its files returned
    bool off = false;    // another took its place or it failed: nothing of it runs
    std::vector<int> unload;
    int callbacks = 0;  // hooks and the like, kMostCallbacks of them
};

struct Callback {
    Load* owner;
    int ref;
};

// Never changed: a thread may be in the middle of one
struct Chain {
    std::string signature;
    std::vector<Callback> callbacks;
};

struct Hook {
    uint64_t address;
    bool callback;  // the mod's own function, not one of the game's
    std::shared_ptr<const Chain> chain;
};

constexpr int kMostCallbacks = 1000;    // of a mod
constexpr size_t kMostWidgets = 10000;  // of a frame
constexpr int kCategories = 256;        // Luau's LUA_MEMORY_CATEGORIES

struct ModUse {
    Clock::duration spent{};  // since the last frame
    double ms = 0;            // a frame, of late
    uint64_t allocated = 0;   // guest memory
    int category = 0;         // of Lua's memory; shortcut: past 255 mods and libraries, two share a limit
};

// Set when its thread ends
struct Life {
    std::shared_ptr<std::atomic<bool>> ended = std::make_shared<std::atomic<bool>>(false);
    ~Life() { *ended = true; }
};

// Each thread of the guest runs Lua on its own stack: one can call into the game, which lets the next one run
struct Thread {
    lua_State* L = nullptr;
    std::shared_ptr<std::atomic<bool>> ended;
    ModUse* mod = nullptr;  // whose function runs
    Load* loading = nullptr;  // whose code runs for the first time
    Clock::time_point deadline, left;
    int depth = 0;
    std::vector<std::pair<uint64_t, uint64_t>> temp;  // address, size: mem.temp's, used up to temp_used of the block
    size_t temp_block = 0;
    uint64_t temp_used = 0;
};

struct Widget {
    enum Kind { Begin, End, Text, Button, Checkbox, Section, EndSection, Number, Color, Input } kind;
    std::string text, id;
    bool value = false;
    std::array<double, 4> numbers{};
    double step = 0;
    bool whole = false;
    std::string typed;
};

struct Setting {
    mk_setting_kind kind = MK_HEADING;
    const Load* owner = nullptr;
    std::string mod, id, name, info;
    double initial = 0, min = 0, max = 0, step = 0;
    std::vector<std::string> options;
    std::vector<const char*> option_names;
    std::atomic<double> value = 0;
};

// A mod's game.data as the host has it
struct Data {
    std::string text;     // as last loaded or saved
    bool broken = false;  // it could not be read: kept as it is, not saved over
};

}  // namespace

struct mk_state {
    mk_host host;
    lua_State* L = nullptr;
    std::mutex lock;  // all but the ui's; not held while the game runs
    std::map<std::thread::id, Thread> threads;
    Thread* current = nullptr;
    std::map<std::string, ModUse> uses;
    Clock::time_point since;  // when `current`'s mod started to run
    std::deque<Load> loads;
    std::map<std::string, Load*> mods;  // as they are now
    std::map<std::string, Data> data;   // their game.data, in the registry as "modkit.data:<mod>"
    std::vector<Callback> frame;
    std::deque<Hook> hooks;
    uint64_t arena = 0, arena_left = 0;
    bool refused = false;  // Lua memory, since it was last collected
    std::set<std::pair<std::string, std::string>> errors;  // a mod's, that were logged
    int add_trace = 0;

    Thread* framing = nullptr;  // that mk_frame is on
    std::set<std::string> taken;  // the clicks of this frame
    std::map<std::string, int> ids;
    bool in_window = false;
    std::string section;  // "outer/inner/"
    std::vector<Widget> building;
    std::mutex ui_lock;  // the rest
    std::vector<std::unique_ptr<Setting>> settings, old_settings;
    std::vector<Widget> shown;
    std::vector<std::pair<std::string, double>> shown_times;
    std::set<std::string> clicked, opened;
    std::map<std::string, std::array<double, 4>> edited;
    std::map<std::string, std::string> typed;
};

namespace {

mk_state* state(lua_State* L) { return static_cast<mk_state*>(lua_callbacks(L)->userdata); }

void log(mk_state* s, const std::string& text) { s->host.log(s->host.ctx, text.c_str()); }

// What API functions made by new_thread carry
Load* caller(lua_State* L) { return static_cast<Load*>(lua_tolightuserdata(L, lua_upvalueindex(1))); }

constexpr const char* kOwner = "modkit.load";  // in a mod's globals

// Whose function this is
Load* owner_of(lua_State* L, int i) {
    if (!lua_isLfunction(L, i)) return caller(L);

    lua_getfenv(L, i);
    lua_rawgetfield(L, -1, kOwner);
    auto* owner = static_cast<Load*>(lua_tolightuserdata(L, -1));
    lua_pop(L, 2);
    return owner ? owner : caller(L);
}

// ---- running Lua ------------------------------------------------------------------------------------------------

// A thread gets here from the game, or comes back from calling it; the time in the game is not the mod's
lua_State* enter(mk_state* s) {
    thread_local Life life;
    s->lock.lock();
    const auto id = std::this_thread::get_id();
    auto it = s->threads.find(id);
    if (it == s->threads.end() || it->second.ended != life.ended) {
        // One that ended (its number may be ours now) leaves its stack and its memory
        auto old = std::find_if(s->threads.begin(), s->threads.end(), [](auto& t) { return t.second.ended->load(); });
        if (it != s->threads.end()) old = it;
        if (old != s->threads.end()) {
            auto node = s->threads.extract(old);
            node.key() = id;
            it = s->threads.insert(std::move(node)).position;
            lua_resetthread(it->second.L);
        } else {
            it = s->threads.try_emplace(id).first;
            it->second.L = lua_newthread(s->L);
            lua_ref(s->L, -1);
            lua_pop(s->L, 1);
        }
        Thread& t = it->second;
        t.ended = life.ended, t.mod = nullptr, t.loading = nullptr, t.depth = 0, t.temp_block = 0, t.temp_used = 0;
    }
    s->current = &it->second;
    s->since = Clock::now();
    it->second.deadline += s->since - it->second.left;
    return it->second.L;
}

// Another mod's function runs from now on
void clock_to(mk_state* s, ModUse* mod) {
    const auto now = Clock::now();
    if (s->current->mod) s->current->mod->spent += now - s->since;
    s->current->mod = mod;
    s->since = now;
}

void leave(mk_state* s) {
    clock_to(s, s->current->mod);
    s->current->left = s->since;
    s->current = nullptr;
    s->lock.unlock();
}

ModUse* use_of(mk_state* s, const std::string& mod) {
    const auto [it, added] = s->uses.try_emplace(mod);
    if (added) it->second.category = 1 + int((s->uses.size() - 1) % (kCategories - 1));
    return &it->second;
}

// Refuses what interrupt, which can collect first, would see too late. Only a mod's own code, which runs protected
void* lua_alloc(void* user, void* p, size_t before, size_t size) {
    auto* s = static_cast<mk_state*>(user);
    if (!size) {
        std::free(p);
        return nullptr;
    }
    const ModUse* use = s->current ? s->current->mod : nullptr;
    if (use && size > before && lua_totalbytes(s->L, use->category) + (size - before) > 2 * s->host.memory) {
        s->refused = true;
        return nullptr;
    }
    return std::realloc(p, size);
}

void report(mk_state* s, const std::string& mod, const std::string& error) {
    constexpr size_t kMost = 500;
    if (s->errors.size() >= kMost || !s->errors.emplace(mod, error).second) return;  // a hook may fail each frame

    log(s, "[" + mod + "] error: " + error);
    if (s->errors.size() == kMost) log(s, "no more errors are logged");
}

// Where an error is from, after what it says; once
int add_trace(lua_State* L) {
    if (lua_type(L, 1) != LUA_TSTRING || std::strstr(lua_tostring(L, 1), "\n    ")) return 1;

    std::string text = lua_tostring(L, 1), line;
    for (std::istringstream trace(lua_debugtrace(L)); std::getline(trace, line);)
        if (!line.starts_with("[C]")) text += "\n    " + line;
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

int traced_pcall(lua_State* L, int args, int results) {
    const int at = lua_gettop(L) - args;
    lua_getref(L, state(L)->add_trace);
    lua_insert(L, at);
    const int status = lua_pcall(L, args, results, at);
    lua_remove(L, at);
    return status;
}

void interrupt(lua_State* L, int gc) {
    mk_state* s = state(L);
    if (gc >= 0 || !s->current || !s->current->depth) return;

    if (const ModUse* use = s->current->mod; use && lua_totalbytes(L, use->category) > s->host.memory) {
        lua_gc(L, LUA_GCCOLLECT, 0);
        if (lua_totalbytes(L, use->category) > s->host.memory) luaL_error(L, "more than %d MB in use", int(s->host.memory >> 20));
    }
    if (Clock::now() <= s->current->deadline) return;

    lua_checkstack(L, 4);
    luaL_error(L, "ran for too long");
}

bool run(mk_state* s, lua_State* L, int args, int results, const Load& owner) {
    Thread* thread = s->current;
    const size_t block = thread->temp_block;
    const uint64_t used = thread->temp_used;
    ModUse* const before = thread->mod;
    ModUse* const use = use_of(s, owner.name);
    clock_to(s, use);
    lua_setmemcat(L, use->category);
    if (thread->depth++ == 0) thread->deadline = s->since + std::chrono::milliseconds(s->host.timeout_ms);
    const int status = traced_pcall(L, args, results);
    thread->depth--;
    clock_to(s, before);
    lua_setmemcat(L, before ? before->category : 0);
    thread->temp_block = block, thread->temp_used = used;
    if (status == LUA_OK) return true;

    report(s, owner.name, luaL_tolstring(L, -1, nullptr));
    lua_pop(L, 2);
    if (!before && std::exchange(s->refused, false)) lua_gc(L, LUA_GCCOLLECT, 0);  // some of it may be garbage
    return false;
}

// 64-bit values: a number while it is exact, "0x..." past that
void push_u64(lua_State* L, uint64_t v) {
    if (v <= 1ull << 53) return lua_pushnumber(L, double(v));

    char text[24];
    std::snprintf(text, sizeof text, "0x%llx", static_cast<unsigned long long>(v));
    lua_pushstring(L, text);
}

void push_s64(lua_State* L, int64_t v) {
    if (v < 0 && v >= -(1ll << 53)) return lua_pushnumber(L, double(v));
    push_u64(L, uint64_t(v));
}

bool as_u64(lua_State* L, int i, uint64_t* v) {
    switch (lua_type(L, i)) {
        case LUA_TBOOLEAN: *v = uint64_t(lua_toboolean(L, i)); return true;
        case LUA_TNUMBER: {
            const double d = lua_tonumber(L, i);
            if (!(d >= -9223372036854775808.0 && d < 18446744073709551616.0)) return false;
            *v = d < 0 ? uint64_t(int64_t(d)) : uint64_t(d);
            return true;
        }
        case LUA_TSTRING: {
            const char* text = lua_tostring(L, i);
            char* end = nullptr;
            *v = std::strtoull(text, &end, 0);
            return end != text && !*end;
        }
        case LUA_TTABLE: {  // @struct's views
            lua_rawgetfield(L, i, "_address");
            const bool good = lua_type(L, -1) != LUA_TTABLE && as_u64(L, -1, v);
            lua_pop(L, 1);
            return good;
        }
        default: return false;
    }
}

uint64_t to_u64(lua_State* L, int i) {
    uint64_t v = 0;
    if (!as_u64(L, i, &v)) luaL_argerror(L, i, "64-bit integer expected");
    return v;
}

// ---- mem --------------------------------------------------------------------------------------------------------

void* map(lua_State* L, uint64_t address, uint64_t size, bool write) {
    mk_state* s = state(L);
    void* p = address + size >= address ? s->host.map(s->host.ctx, address, size, write) : nullptr;
    if (!p) luaL_error(L, "no memory to %s at 0x%llx", write ? "write" : "read", static_cast<unsigned long long>(address));
    return p;
}

constexpr const char* kTypes[] = {"u8", "s8", "u16", "s16", "u32", "s32", "u64", "s64", "f32", "f64", "bool", nullptr};
constexpr uint64_t kSizes[] = {1, 1, 2, 2, 4, 4, 8, 8, 4, 8, 1};

// Luau keeps it with the string, so that the types are not compared at each read
int16_t type_atom(lua_State*, const char* text, size_t) {
    for (int16_t i = 0; kTypes[i]; i++)
        if (!std::strcmp(text, kTypes[i])) return i;
    return -1;
}

int check_type(lua_State* L, int i) {
    int type = -1;
    if (lua_type(L, i) == LUA_TSTRING) lua_tostringatom(L, i, &type);
    return type >= 0 ? type : luaL_checkoption(L, i, nullptr, kTypes);
}

template <typename T>
T load(const void* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

template <typename T>
void store(void* p, T v) {
    std::memcpy(p, &v, sizeof v);
}

// mem.read(type, address)
int mem_read(lua_State* L) {
    const int type = check_type(L, 1);
    const void* p = map(L, to_u64(L, 2), kSizes[type], false);
    switch (type) {
        case 0: lua_pushnumber(L, load<uint8_t>(p)); break;
        case 1: lua_pushnumber(L, load<int8_t>(p)); break;
        case 2: lua_pushnumber(L, load<uint16_t>(p)); break;
        case 3: lua_pushnumber(L, load<int16_t>(p)); break;
        case 4: lua_pushnumber(L, load<uint32_t>(p)); break;
        case 5: lua_pushnumber(L, load<int32_t>(p)); break;
        case 6: push_u64(L, load<uint64_t>(p)); break;
        case 7: push_s64(L, load<int64_t>(p)); break;
        case 8: lua_pushnumber(L, load<float>(p)); break;
        case 9: lua_pushnumber(L, load<double>(p)); break;
        default: lua_pushboolean(L, load<uint8_t>(p) != 0);
    }
    return 1;
}

// mem.write(type, address, value)
int mem_write(lua_State* L) {
    const int type = check_type(L, 1);
    const uint64_t address = to_u64(L, 2);
    uint64_t v = 0;
    if (type == 8) store(&v, float(luaL_checknumber(L, 3)));
    else if (type == 9) store(&v, luaL_checknumber(L, 3));
    else if (v = to_u64(L, 3); type == 10) v = v != 0;

    std::memcpy(map(L, address, kSizes[type], true), &v, kSizes[type]);  // both sides are little endian
    return 0;
}

// mem.copy(to, from, size)
int mem_copy(lua_State* L) {
    const uint64_t to = to_u64(L, 1), from = to_u64(L, 2);
    const double size = luaL_checknumber(L, 3);
    luaL_argcheck(L, size >= 0 && size <= 0x1000000, 3, "out of range");
    if (!size) return 0;

    const void* source = map(L, from, uint64_t(size), false);
    std::memmove(map(L, to, uint64_t(size), true), source, size_t(size));
    return 0;
}

// mem.string(address, max): the bytes up to a zero
int mem_string(lua_State* L) {
    const uint64_t address = to_u64(L, 1);
    const int max = luaL_optinteger(L, 2, 256);
    std::string text;
    for (int i = 0; i < max; i++) {
        const char ch = load<char>(map(L, address + uint64_t(i), 1, false));
        if (!ch) break;

        text += ch;
    }
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

void append_utf8(std::string& text, uint32_t ch) {
    if (ch < 0x80) {
        text += char(ch);
        return;
    }

    const int more = ch < 0x800 ? 1 : ch < 0x10000 ? 2 : 3;
    constexpr uint32_t kLead[] = {0, 0xC0, 0xE0, 0xF0};
    text += char(kLead[more] | ch >> (6 * more));
    for (int k = more - 1; k >= 0; k--) text += char(0x80 | (ch >> (6 * k) & 0x3F));
}

int check_units(lua_State* L, int i) {
    const int units = luaL_checkinteger(L, i);
    luaL_argcheck(L, units >= 0 && units <= 0x10000, i, "out of range");
    return units;
}

// mem.utf16(address, units): a char16 buffer up to a zero, as UTF-8
int mem_utf16(lua_State* L) {
    const uint64_t address = to_u64(L, 1);
    const int units = check_units(L, 2);
    const char* p = static_cast<const char*>(map(L, address, uint64_t(units) * 2, false));
    std::string text;
    for (int i = 0; i < units; i++) {
        uint32_t ch = load<uint16_t>(p + i * 2);
        if (!ch) break;

        if (ch >= 0xD800 && ch < 0xE000) {
            const uint32_t low = ch < 0xDC00 && i + 1 < units ? load<uint16_t>(p + i * 2 + 2) : 0;
            const bool pair = low >= 0xDC00 && low < 0xE000;
            ch = pair ? 0x10000 + ((ch - 0xD800) << 10) + (low - 0xDC00) : 0xFFFD;
            i += pair;
        }
        append_utf8(text, ch);
    }
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

// mem.setutf16(address, units, text): zero filled; an error when it does not fit
int mem_setutf16(lua_State* L) {
    const uint64_t address = to_u64(L, 1);
    const int units = check_units(L, 2);
    size_t size;
    const char* text = luaL_checklstring(L, 3, &size);
    std::vector<uint16_t> out;
    for (size_t i = 0; i < size;) {
        const uint8_t lead = uint8_t(text[i++]);
        const int more = lead < 0x80 ? 0 : lead < 0xC2 ? -1 : lead < 0xE0 ? 1 : lead < 0xF0 ? 2 : lead < 0xF5 ? 3 : -1;
        uint32_t ch = more > 0 ? lead & (0x3Fu >> more) : lead;
        if (more < 0 || i + size_t(more) > size || !lead) luaL_argerror(L, 3, "not UTF-8 text");
        for (int k = 0; k < more; k++) {
            const uint8_t next = uint8_t(text[i++]);
            if ((next & 0xC0) != 0x80) luaL_argerror(L, 3, "not UTF-8 text");
            ch = ch << 6 | (next & 0x3F);
        }

        if (ch >= 0x10000) {
            out.push_back(uint16_t(0xD800 + ((ch - 0x10000) >> 10)));
            out.push_back(uint16_t(0xDC00 + (ch & 0x3FF)));
        } else {
            out.push_back(uint16_t(ch));
        }
    }
    if (out.size() > size_t(units)) luaL_argerror(L, 3, "too long");

    out.resize(size_t(units));
    std::memcpy(map(L, address, uint64_t(units) * 2, true), out.data(), out.size() * 2);
    return 0;
}

constexpr uint64_t kArena = 0x10000;

uint64_t alloc(mk_state* s, uint64_t size) {
    size = (size + 15) & ~15ull;
    ModUse* const use = s->current->mod;
    if (use && use->allocated + size > s->host.memory) return 0;

    if (size > s->arena_left) {
        const uint64_t room = std::max(size, kArena), arena = s->host.alloc(s->host.ctx, room);
        if (!arena) return 0;

        s->arena = arena, s->arena_left = room;
    }
    s->arena_left -= size;
    if (use) use->allocated += size;
    return std::exchange(s->arena, s->arena + size);
}

constexpr uint64_t kTempBlock = 0x1000;

uint64_t alloc_temp(mk_state* s, uint64_t size) {
    Thread& t = *s->current;
    size = (size + 15) & ~15ull;
    while (t.temp_block < t.temp.size() && t.temp_used + size > t.temp[t.temp_block].second) t.temp_block++, t.temp_used = 0;
    if (t.temp_block == t.temp.size()) {
        const uint64_t room = std::max(size, kTempBlock), block = alloc(s, room);
        if (!block) return 0;

        t.temp.emplace_back(block, room);
    }
    const uint64_t address = t.temp[t.temp_block].first + t.temp_used;
    t.temp_used += size;
    if (void* p = s->host.map(s->host.ctx, address, size, true)) std::memset(p, 0, size);
    return address;
}

int push_alloc(lua_State* L, uint64_t (*allocate)(mk_state*, uint64_t)) {
    const double size = luaL_checknumber(L, 1);
    luaL_argcheck(L, size >= 1 && size <= 0x100000, 1, "out of range");
    const uint64_t address = allocate(state(L), uint64_t(size));
    if (!address) luaL_error(L, "out of guest memory");
    push_u64(L, address);
    return 1;
}

// mem.alloc(size): zeroed, for as long as the game runs
int mem_alloc(lua_State* L) { return push_alloc(L, alloc); }

// mem.temp(size): zeroed, until the hook, callback or onFrame function that runs is done
int mem_temp(lua_State* L) { return push_alloc(L, alloc_temp); }

// ---- game -------------------------------------------------------------------------------------------------------

// A signature is "result(arguments)", a letter each: p address, l s64, i s32, u u32, b bool, f f32, d f64, v nothing,
// V three f32 (only as a result: a vector)
bool is_float(char type) { return type == 'f' || type == 'd'; }

const char* check_signature(lua_State* L, int i) {
    const char* sig = luaL_checkstring(L, i);
    const size_t n = std::strlen(sig);
    bool good = n >= 3 && std::strchr("pliubfdvV", sig[0]) && sig[1] == '(' && sig[n - 1] == ')';
    int ints = 0, floats = 0;
    for (size_t k = 2; good && k + 1 < n; k++) {
        good = std::strchr("pliubfd", sig[k]) != nullptr;
        (is_float(sig[k]) ? floats : ints)++;
    }
    if (!good || ints > 8 || floats > 8) luaL_argerror(L, i, "bad signature");
    return sig;
}

void push_value(lua_State* L, char type, uint64_t v) {
    switch (type) {
        case 'l': push_s64(L, int64_t(v)); break;
        case 'i': lua_pushnumber(L, int32_t(v)); break;
        case 'u': lua_pushnumber(L, uint32_t(v)); break;
        case 'b': lua_pushboolean(L, (v & 0xFF) != 0); break;
        case 'f': lua_pushnumber(L, load<float>(&v)); break;
        case 'd': lua_pushnumber(L, load<double>(&v)); break;
        default: push_u64(L, v);
    }
}

bool as_value(lua_State* L, int i, char type, uint64_t* v) {
    if (!is_float(type)) {
        if (!as_u64(L, i, v)) return false;
        if (type == 'i' || type == 'u') *v = uint32_t(*v);
        if (type == 'b') *v = *v != 0;
        return true;
    }

    if (lua_type(L, i) != LUA_TNUMBER) return false;

    *v = 0;
    if (type == 'f') store(v, float(lua_tonumber(L, i)));
    else store(v, lua_tonumber(L, i));
    return true;
}

const char* expected(char type) {
    switch (type) {
        case 'p': return "an address";
        case 'b': return "a boolean";
        case 'f': case 'd': return "a number";
        case 'V': return "a vector";
        default: return "an integer";
    }
}

// The Lua values from `first` on into the argument registers
void to_regs(lua_State* L, int first, const char* sig, mk_regs* regs) {
    int x = 0, v = 0;
    for (const char* t = sig + 2; *t != ')'; t++, first++) {
        uint64_t value;
        if (!as_value(L, first, *t, &value)) luaL_error(L, "argument %d is a %s, %s expected", int(t - sig - 1), luaL_typename(L, first), expected(*t));
        (is_float(*t) ? regs->v[v++] : regs->x[x++]) = value;
    }
}

int push_result(lua_State* L, const char* sig, const mk_regs& regs) {
    if (sig[0] == 'v') return 0;
    if (sig[0] == 'V') {
        lua_pushvector(L, load<float>(&regs.v[0]), load<float>(&regs.v[1]), load<float>(&regs.v[2]));
        return 1;
    }

    push_value(L, sig[0], is_float(sig[0]) ? regs.v[0] : regs.x[0]);
    return 1;
}

// game.call(address, signature, ...)
int game_call(lua_State* L) {
    mk_state* s = state(L);
    const uint64_t address = to_u64(L, 1);
    const char* sig = check_signature(L, 2);
    mk_regs regs{};
    to_regs(L, 3, sig, &regs);
    leave(s);
    const int returned = s->host.call(s->host.ctx, address, &regs);
    enter(s);
    if (!returned)
        luaL_error(L, "the function at 0x%llx did not return", static_cast<unsigned long long>(address));

    return push_result(L, sig, regs);
}

Load* check_loading(lua_State* L, const char* what) {
    Load* loading = state(L)->current->loading;
    if (!loading) luaL_error(L, "%s only works while the mod loads", what);
    return loading;
}

void count_callback(lua_State* L, Load* owner) {
    if (owner->callbacks++ >= kMostCallbacks) luaL_error(L, "more than %d hooks and callbacks", kMostCallbacks);
}

// game.hook(address, signature, function(original, ...) end), while the mod loads
int game_hook(lua_State* L) {
    mk_state* s = state(L);
    const uint64_t address = to_u64(L, 1);
    const char* sig = check_signature(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    Load* owner = check_loading(L, "game.hook");
    count_callback(L, owner);

    auto hook = std::find_if(s->hooks.begin(), s->hooks.end(), [&](const Hook& h) { return h.address == address; });
    if (hook == s->hooks.end()) {
        if (!s->host.hook(s->host.ctx, address, int(s->hooks.size())))
            luaL_error(L, "cannot hook 0x%llx", static_cast<unsigned long long>(address));
        hook = s->hooks.insert(s->hooks.end(), Hook{address, false, std::make_shared<Chain>()});
    }
    auto chain = std::make_shared<Chain>(*hook->chain);
    if (!chain->callbacks.empty() && chain->signature != sig)
        luaL_error(L, "%s hooks this as %s", chain->callbacks[0].owner->name.c_str(), chain->signature.c_str());
    chain->signature = sig;
    const auto later = [](size_t order, const Callback& c) { return order < c.owner->order; };
    chain->callbacks.insert(std::upper_bound(chain->callbacks.begin(), chain->callbacks.end(), owner->order, later), {owner, lua_ref(L, 3)});
    hook->chain = std::move(chain);
    return 0;
}

// game.callback(signature, function(...) end), while the mod loads: an address the game can call
int game_callback(lua_State* L) {
    mk_state* s = state(L);
    const char* sig = check_signature(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    Load* owner = check_loading(L, "game.callback");
    count_callback(L, owner);
    const uint64_t address = s->host.callback(s->host.ctx, int(s->hooks.size()));
    if (!address) luaL_error(L, "no callbacks left");
    s->hooks.push_back({address, true, std::make_shared<Chain>(Chain{sig, {{owner, lua_ref(L, 2)}}})});
    push_u64(L, address);
    return 1;
}

// game.onFrame(function)
int game_on_frame(lua_State* L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (caller(L)->off) return 0;

    count_callback(L, caller(L));
    state(L)->frame.push_back({caller(L), lua_ref(L, 1)});
    return 0;
}

// game.onUnload(function): before the mod is loaded again
int game_on_unload(lua_State* L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (caller(L)->off) return 0;

    count_callback(L, caller(L));
    caller(L)->unload.push_back(lua_ref(L, 1));
    return 0;
}

// game.keep(name, value): the value it had under that name when it is loaded again
int game_keep(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    luaL_checkany(L, 2);
    lua_settop(L, 2);
    const std::string key = "modkit.keep:" + caller(L)->name;
    lua_getfield(L, LUA_REGISTRYINDEX, key.c_str());
    if (lua_isnil(L, -1)) {
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, key.c_str());
        lua_replace(L, 3);
    }
    if (lua_rawgetfield(L, 3, name) != LUA_TNIL) return 1;

    lua_pushvalue(L, 2);
    lua_rawsetfield(L, 3, name);
    lua_pushvalue(L, 2);
    return 1;
}

// game.isLoaded(function): whether the mod it is of still is as it was then
int game_is_loaded(lua_State* L) {
    luaL_checkany(L, 1);
    lua_pushboolean(L, !owner_of(L, 1)->off);
    return 1;
}

// game.run(f, ...): what it returns, as the mod's that f is of; nothing after an error, which is logged
int game_run(lua_State* L) {
    mk_state* s = state(L);
    luaL_checkany(L, 1);
    const Load* owner = owner_of(L, 1);
    return !owner->off && run(s, L, lua_gettop(L) - 1, LUA_MULTRET, *owner) ? lua_gettop(L) : 0;
}

// A scope is a table of what it has on each thread
void push_scope_key(lua_State* L) { lua_pushlightuserdata(L, state(L)->current); }

// scope:get()
int scope_get(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    push_scope_key(L);
    lua_rawget(L, 1);
    return 1;
}

// scope:with(value, f, ...): what f(...) returns
int scope_with(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checkany(L, 3);  // what is called: a function of @struct's is a table
    luaL_checkstack(L, 4, "scope");
    push_scope_key(L);
    lua_rawget(L, 1);
    lua_insert(L, 2);  // scope, before, value, f, ...
    push_scope_key(L);
    lua_pushvalue(L, 3);
    lua_rawset(L, 1);
    const int status = traced_pcall(L, lua_gettop(L) - 4, LUA_MULTRET);
    push_scope_key(L);
    lua_pushvalue(L, 2);
    lua_rawset(L, 1);
    if (status != LUA_OK) lua_error(L);
    return lua_gettop(L) - 3;
}

// game.scope()
int game_scope(lua_State* L) {
    lua_newtable(L);
    if (luaL_newmetatable(L, "modkit.scope")) {
        lua_newtable(L);
        lua_pushcfunction(L, scope_get, "get");
        lua_setfield(L, -2, "get");
        lua_pushcfunction(L, scope_with, "with");
        lua_setfield(L, -2, "with");
        lua_setreadonly(L, -1, true);
        lua_setfield(L, -2, "__index");
        lua_setreadonly(L, -1, true);
    }
    lua_setmetatable(L, -2);
    return 1;
}

struct HookCall {
    mk_state* s;
    std::shared_ptr<const Chain> chain;
    bool callback;
    mk_regs* regs;
    void (*original)(void*, mk_regs*);
    void* user;
    int changed = 0;
};

// What a callback's `original` points to: emptied when the callback is done, as a mod may keep the function
struct Next {
    HookCall* call;
    size_t index;  // the callback after it
    bool ran;
};

void run_callback(HookCall& call, size_t index);

// original(...) in a hook
int call_original(lua_State* L) {
    auto* next = static_cast<Next*>(lua_touserdata(L, lua_upvalueindex(1)));
    if (!next->call) luaL_error(L, "original called after its hook returned");

    HookCall& call = *next->call;
    const char* sig = call.chain->signature.c_str();
    to_regs(L, 1, sig, call.regs);
    next->ran = true;
    run_callback(call, next->index);
    return push_result(L, sig, *call.regs);
}

// The callbacks from `index` on, then the game's function
void run_callback(HookCall& call, size_t index) {
    call.changed = 0;
    if (index == call.chain->callbacks.size()) {
        leave(call.s);
        call.original(call.user, call.regs);
        enter(call.s);
        return;
    }

    const Callback& callback = call.chain->callbacks[index];
    if (callback.owner->off) return run_callback(call, index + 1);

    const char* sig = call.chain->signature.c_str();
    const mk_regs args = *call.regs;
    lua_State* L = call.s->current->L;
    const int top = lua_gettop(L);
    luaL_checkstack(L, 32, "hook");

    auto* next = static_cast<Next*>(lua_newuserdata(L, sizeof(Next)));
    *next = {&call, index + 1, false};
    lua_getref(L, callback.ref);
    int x = 0, v = 0, n = 0;
    if (!call.callback) {
        lua_pushvalue(L, top + 1);
        lua_pushcclosure(L, call_original, "original", 1);
        n = 1;
    }
    for (const char* t = sig + 2; *t != ')'; t++, n++) push_value(L, *t, is_float(*t) ? args.v[v++] : args.x[x++]);

    const bool good = run(call.s, L, n, 1, *callback.owner);
    next->call = nullptr;

    uint64_t result;
    if (good && sig[0] == 'v') {
        // it decided whether the original ran
    } else if (good && sig[0] == 'V' && lua_isvector(L, -1)) {
        const float* value = lua_tovector(L, -1);
        for (int k = 0; k < 3; k++) call.regs->v[k] = 0, store(&call.regs->v[k], value[k]);
        call.changed = 4;
    } else if (good && sig[0] != 'V' && as_value(L, -1, sig[0], &result)) {
        (is_float(sig[0]) ? call.regs->v[0] : call.regs->x[0]) = result;
        call.changed = is_float(sig[0]) ? 2 : 1;
    } else if (!next->ran) {  // it failed or gave no result: as if it were not there
        *call.regs = args;
        run_callback(call, index + 1);
    }
    if (good && sig[0] != 'v' && !call.changed && !lua_isnil(L, top + 2))
        report(call.s, callback.owner->name, std::string("a hook returned a ") + luaL_typename(L, top + 2) + ", " + expected(sig[0]) + " expected");
    lua_settop(L, top);
}

// ---- ui ---------------------------------------------------------------------------------------------------------

void check_room(lua_State* L) {
    if (state(L)->building.size() >= kMostWidgets) luaL_error(L, "more than %d things in windows", int(kMostWidgets));
}

Widget& widget(lua_State* L, Widget::Kind kind) {
    mk_state* s = state(L);
    const std::string text = luaL_checkstring(L, 1);
    if (!s->in_window || s->framing != s->current) luaL_error(L, "only inside overlay.window");
    check_room(L);

    std::string id = caller(L)->name + "/" + s->section + text;
    if (const int others = s->ids[id]++) id += "#" + std::to_string(others);
    s->building.push_back({kind, text, id});
    return s->building.back();
}

bool was_clicked(const mk_state* s, const std::string& id) {
    return s->taken.contains(id);
}

// overlay.window(title, function), in onFrame: the function shows what is in it
int ui_window(lua_State* L) {
    mk_state* s = state(L);
    const std::string title = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (s->framing != s->current) luaL_error(L, "overlay.window only works in game.onFrame");
    if (s->in_window) luaL_error(L, "overlay.window inside a window");
    check_room(L);

    s->section = title + "/";
    s->building.push_back({Widget::Begin, title, caller(L)->name + "/" + title});
    s->in_window = true;
    lua_pushvalue(L, 2);
    const int status = traced_pcall(L, 0, 0);
    s->in_window = false;
    s->section.clear();
    s->building.push_back({Widget::End, "", ""});
    if (status != LUA_OK) lua_error(L);
    return 0;
}

// overlay.text(text)
int ui_text(lua_State* L) {
    widget(L, Widget::Text);
    return 0;
}

// overlay.button(label): whether it was clicked
int ui_button(lua_State* L) {
    const std::string id = widget(L, Widget::Button).id;
    lua_pushboolean(L, was_clicked(state(L), id));
    return 1;
}

// overlay.checkbox(label, value): the new value
int ui_checkbox(lua_State* L) {
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    Widget& w = widget(L, Widget::Checkbox);
    w.value = (lua_toboolean(L, 2) != 0) != was_clicked(state(L), w.id);
    lua_pushboolean(L, w.value);
    return 1;
}

// overlay.section(label, function): the function shows what is in it, and only runs while it is open
int ui_section(lua_State* L) {
    mk_state* s = state(L);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const std::string id = widget(L, Widget::Section).id, outer = s->section;
    bool open;
    {
        std::lock_guard lock(s->ui_lock);
        open = s->opened.contains(id);
    }
    int status = LUA_OK;
    if (open) {
        s->section += std::string(lua_tostring(L, 1)) + "/";
        lua_pushvalue(L, 2);
        status = traced_pcall(L, 0, 0);
        s->section = outer;
    }
    s->building.push_back({Widget::EndSection, "", ""});
    if (status != LUA_OK) lua_error(L);
    return 0;
}

// The numbers from argument 2 on, or those the user changed them to
int ui_numbers(lua_State* L, Widget::Kind kind, int count, double step) {
    mk_state* s = state(L);
    std::array<double, 4> numbers{};
    for (int i = 0; i < count; i++) numbers[size_t(i)] = luaL_checknumber(L, 2 + i);
    Widget& w = widget(L, kind);
    {
        std::lock_guard lock(s->ui_lock);
        if (const auto edit = s->edited.extract(w.id)) numbers = edit.mapped();
    }
    w.numbers = numbers;
    w.step = step;
    for (int i = 0; i < count; i++) lua_pushnumber(L, numbers[size_t(i)]);
    return count;
}

// overlay.number(label, value, step): the new value, changed by `step`
int ui_number(lua_State* L) {
    return ui_numbers(L, Widget::Number, 1, luaL_optnumber(L, 3, 0.01));
}

// overlay.integer(label, value): the new value, changed by 1
int ui_integer(lua_State* L) {
    ui_numbers(L, Widget::Number, 1, 1);
    state(L)->building.back().whole = true;
    return 1;
}

// overlay.color(label, red, green, blue, alpha): the new ones
int ui_color(lua_State* L) {
    return ui_numbers(L, Widget::Color, 4, 0);
}

// overlay.input(label, text): what it is typed to
int ui_input(lua_State* L) {
    mk_state* s = state(L);
    std::string text = luaL_checkstring(L, 2);
    Widget& w = widget(L, Widget::Input);
    {
        std::lock_guard lock(s->ui_lock);
        if (const auto typed = s->typed.extract(w.id)) text = typed.mapped();
    }
    w.typed = text;
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

// ---- settings ---------------------------------------------------------------------------------------------------

double in_range(const Setting& s, double value) {
    if (!std::isfinite(value)) return s.initial;
    if (s.kind == MK_TOGGLE) return value != 0;
    if (s.kind == MK_CHOICE) return std::clamp(std::round(value), 0.0, double(s.options.size() - 1));
    return std::clamp(s.min + std::round((value - s.min) / s.step) * s.step, s.min, s.max);
}

std::string setting_text(const Setting& s, double value) {
    if (s.kind == MK_CHOICE) return s.options[size_t(value)];
    char text[32];
    std::snprintf(text, sizeof text, "%.10g", value);
    return text;
}

double setting_value(const Setting& s, const std::string& text) {
    if (s.kind == MK_CHOICE) {
        const auto found = std::find(s.options.begin(), s.options.end(), text);
        return found == s.options.end() ? s.initial : double(found - s.options.begin());
    }
    char* end;
    const double value = std::strtod(text.c_str(), &end);
    return end == text.c_str() ? s.initial : in_range(s, value);
}

std::string field_text(lua_State* L, int table, const char* field) {
    lua_getfield(L, table, field);
    const std::string text = luaL_optstring(L, -1, "");
    lua_pop(L, 1);
    return text;
}

double field_number(lua_State* L, int table, const char* field, double otherwise) {
    lua_getfield(L, table, field);
    const double number = luaL_optnumber(L, -1, otherwise);
    lua_pop(L, 1);
    return number;
}

// The table on the top: { id, value, name=, info=, min=, max=, step=, options= }
void read_setting(lua_State* L, Setting& s) {
    const int table = lua_gettop(L);
    lua_rawgeti(L, table, 1);
    s.id = luaL_checkstring(L, -1);
    if (s.id.empty() || s.id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != s.id.npos)
        luaL_error(L, "a setting's id has letters, digits and _ only");
    s.name = field_text(L, table, "name");
    if (s.name.empty()) s.name = s.id;
    s.info = field_text(L, table, "info");

    lua_rawgeti(L, table, 2);
    if (lua_isboolean(L, -1)) {
        s.kind = MK_TOGGLE;
        s.initial = lua_toboolean(L, -1);
    } else if (lua_type(L, -1) == LUA_TNUMBER) {
        s.kind = MK_NUMBER;
        s.initial = lua_tonumber(L, -1);
        s.min = field_number(L, table, "min", NAN), s.max = field_number(L, table, "max", NAN);
        s.step = field_number(L, table, "step", 1);
        if (!(s.min <= s.initial && s.initial <= s.max && s.step > 0))
            luaL_error(L, "%s needs a min and a max around its value", s.id.c_str());
    } else {
        s.kind = MK_CHOICE;
        const std::string value = luaL_checkstring(L, -1);
        lua_getfield(L, table, "options");
        for (int k = 1, count = lua_istable(L, -1) ? lua_objlen(L, -1) : 0; k <= count; k++) {
            lua_rawgeti(L, -1, k);
            s.options.push_back(luaL_checkstring(L, -1));
            lua_pop(L, 1);
        }
        const auto found = std::find(s.options.begin(), s.options.end(), value);
        if (found == s.options.end()) luaL_error(L, "%s is not one of its options", s.id.c_str());
        s.initial = double(found - s.options.begin());
        for (const std::string& option : s.options) s.option_names.push_back(option.c_str());
    }
    lua_settop(L, table);
}

// settings.id
int setting_index(lua_State* L) {
    lua_settop(L, 2);
    lua_rawget(L, lua_upvalueindex(1));
    const auto* s = static_cast<Setting*>(lua_tolightuserdata(L, -1));
    if (!s) luaL_error(L, "no such setting");

    const double value = s->value;
    if (s->kind == MK_TOGGLE) lua_pushboolean(L, value != 0);
    else if (s->kind == MK_NUMBER) lua_pushnumber(L, value);
    else lua_pushstring(L, s->options[size_t(value)].c_str());
    return 1;
}

// game.settings(list): what the player can change, headings (strings) and settings in the order they are shown. Returns
// a table that always has what is chosen
int game_settings(lua_State* L) {
    mk_state* s = state(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    check_loading(L, "game.settings");
    std::vector<std::unique_ptr<Setting>> settings;
    const Load* owner = caller(L);
    const std::string& mod = owner->name;
    lua_settop(L, 1);
    lua_newtable(L);  // 2: id -> Setting
    for (int i = 1, n = lua_objlen(L, 1); i <= n; i++) {
        Setting& setting = *settings.emplace_back(std::make_unique<Setting>());
        setting.owner = owner, setting.mod = mod;
        lua_rawgeti(L, 1, i);
        if (lua_type(L, 3) == LUA_TSTRING) {
            setting.name = lua_tostring(L, 3);
        } else {
            luaL_checktype(L, 3, LUA_TTABLE);
            read_setting(L, setting);
            if (std::abs(in_range(setting, setting.initial) - setting.initial) > 1e-9)
                luaL_error(L, "%s starts between its steps (step = %g)", setting.id.c_str(), setting.step);
            if (lua_rawgetfield(L, 2, setting.id.c_str()) != LUA_TNIL) luaL_error(L, "%s is there twice", setting.id.c_str());
            char saved[256];
            const std::string key = mod + "." + setting.id;
            const bool chosen = s->host.load_setting && s->host.load_setting(s->host.ctx, key.c_str(), saved, sizeof saved);
            setting.value = chosen ? setting_value(setting, saved) : setting.initial;
            lua_pushlightuserdata(L, &setting);
            lua_rawsetfield(L, 2, setting.id.c_str());
        }
        lua_settop(L, 2);
    }

    lua_newtable(L);
    lua_newtable(L);
    lua_pushvalue(L, 2);
    lua_pushcclosure(L, setting_index, "settings", 1);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, 3);
    lua_setreadonly(L, 3, true);
    std::lock_guard lock(s->ui_lock);
    const auto later = [](size_t order, const auto& t) { return order < t->owner->order; };
    s->settings.insert(std::upper_bound(s->settings.begin(), s->settings.end(), owner->order, later),
                       std::make_move_iterator(settings.begin()), std::make_move_iterator(settings.end()));
    return 1;
}

// ---- mods -------------------------------------------------------------------------------------------------------

// print(...): to the log
int mod_print(lua_State* L) {
    std::string text = "[" + caller(L)->name + "]";
    for (int i = 1, n = lua_gettop(L); i <= n; i++) {
        size_t size;
        const char* part = luaL_tolstring(L, i, &size);
        text += " " + std::string(part, size);
        lua_pop(L, 1);
    }
    log(state(L), text);
    return 0;
}

// ---- game.data: JSON, its objects' keys in order so that the same table is the same text ----------------------

constexpr int kDataDepth = 64;

void json_string(std::string& out, const char* p, size_t n) {
    out += '"';
    for (size_t k = 0; k < n; k++) {
        const auto c = static_cast<unsigned char>(p[k]);
        if (c == '"' || c == '\\') out += '\\', out += char(c);
        else if (c == '\n') out += "\\n";
        else if (c < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof escaped, "\\u%04x", c);
            out += escaped;
        } else
            out += char(c);
    }
    out += '"';
}

// The value at the top: a boolean, a finite number, a string, or a table of them with string keys or keys 1 to n
bool encode(lua_State* L, std::string& out, int depth, std::string& error) {
    switch (lua_type(L, -1)) {
        case LUA_TBOOLEAN:
            out += lua_toboolean(L, -1) ? "true" : "false";
            return true;
        case LUA_TNUMBER: {
            const double v = lua_tonumber(L, -1);
            if (!std::isfinite(v)) return error = "a number that is not finite", false;
            char text[32];
            std::snprintf(text, sizeof text, "%.17g", v);
            out += text;
            return true;
        }
        case LUA_TSTRING: {
            size_t n = 0;
            const char* p = lua_tolstring(L, -1, &n);
            json_string(out, p, n);
            return true;
        }
        case LUA_TTABLE:
            break;
        default:
            return error = std::string("a ") + luaL_typename(L, -1), false;
    }
    if (depth >= kDataDepth) return error = "tables more than 64 deep", false;
    lua_checkstack(L, 4);

    const int length = lua_objlen(L, -1);
    int count = 0;
    bool all_strings = true, all_indexes = true;
    std::vector<std::string> keys;
    for (lua_pushnil(L); lua_next(L, -2); lua_pop(L, 1)) {
        count++;
        if (lua_type(L, -2) == LUA_TSTRING) {
            size_t n = 0;
            const char* key = lua_tolstring(L, -2, &n);
            keys.emplace_back(key, n);
            all_indexes = false;
        } else {
            const double index = lua_type(L, -2) == LUA_TNUMBER ? lua_tonumber(L, -2) : 0;
            all_strings = false;
            all_indexes = all_indexes && index >= 1 && index <= length && index == std::floor(index);
        }
    }
    if (all_indexes && count == length && count) {
        out += '[';
        for (int k = 1; k <= length; k++) {
            if (k > 1) out += ',';
            lua_rawgeti(L, -1, k);
            const bool good = encode(L, out, depth + 1, error);
            lua_pop(L, 1);
            if (!good) return false;
        }
        out += ']';
        return true;
    }
    if (!all_strings) return error = "a table with keys that are not strings, nor 1 to n", false;

    std::sort(keys.begin(), keys.end());
    out += '{';
    for (const std::string& key : keys) {
        if (&key != keys.data()) out += ',';
        json_string(out, key.data(), key.size());
        out += ':';
        lua_pushlstring(L, key.data(), key.size());
        lua_rawget(L, -2);
        const bool good = encode(L, out, depth + 1, error);
        lua_pop(L, 1);
        if (!good) return false;
    }
    out += '}';
    return true;
}

struct JsonReader {
    lua_State* L;
    const char* p;
    const char* end;

    void space() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    }
    bool take(char c) {
        space();
        return p < end && *p == c ? (p++, true) : false;
    }
    bool hex4(uint32_t* v) {
        if (end - p < 4) return false;
        *v = 0;
        for (int k = 0; k < 4; k++) {
            const char c = *p++;
            const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (digit < 0) return false;
            *v = *v << 4 | digit;
        }
        return true;
    }
    bool string(std::string& text) {
        if (!take('"')) return false;
        while (p < end && *p != '"') {
            if (*p != '\\') {
                text += *p++;
                continue;
            }
            if (++p == end) return false;
            const char c = *p++;
            uint32_t ch = 0;
            switch (c) {
                case 'n': text += '\n'; break;
                case 't': text += '\t'; break;
                case 'r': text += '\r'; break;
                case 'b': text += '\b'; break;
                case 'f': text += '\f'; break;
                case '"': case '\\': case '/': text += c; break;
                case 'u':
                    if (!hex4(&ch)) return false;
                    if (ch >= 0xD800 && ch < 0xDC00) {  // a pair
                        uint32_t low = 0;
                        if (end - p < 2 || p[0] != '\\' || p[1] != 'u') return false;
                        p += 2;
                        if (!hex4(&low) || low < 0xDC00 || low >= 0xE000) return false;
                        ch = 0x10000 + ((ch - 0xD800) << 10) + (low - 0xDC00);
                    }
                    append_utf8(text, ch);
                    break;
                default: return false;
            }
        }
        return take('"');
    }
    // Pushes it
    bool value(int depth) {
        space();
        if (p == end || depth >= kDataDepth || !lua_checkstack(L, 4)) return false;
        if (*p == '"') {
            std::string text;
            if (!string(text)) return false;
            lua_pushlstring(L, text.data(), text.size());
            return true;
        }
        if (*p == '{' || *p == '[') {
            const bool array = *p++ == '[';
            lua_newtable(L);
            if (take(array ? ']' : '}')) return true;
            for (int index = 1;; index++) {
                std::string key;
                if (!array && (!string(key) || !take(':'))) return false;
                if (!value(depth + 1)) return false;
                if (array) {
                    lua_rawseti(L, -2, index);
                } else {
                    lua_pushlstring(L, key.data(), key.size());
                    lua_insert(L, -2);
                    lua_rawset(L, -3);
                }
                if (take(array ? ']' : '}')) return true;
                if (!take(',')) return false;
            }
        }
        for (const char* word : {"true", "false", "null"}) {  // null: none, as a table's nil
            const size_t n = std::strlen(word);
            if (size_t(end - p) >= n && std::memcmp(p, word, n) == 0) {
                p += n;
                if (*word == 'n') lua_pushnil(L);
                else lua_pushboolean(L, *word == 't');
                return true;
            }
        }
        const char* start = p;
        while (p < end && *p && std::strchr("+-.0123456789eE", *p)) p++;
        const std::string number(start, p);
        char* stop = nullptr;
        const double v = std::strtod(number.c_str(), &stop);
        if (number.empty() || *stop) return false;
        lua_pushnumber(L, v);
        return true;
    }
};

// Pushes the table a JSON text is, or nothing for a text that is not one
bool decode(lua_State* L, const std::string& text) {
    const int top = lua_gettop(L);
    JsonReader reader{L, text.data(), text.data() + text.size()};
    if (reader.value(0) && lua_istable(L, -1) && (reader.space(), reader.p == reader.end)) return true;
    lua_settop(L, top);
    return false;
}

// Pushes a mod's game.data: as the host has it when it is first loaded, the same table when it is loaded again
void push_data(lua_State* L, mk_state* s, const std::string& mod) {
    const std::string key = "modkit.data:" + mod;
    if (lua_getfield(L, LUA_REGISTRYINDEX, key.c_str()) != LUA_TNIL) return;
    lua_pop(L, 1);

    Data& data = s->data[mod];
    std::string text;
    if (s->host.load_data) {
        text.resize(s->host.load_data(s->host.ctx, mod.c_str(), nullptr, 0));
        text.resize(std::min(text.size(), s->host.load_data(s->host.ctx, mod.c_str(), text.data(), text.size())));
    }
    data.text = text.empty() ? "{}" : text;
    if (text.empty() || !decode(L, text)) {
        if (!text.empty()) {
            report(s, mod, "its game.data could not be read: it starts empty, and what there was is kept as it was");
            data.broken = true;
        }
        lua_newtable(L);
    }
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, key.c_str());
}

int mod_require(lua_State* L);

// Pushes a sandboxed thread whose API functions carry whose they are, for one of its files
lua_State* new_thread(lua_State* L, Load* load, const std::string& file) {
    mk_state* s = state(L);
    lua_State* T = lua_newthread(L);
    luaL_sandboxthread(T);

    auto add = [&](const char* name, lua_CFunction fn) {
        lua_pushlightuserdata(T, load);
        lua_pushcclosure(T, fn, name, 1);
        lua_setfield(T, -2, name);
    };
    const std::string folder(file.substr(0, file.rfind('/') + 1));
    auto publish = [&](const char* name) {
        lua_setreadonly(T, -1, true);
        lua_setglobal(T, name);
    };

    lua_pushvalue(T, LUA_GLOBALSINDEX);
    add("print", mod_print);
    lua_pushlightuserdata(T, load);
    lua_pushstring(T, folder.c_str());
    lua_pushcclosure(T, mod_require, "require", 2);
    lua_setfield(T, -2, "require");
    lua_pushlightuserdata(T, load);
    lua_rawsetfield(T, -2, kOwner);
    lua_pop(T, 1);

    lua_newtable(T);
    add("call", game_call);
    add("hook", game_hook);
    add("callback", game_callback);
    add("onFrame", game_on_frame);
    add("onUnload", game_on_unload);
    add("keep", game_keep);
    add("isLoaded", game_is_loaded);
    add("run", game_run);
    add("scope", game_scope);
    add("settings", game_settings);
    push_u64(T, s->host.base);
    lua_setfield(T, -2, "base");
    lua_pushstring(T, s->host.version);
    lua_setfield(T, -2, "version");
    lua_pushinteger(T, MODKIT_API);
    lua_setfield(T, -2, "api");
    if (const auto mod = s->mods.find(load->name); mod != s->mods.end() && mod->second == load) {  // not a library's
        push_data(T, s, load->name);
        lua_setfield(T, -2, "data");
    }
    publish("game");

    lua_newtable(T);
    add("read", mem_read);
    add("write", mem_write);
    add("copy", mem_copy);
    add("string", mem_string);
    add("utf16", mem_utf16);
    add("setutf16", mem_setutf16);
    add("alloc", mem_alloc);
    add("temp", mem_temp);
    publish("mem");

    lua_newtable(T);
    add("window", ui_window);
    add("text", ui_text);
    add("button", ui_button);
    add("checkbox", ui_checkbox);
    add("section", ui_section);
    add("number", ui_number);
    add("integer", ui_integer);
    add("color", ui_color);
    add("input", ui_input);
    publish("overlay");
    return T;
}

std::string compile(const std::string& source) {
    lua_CompileOptions options{};
    options.optimizationLevel = 1;
    options.debugLevel = 1;
    size_t size = 0;
    char* code = luau_compile(source.data(), source.size(), &options, &size);
    std::string text(code, size);
    std::free(code);
    return text;
}

// Pushes the compiled source; false: an error message instead
bool load_chunk(lua_State* T, const std::string& name, const std::string& source) {
    const std::string code = compile(source);
    return luau_load(T, ("=" + name).c_str(), code.data(), code.size(), 0) == 0;
}

Load* new_load(lua_State* L, const std::string& name, size_t order) {
    mk_state* s = state(L);
    lua_newtable(L);
    s->loads.push_back({name, order, lua_ref(L, -1)});
    lua_pop(L, 1);
    return &s->loads.back();
}

std::filesystem::path path_of(const mk_state* s, const std::string& path) {
    const std::string full = std::string(s->host.mods_dir) + "/" + path;
    return std::u8string(full.begin(), full.end());
}

bool read_file(const std::filesystem::path& path, std::string* text) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;

    text->assign(std::istreambuf_iterator<char>(file), {});
    if (text->starts_with("\xEF\xBB\xBF")) text->erase(0, 3);
    return true;
}

// A file as from the mod's folder; empty when it is not in there
std::string resolve(const std::string& folder, const std::string& name) {
    std::vector<std::string> parts;
    std::string part;
    for (std::istringstream all(folder + name); std::getline(all, part, '/');) {
        if (part == ".") continue;
        if (part != "..") parts.push_back(part);
        else if (parts.empty()) return "";
        else parts.pop_back();
    }
    std::string path;
    for (const std::string& p : parts) path += (path.empty() ? "" : "/") + p;
    return path;
}

// require("@library"), or a file of the mod: require("./file") from the folder of the one that asks
int mod_require(lua_State* L) {
    mk_state* s = state(L);
    Load* load = caller(L);
    const std::string mod = load->name, name = luaL_checkstring(L, 1);
    const bool lib = name.starts_with("@");
    if (!lib && !name.starts_with("./") && !name.starts_with("../")) luaL_error(L, "require takes \"@library\" or \"./file\"");

    const std::string path = lib ? name.substr(1) : resolve(lua_tostring(L, lua_upvalueindex(2)), name);
    if (!lib && path.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-/") != path.npos)
        luaL_error(L, "a file name has letters, digits, _ and - only");
    if (load->off) luaL_error(L, "%s was loaded again", mod.c_str());

    // A library with a part of its name that starts with _ (@acnh/_keyboard) is for the other libraries
    if (lib && !mod.starts_with("@") && (path.starts_with("_") || path.find("/_") != path.npos))
        luaL_error(L, "%s is only for the libraries", name.c_str());
    if (lib) {
        Load*& known = s->mods[name];
        if (!known) known = new_load(L, name, s->mods.size() - 1);
        load = known;
    }
    lua_settop(L, 1);
    lua_getref(L, load->modules);  // 2
    lua_rawgetfield(L, 2, path.c_str());
    if (lua_islightuserdata(L, -1)) luaL_error(L, "%s requires itself", name.c_str());
    if (!lua_isnil(L, -1)) return 1;

    std::string source;
    const mk_lib* end = s->host.libs + s->host.lib_count;
    const mk_lib* found = lib ? std::find_if(s->host.libs, end, [&](const mk_lib& l) { return path == l.name; }) : end;
    if (lib && found != end) source.assign(found->source, found->size);
    else if (lib || !read_file(path_of(s, mod + "/" + path + ".luau"), &source)) luaL_error(L, "no module %s", name.c_str());

    lua_pushlightuserdata(L, s);
    lua_rawsetfield(L, 2, path.c_str());
    lua_State* T = new_thread(L, load, lib ? "" : path);
    lua_setmemcat(T, use_of(s, load->name)->category);
    Load* const loading = s->current->loading;
    if (lib && loading) s->current->loading = load;  // what it hooks now is for every mod
    const bool good = load_chunk(T, lib ? name : mod + "/" + path, source) && traced_pcall(T, 0, 1) == LUA_OK;
    s->current->loading = loading;
    if (!good) {
        lua_pushnil(L);
        lua_rawsetfield(L, 2, path.c_str());
        luaL_error(L, "%s", lua_isstring(T, -1) ? lua_tostring(T, -1) : "?");
    }

    if (lua_isnil(T, -1)) lua_pushboolean(T, true);
    lua_xmove(T, L, 1);
    if (lib && lua_istable(L, -1)) lua_setreadonly(L, -1, true);  // every mod shares it
    lua_pushvalue(L, -1);
    lua_rawsetfield(L, 2, path.c_str());
    return 1;
}

// What it registered and has not run yet goes; what runs now, on this thread or another, ends as it is
void unload(mk_state* s, lua_State* L, Load& load) {
    while (!load.unload.empty()) {
        const int f = load.unload.back();
        load.unload.pop_back();
        lua_getref(L, f);
        run(s, L, 0, 0, load);
        lua_unref(L, f);
    }
    load.off = true;
    const auto is_its = [&](const Callback& c) {
        if (c.owner == &load) lua_unref(L, c.ref);
        return c.owner == &load;
    };
    std::erase_if(s->frame, is_its);
    for (Hook& hook : s->hooks) {
        if (std::none_of(hook.chain->callbacks.begin(), hook.chain->callbacks.end(), [&](const Callback& c) { return c.owner == &load; })) continue;
        auto chain = std::make_shared<Chain>(*hook.chain);
        std::erase_if(chain->callbacks, is_its);
        hook.chain = std::move(chain);
    }
    lua_unref(L, load.modules);
    std::erase_if(s->errors, [&](const auto& e) { return e.first == load.name; });
    std::lock_guard lock(s->ui_lock);
    for (auto& t : s->settings)
        if (t->owner == &load) s->old_settings.push_back(std::move(t));  // its functions may still ask them
    std::erase(s->settings, nullptr);
}

// Whether all the files of a mod are Luau
bool check_files(mk_state* s, const std::string& mod) {
    std::erase_if(s->errors, [&](const auto& e) { return e.first == mod; });
    std::error_code ec;
    for (const auto& file : std::filesystem::recursive_directory_iterator(path_of(s, mod), ec)) {
        std::string source;
        if (file.path().extension() != ".luau" || !read_file(file.path(), &source)) continue;

        const std::string code = compile(source);
        if (code[0]) continue;  // 0: an error, ":line: what"
        const auto name = file.path().lexically_relative(path_of(s, mod)).generic_u8string();
        report(s, mod, mod + "/" + std::string(name.begin(), name.end()) + code.substr(1));
        return false;
    }
    return true;
}

}  // namespace

mk_state* mk_create(const mk_host* host) {
    auto* s = new mk_state;
    s->host = *host;
    if (!s->host.timeout_ms) s->host.timeout_ms = 2000;
    if (!s->host.memory) s->host.memory = 128 << 20;
    s->L = lua_newstate(lua_alloc, s);
    lua_callbacks(s->L)->userdata = s;
    lua_callbacks(s->L)->useratom = type_atom;
    lua_callbacks(s->L)->interrupt = interrupt;
    luaL_openlibs(s->L);
    luaL_sandbox(s->L);
    lua_pushcfunction(s->L, add_trace, "trace");
    s->add_trace = lua_ref(s->L, -1);
    lua_pop(s->L, 1);
    return s;
}

void mk_destroy(mk_state* s) {
    lua_close(s->L);
    delete s;
}

int mk_load(mk_state* s, const char* mod) {
    lua_State* L = enter(s);
    const auto done = [&](int result) {
        leave(s);
        return result;
    };
    std::string source;
    if (!read_file(path_of(s, std::string(mod) + "/main.luau"), &source)) {
        report(s, mod, "no main.luau");
        return done(0);
    }

    constexpr size_t kAfterLibraries = 1 << 20;
    Load*& load = s->mods[mod];
    size_t order = kAfterLibraries + s->loads.size();
    if (load) {
        if (!check_files(s, mod)) return done(0);
        order = load->order;
        unload(s, L, *load);
    }
    load = new_load(L, mod, order);
    lua_State* T = new_thread(L, load, "main");
    const int thread = lua_ref(L, -1);
    lua_pop(L, 1);

    bool good = load_chunk(T, std::string(mod) + "/main", source);
    if (!good) report(s, mod, lua_tostring(T, -1));

    Load* const loading = std::exchange(s->current->loading, load);
    good = good && run(s, T, 0, 0, *load);
    s->current->loading = loading;
    lua_unref(L, thread);
    load->off = !good;
    return done(good);
}

void mk_save(mk_state* s) {
    if (!s->host.save_data) return;

    lua_State* L = enter(s);
    lua_checkstack(L, 2);
    for (auto& [mod, data] : s->data) {
        if (data.broken) continue;
        lua_getfield(L, LUA_REGISTRYINDEX, ("modkit.data:" + mod).c_str());
        std::string text, error;
        if (!encode(L, text, 0, error)) report(s, mod, "its game.data was not saved: it has " + error);
        else if (text != data.text) s->host.save_data(s->host.ctx, mod.c_str(), text.data(), text.size()), data.text = text;
        lua_pop(L, 1);
    }
    leave(s);
}

void mk_frame(mk_state* s) {
    lua_State* L = enter(s);
    s->framing = s->current;
    s->building.clear();
    s->ids.clear();
    {
        std::lock_guard lock(s->ui_lock);
        s->taken = std::exchange(s->clicked, {});
    }
    for (size_t i = 0; i < s->frame.size();) {
        const Callback callback = s->frame[i];
        if (callback.owner->off) {
            i++;
            continue;
        }
        lua_getref(L, callback.ref);
        if (run(s, L, 0, 0, *callback.owner)) {
            i++;
            continue;
        }

        log(s, "[" + callback.owner->name + "] that onFrame function is off now");
        lua_unref(L, callback.ref);
        s->frame.erase(s->frame.begin() + ptrdiff_t(i));
    }

    s->framing = nullptr;
    for (auto& [mod, time] : s->uses) {
        const double ms = std::chrono::duration<double, std::milli>(std::exchange(time.spent, {})).count();
        time.ms += (ms - time.ms) / 30;
    }
    {
        std::lock_guard lock(s->ui_lock);
        s->shown.swap(s->building);
        s->shown_times.clear();
        for (const auto& [mod, time] : s->uses)
            if (time.ms > 0) s->shown_times.emplace_back(mod, time.ms);
    }
    leave(s);
}

int mk_on_hook(mk_state* s, int slot, mk_regs* regs, void (*original)(void*, mk_regs*), void* user) {
    enter(s);
    const Hook& hook = s->hooks[size_t(slot)];
    HookCall call{s, hook.chain, hook.callback, regs, original, user};
    run_callback(call, 0);
    leave(s);
    return call.changed;
}

size_t mk_times(mk_state* s, mk_time* times, size_t room) {
    std::lock_guard lock(s->ui_lock);
    for (size_t i = 0; i < std::min(room, s->shown_times.size()); i++) {
        std::snprintf(times[i].mod, sizeof times[i].mod, "%s", s->shown_times[i].first.c_str());
        times[i].ms = s->shown_times[i].second;
    }
    return s->shown_times.size();
}

size_t mk_setting_count(mk_state* s) {
    std::lock_guard lock(s->ui_lock);
    return s->settings.size();
}

mk_setting mk_get_setting(mk_state* s, size_t index) {
    std::lock_guard lock(s->ui_lock);
    if (index >= s->settings.size()) return {MK_HEADING, "", "", "", ""};  // they were loaded again since they were counted
    const Setting& t = *s->settings[index];
    return {t.kind, t.mod.c_str(), t.id.c_str(), t.name.c_str(), t.info.c_str(), t.value, t.initial, t.min, t.max, t.step,
            t.option_names.data(), t.option_names.size()};
}

void mk_set_setting(mk_state* s, size_t index, double value) {
    Setting* t;
    {
        std::lock_guard lock(s->ui_lock);
        if (index >= s->settings.size()) return;
        t = s->settings[index].get();
    }
    if (t->kind == MK_HEADING) return;

    t->value = value = in_range(*t, value);
    if (s->host.save_setting) s->host.save_setting(s->host.ctx, (t->mod + "." + t->id).c_str(), setting_text(*t, value).c_str());
}

int mk_has_ui(mk_state* s) {
    std::lock_guard lock(s->ui_lock);
    return !s->shown.empty();
}

void mk_draw_ui(mk_state* s, const mk_ui* ui) {
    std::vector<Widget> widgets;
    {
        std::lock_guard lock(s->ui_lock);
        widgets = s->shown;
    }

    std::set<std::string> clicked;
    std::map<std::string, bool> sections;
    int closed = 0;  // how many sections deep in one that was just closed
    for (Widget& w : widgets) {
        if (closed) {
            closed += (w.kind == Widget::Section) - (w.kind == Widget::EndSection);
            continue;
        }
        int click = 0, edit = 0;
        if (w.kind == Widget::Number || w.kind == Widget::Color) {  // the game may not have seen the last change yet
            std::lock_guard lock(s->ui_lock);
            if (const auto last = s->edited.find(w.id); last != s->edited.end()) w.numbers = last->second;
        }
        if (w.kind == Widget::Input) {
            std::lock_guard lock(s->ui_lock);
            if (const auto last = s->typed.find(w.id); last != s->typed.end()) w.typed = last->second;
            char text[256];
            std::snprintf(text, sizeof text, "%s", w.typed.c_str());
            if (ui->input(ui->ctx, w.text.c_str(), w.id.c_str(), text, sizeof text)) s->typed[w.id] = text;
        }
        switch (w.kind) {
            case Widget::Begin: ui->begin(ui->ctx, w.text.c_str(), w.id.c_str()); break;
            case Widget::End: ui->end(ui->ctx); break;
            case Widget::Text: ui->text(ui->ctx, w.text.c_str()); break;
            case Widget::Button: click = ui->button(ui->ctx, w.text.c_str(), w.id.c_str()); break;
            case Widget::Checkbox: click = ui->checkbox(ui->ctx, w.text.c_str(), w.id.c_str(), w.value); break;
            case Widget::Section:
                sections[w.id] = ui->section(ui->ctx, w.text.c_str(), w.id.c_str()) != 0;
                closed = !sections[w.id];
                break;
            case Widget::EndSection: ui->end_section(ui->ctx); break;
            case Widget::Number: edit = ui->number(ui->ctx, w.text.c_str(), w.id.c_str(), w.numbers.data(), w.step, w.whole); break;
            case Widget::Color: edit = ui->color(ui->ctx, w.text.c_str(), w.id.c_str(), w.numbers.data()); break;
            case Widget::Input: break;
        }
        if (click) clicked.insert(w.id);
        if (edit) {
            std::lock_guard lock(s->ui_lock);
            s->edited[w.id] = w.numbers;
        }
    }

    std::lock_guard lock(s->ui_lock);
    s->clicked.merge(clicked);
    for (const auto& [id, open] : sections) {
        if (open) s->opened.insert(id);
        else s->opened.erase(id);
    }
}
