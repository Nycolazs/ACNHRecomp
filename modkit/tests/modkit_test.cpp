// modkit against a host with 64 KB of made-up guest memory: no game needed.
#include <modkit.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "modkit_libs.h"

namespace {

constexpr uint64_t kBase = 0x4000000000;
std::vector<uint8_t> g_memory(0x10000);
std::string g_log;
std::vector<uint64_t> g_hooked;

#define CHECK(x) ((x) ? void() : (std::printf("failed: %s, line %d\nlog:\n%s", #x, __LINE__, g_log.c_str()), std::exit(1)))

void host_log(void*, const char* text) { (g_log += text) += "\n"; }

void* host_map(void*, uint64_t address, uint64_t size, int) {
    const uint64_t at = address - kBase;
    return at < g_memory.size() && size <= g_memory.size() - at ? &g_memory[at] : nullptr;
}

// 0x100: x0 + x1; 0x200: v0 * v1 as floats; 0x300: never returns
int host_call(void*, uint64_t address, mk_regs* r) {
    if (address == kBase + 0x100) {
        r->x[0] += r->x[1];
    } else if (address == kBase + 0x200) {
        float a, b;
        std::memcpy(&a, &r->v[0], 4), std::memcpy(&b, &r->v[1], 4);
        a *= b;
        r->v[0] = 0;
        std::memcpy(&r->v[0], &a, 4);
    }
    return address != kBase + 0x300;
}

int host_hook(void*, uint64_t address, int slot) {
    CHECK(size_t(slot) == g_hooked.size());
    g_hooked.push_back(address);
    return 1;
}

uint64_t host_callback(void*, int slot) {
    CHECK(size_t(slot) == g_hooked.size());
    g_hooked.push_back(0);
    return kBase + 0xf000 + uint64_t(slot) * 16;
}

uint64_t g_arena = kBase + 0x8000;
uint64_t host_alloc(void*, uint64_t size) {
    CHECK(size >= 0x1000);
    return size > 0x10000 ? 0 : std::exchange(g_arena, 0);  // one arena
}

int g_originals = 0;
void original(void*, mk_regs* r) { r->x[0] = r->x[0] * 10, g_originals++; }

std::filesystem::path g_mods;

void write_file(const char* path, const char* text) {
    const auto full = g_mods / path;
    std::filesystem::create_directories(full.parent_path());
    std::ofstream(full, std::ios::binary) << text;
}

}  // namespace

int main() {
    g_mods = std::filesystem::temp_directory_path() / "modkit_test";
    std::filesystem::remove_all(g_mods);

    write_file("good/main.luau", R"lua(
        assert(io == nil and os.execute == nil and loadstring == nil)
        assert(not pcall(function() string.x = 1 end), "globals are writable")
        assert(not pcall(function() mem.read = nil end), "the API is writable")

        assert(game.api == 1)
        assert(require("@test/outer") == 2, "a library can require one with a _")
        assert(not pcall(require, "@test/_inner"), "a mod can require a library with a _")
        local b = game.base
        mem.write("u16", b, 0xfffe)
        assert(mem.read("u16", b) == 0xfffe and mem.read("s16", b) == -2)
        mem.write("s64", b, -5)
        assert(mem.read("s64", b) == -5 and mem.read("u64", b) == "0xfffffffffffffffb")
        mem.write("u64", b, "0xfffffffffffffffb")
        assert(mem.read("s64", b) == -5)
        mem.write("f32", b, 1.5)
        assert(mem.read("f32", b) == 1.5)
        mem.setutf16(b, 8, "aé\u{1F600}")
        assert(mem.utf16(b, 8) == "aé\u{1F600}")
        assert(not pcall(mem.setutf16, b, 2, "abc"))
        assert(not pcall(mem.setutf16, b, 8, "\xc3(") and not pcall(mem.setutf16, b, 8, "\0"))
        assert(not pcall(mem.read, "u8", 16) and not pcall(mem.read, "u32", b + 0xfffe))
        assert(not pcall(mem.read, "u32", "0xffffffffffffffff"))
        assert(not pcall(mem.read, "nope", b) and not pcall(mem.read, "u8", 0/0))

        assert(game.call(b + 0x100, "i(ii)", -7, 2) == -5)
        assert(game.call(b + 0x200, "f(ff)", 1.5, 4) == 6)
        local three = game.call(b + 0x200, "V(ff)", 1.5, 4)
        assert(three.x == 6 and three.z == 0 and not pcall(game.call, b + 0x200, "v(V)", three))
        assert(not pcall(game.call, b + 0x300, "v()") and not pcall(game.call, b, "x(") and not pcall(game.call, b, "i(i)"))

        local a, a2 = mem.alloc(3), mem.alloc(16)
        mem.write("u8", a, 1)
        assert(a2 == a + 16 and mem.read("u8", a2) == 0)
        assert(not pcall(mem.alloc, 0) and not pcall(mem.alloc, 0/0) and not pcall(mem.alloc, 0x20000))

        assert(require("./sub/other").value == 7 and require("./sub/other") == require("./sub/other"))
        for _, bad in { "./../good/main", "../x", "./sub/../../x", "./missing", "@missing", "c:/x", "./loop" } do
            assert(not pcall(require, bad), bad)
        end

        local types = require("@struct")({
            P = { size = 8, fields = { id = "0x0 u32", pos = "0x4 s8[2]" } },
            Mode = { enum = "s8", values = { off = -1, on = 2 } },
            Bits = { size = 2, fields = { all = "0x0 bit[12]" } },
            Flags = { size = 4, fields = { low = "0x0 bit1", high = "0x0 bit9", mode = "0x2 Mode" },
                      methods = { add = "0x100 Mode(Mode)" } },
            Q = {
                base = "P",
                size = 0x48,
                fields = {
                    name = "0x8 char16[4]",
                    list = "0x10 P[3]",
                    next = "0x28 Q*",
                    grid = "0x30 u8[2][3]",
                    all = "0x38 List<P>",
                    raw = "0x40 void*",
                    label = "0x40 char8[4]",
                },
                methods = { add = "0x100 s32(s32)", low = "0x100 u8(u32)" },
                virtuals = { vadd = "0x8 u32(u32 amount)" },
                functions = { mul = "0x200 f32(f32, f32)" },
                lua = { double = function(self) return self.id * 2 end },
            },
            ["List<T>"] = {
                size = 0x8,
                fields = { items = "0x0 T*" },
                lua = { __len = function() return 3 end, __item = function(self, i) return self.items[i] end },
            },
        })
        local all = types.Bits.new().all
        all[0], all[9] = true, true
        assert(#all == 12 and mem.read("u16", all) == 0x201 and all[9] and not all[8] and not pcall(function() return all[12] end))
        all[9] = false
        assert(mem.read("u16", all) == 1 and not pcall(function() all[1] = 1 end))
        local flags = types.Flags.new()
        mem.write("u16", flags, 0xfdff)
        flags.high, flags.low, flags.mode = true, false, "off"
        assert(mem.read("u32", flags) == 0xfffffd and flags.high and not flags.low and flags.mode == "off")
        flags.mode = 1
        assert(flags.mode == 1 and not pcall(function() flags.mode = "nope" end) and not pcall(function() flags.low = 1 end))
        assert(types.Flags.add:address() == b + 0x100 and not pcall(function() return types.Q.vadd:address() end))
        assert(types.Flags.add(b - b % 0x100, "on") == "on" and not pcall(function() return types.Mode end))
        local more = require("@struct")({ R = { base = "Q", vtable = 0x480 } }, types)
        local added = require("@struct")({ Q = { fields = { low = "0x0 u8" } } }, types)
        assert(added.Q(b + 0x400).name == types.Q(b + 0x400).name and added.Q.size == 0x48 and added.Q(b + 0x400).low == mem.read("u8", b + 0x400))
        local q = more.R(b + 0x400)
        q.name, q.label = "abcd", "xyz"
        assert(q.label == "xyz" and not pcall(function() q.label = "12345" end))
        q.raw = nil
        q.list[2].id = 9
        q.list[2].pos[1] = -1
        assert(q.name == "abcd" and mem.read("u32", b + 0x420) == 9 and mem.read("s8", b + 0x425) == -1)
        assert(#q.list == 3 and not pcall(function() return q.list[3] end) and not pcall(function() q.list[3] = 1 end))
        assert(not pcall(function() return q.nope end) and not pcall(function() q.nope = 1 end) and not pcall(function() return types.Nope end))
        q.list[0] = q.list[2]
        local copy = types.P.new()
        copy[0] = q.list[2]
        assert(copy.id == 9 and copy.pos[1] == -1)
        assert(q.list[0].id == 9 and q.list[0].pos[1] == -1 and not pcall(function() q.list = 1 end))
        q.grid[2] = { 5, 6 }
        assert(mem.read("u8", b + 0x435) == 6)
        assert(q.next == nil and q.raw == nil)
        q.next = q
        assert(q.next == q and q.next.next.name == "abcd" and q ~= more.R(b))
        q.all.items = q.list[0]
        assert(#q.all == 3 and q.all[2].id == 9 and q.all.items[0] == q.list[0])
        local sum = 0
        for i, p in q.list do sum += i + p.id end
        assert(sum == 3 + 18)
        q.id = 4
        assert(q:double() == 8 and types.Q.double(q) == 8 and q._address == b + 0x400 and mem.read("u32", q) == 4)
        assert(types.Q.mul(1.5, 4) == 6)
        local address = b + 0x400
        assert(q:low(0xffffffff) == (address + 0xff) % 0x100)
        mem.write("u64", b + 0x400, b + 0x480)
        mem.write("u64", b + 0x488, b + 0x100)
        assert(q:vadd(3) == (address + 3) % 0x100000000)
        assert(types.P.new().id == 0 and not pcall(function() return more.R.vtable.x end))
        assert(not pcall(function() types.Q.vadd:before(print) end))

        game.hook(b + 0x1000, "i(i)", function(original, v)
            if v == 1 then return 50 end
            if v == 2 then return original(v + 1) + 1 end
            if v == 3 then error("oops") end
            if v == 4 then while true do end end
            if v == 5 then original(v) error("after") end
            return nil
        end)
        game.hook(b + 0x2000, "v(i)", function(original, v)
            if v ~= 0 then original(v) end
        end)

        local cb = game.callback("i(if)", function(v, f)
            if v == 1 then error("in callback") end
            return v + f
        end)
        assert(cb == b + 0xf020)

        game.hook(b + 0x3000, "i(i)", function(original, v) return original(v) end)
        local S = require("@struct")({ S = { vtable = 0x480, methods = { m = "0x3000 s32()" }, virtuals = { v = "0x10 S*(u8)" } } }).S
        mem.write("u64", b + 0x490, b + 0x4000)
        assert(not pcall(function() S.m:before(print) end), "a hook with another signature")
        S.v:before(function(self, n) assert(self == S(self) and n == 0xfe) print("before") end)
        S.v:after(function(self, n, result) return if result then nil else self end)
        local O = require("@struct")({ O = { vtable = 0x600, own = { o = "0x3100 void()" } }, P = { base = "O", vtable = 0x480 } })
        O.P.o:before(function(self) assert(self == O.P(self)) print("own") end)

        local settings = game.settings({
            "Things",
            { "quick", true, name = "Quick", info = "So quick" },
            { "speed", 4, min = 0, max = 10, step = 0.5 },
            { "mode", "b", options = { "a", "b", "c" } },
        })
        assert(settings.quick == true and settings.speed == 7.5 and settings.mode == "b")
        assert(not pcall(function() return settings.none end) and not pcall(function() settings.quick = 1 end))
        assert(not pcall(game.settings, { { "bad", 20, min = 0, max = 10 } }))
        assert(not pcall(game.settings, { { "bad", "d", options = { "a" } } }))
        game.onFrame(function()
            if settings.mode == "c" then print("live", settings.quick, settings.speed) end
        end)

        local on = false
        game.onFrame(function()
            overlay.window("W", function()
                overlay.text("hi")
                if overlay.button("B") then print("clicked") end
                local was = on
                on = overlay.checkbox("C", on)
                if on ~= was then print("checked", on) end
                overlay.section("S", function()
                    local n, r, g, b, a = overlay.number("N", 2, 0.5), overlay.color("K", 1, 2, 3, 4)
                    local i = overlay.integer("I", 7)
                    if i ~= 7 then print("integer", i) end
                    print("typed", overlay.input("T", "a"))
                    if n ~= 2 then print("number", n, r, g, b, a) end
                end)
            end)
        end)
        local frames = 0
        game.onFrame(function()
            frames += 1
            if frames == 2 then error("bad frame") end
        end)
        print("loaded", game.version)
    )lua");
    write_file("good/sub/other.luau", "assert(require('../seven') == require('./../seven')) return { value = require('./deep/six') + 1 }");
    write_file("good/sub/deep/six.luau", "\xEF\xBB\xBFreturn 6");
    write_file("good/seven.luau", "return 7");
    write_file("half/main.luau", R"lua(
        game.hook(game.base + 0x7000, "i(i)", function() return 1 end)
        game.onFrame(function() print("half runs") end)
        local function fail() error("half way") end
        fail()
    )lua");
    write_file("errors/main.luau", R"lua(
        game.hook(game.base + 0x7100, "i(i)", function(original, v)
            if v == 1 then return "text" end
            assert(not pcall(overlay.window, "W", print))
            original("text")
        end)
        local Number = { size = 4, fields = { n = "0x0 u32" } }
        function Number.coerce(value)
            if type(value) ~= "number" then return value end
            local at = mem.temp(4)
            mem.write("u32", at, value)
            return at
        end
        local Holder = require("@struct")({ Number = Number, Holder = { size = 8, fields = { number = "0x4 Number" } } }).Holder.new()
        Holder.number = 7
        assert(Holder.number.n == 7 and not pcall(function() Holder.number = "7" end))
        local Broken = require("@struct")({ Broken = { fields = { a = "0x0 s33", b = "0xs32" }, methods = { f = "0x100 void()" } } }).Broken
        local good, problem = pcall(function() return Broken(game.base).a end)
        assert(not good and string.find(problem, "Broken.a: no type s33", 1, true), problem)
        good, problem = pcall(function() return Broken(game.base).b end)
        assert(not good and string.find(problem, "Broken.b: not a field: 0xs32", 1, true), problem)
        assert(not pcall(Broken.f) and not pcall(Broken, nil) and not pcall(Broken, 0))
        assert(not pcall(game.settings, { { "a", 0.5, min = 0, max = 3 } }) and not pcall(game.settings, { { "a", true }, { "a", true } }))
        game.onFrame(function()
            for _, title in { "One", "Two" } do
                overlay.window(title, function()
                    for i = 1, 2 do
                        if overlay.button("Same") then print("same", title, i) end
                    end
                end)
            end
        end)
    )lua");
    write_file("good/loop.luau", "return require('./loop')");
    write_file("syntax/main.luau", "local = 1");
    write_file("slow/main.luau", "while true do pcall(function() while true do end end) end");
    write_file("second/main.luau", R"lua(
        assert(rawget(_G, "leak") == nil)
        game.hook(game.base + 0x1000, "i(i)", function(original, v) return original(v) end)
        assert(not pcall(game.hook, game.base + 0x1000, "v(p)", print))
    )lua");

    write_file("scoped/quiet.luau", "counted = 1");
    write_file("scoped/main.luau", R"lua(
        assert(require("./quiet") == true)
        for _ = 1, 2 do
            assert(not pcall(mem.read, "u63", 0) and not pcall(mem.read, 8, 0))
        end
        assert(game.run(function(a, b) return b, a end, 1, 2) == 2 and game.run(error, "run failed") == nil)

        local scope = game.scope()
        local function nested(a, b)
            assert(scope:get() == 1 and scope:with(nil, scope.get, scope) == nil and scope:with(2, scope.get, scope) == 2)
            assert(scope:get() == 1)
            return a + b
        end
        assert(scope:get() == nil and scope:with(1, nested, 2, 3) == 5 and scope:get() == nil)
        assert(not pcall(scope.with, scope, 1, error, "x") and scope:get() == nil and game.scope():get() == nil)

        -- 1 runs the other inside its original, on another thread; what is returned is the temporary's place
        game.hook(game.base + 0x6000, "i(i)", function(original, v)
            local temp, other = mem.temp(16), mem.temp(16)
            assert(other == temp + 16 and mem.read("u32", temp) == 0 and scope:get() == nil)
            mem.write("u32", temp, 7)
            if v == 1 then
                scope:with(true, function()
                    original(v)
                    assert(scope:get())
                end)
            end
            return temp - game.base
        end)
        game.hook(game.base + 0x6100, "V()", function(original) return original() * 2 end)

        local V = require("@struct")({ V = {
            fields = { two = "0x10 vec2", three = "0x18 vec3" },
            functions = { first = "0x100 u64(vec3* at, u32 zero)", during = "0x6200 u32(u32 a)" },
        } }).V
        local v = V(mem.alloc(0x30))
        v.two, v.three = vector.create(1, 2, 0), vector.create(3, 4, 5)
        assert(v.two == vector.create(1, 2, 0) and v.three == vector.create(3, 4, 5))
        assert(mem.read("f32", V.first(vector.create(7, 8, 9), 0) + 8) == 9)

        local inside = game.scope()
        V.during:during(inside, function(a) return a + 1 end)
        V.during:replace(function(original, a) return inside:get() * 10 end)
    )lua");

    const std::string mods = g_mods.string();
    mk_host host{};
    host.version = "1.0";
    host.base = kBase;
    host.mods_dir = mods.c_str();
    static std::string saved;
    host.load_setting = [](void*, const char* key, char* text, size_t size) {
        std::snprintf(text, size, "%s", key == std::string("good.speed") ? "7.4" : "gone");  // not a step; not a value
        return int(key != std::string("good.quick"));
    };
    host.save_setting = [](void*, const char* key, const char* text) { saved += std::string(key) + "=" + text + " "; };
    host.timeout_ms = 100;
    host.libs = kModkitLibs;
    host.lib_count = sizeof kModkitLibs / sizeof *kModkitLibs;
    host.log = host_log, host.map = host_map, host.call = host_call, host.hook = host_hook;
    host.alloc = host_alloc, host.callback = host_callback;
    mk_state* s = mk_create(&host);

    CHECK(mk_load(s, "good"));
    CHECK(g_log.find("[good] loaded 1.0") != g_log.npos);
    CHECK(!mk_load(s, "syntax") && !mk_load(s, "missing"));
    CHECK(!mk_load(s, "slow") && g_log.find("ran for too long") != g_log.npos);
    CHECK(mk_load(s, "second"));
    CHECK(g_hooked.size() == 6);  // a callback, and two mods on one function share its slot

    auto hook = [&](int slot, uint64_t v, uint64_t* out) {
        mk_regs r{};
        r.x[0] = v;
        g_originals = 0;
        const int changed = mk_on_hook(s, slot, &r, original, nullptr);
        *out = r.x[0];
        return changed;
    };
    uint64_t out;
    CHECK(hook(0, 1, &out) == 1 && out == 50 && g_originals == 0);  // answered for it
    CHECK(hook(0, 2, &out) == 1 && out == 31 && g_originals == 1);  // changed its argument and result
    for (uint64_t v : {3, 4, 5, 6}) {                               // error, too slow, error after it, no result
        hook(0, v, &out);
        CHECK(out == v * 10 && g_originals == 1);
    }
    // while one thread's original waits for another, that one runs its own hook
    mk_regs outer{};
    outer.x[0] = 2;
    const auto waits = [](void* user, mk_regs* regs) {
        std::thread([user] {
            mk_regs inner{};
            inner.x[0] = 6;
            mk_on_hook(static_cast<mk_state*>(user), 0, &inner, original, nullptr);
            CHECK(inner.x[0] == 60);
        }).join();
        regs->x[0] = 8;
    };
    CHECK(mk_on_hook(s, 0, &outer, waits, s) == 1 && outer.x[0] == 9);

    CHECK(mk_load(s, "scoped"));
    mk_regs first{}, again{};
    first.x[0] = 1, again.x[0] = 2;
    static uint64_t inner_place = 0;
    const auto elsewhere = [](void* user, mk_regs*) {
        std::thread([user] {
            mk_regs inner{};
            mk_on_hook(static_cast<mk_state*>(user), 6, &inner, original, nullptr);
            inner_place = inner.x[0];
        }).join();
    };
    CHECK(mk_on_hook(s, 6, &first, elsewhere, s) == 1 && mk_on_hook(s, 6, &again, original, nullptr) == 1);
    CHECK(first.x[0] == again.x[0] && inner_place && inner_place != first.x[0]);

    mk_regs moved{};
    const float at[3] = {1, 2, 3};
    for (int k = 0; k < 3; k++) std::memcpy(&moved.v[k], &at[k], 4);
    CHECK(mk_on_hook(s, 7, &moved, [](void*, mk_regs*) {}, nullptr) == 4);
    for (int k = 0; k < 3; k++) {
        float twice;
        std::memcpy(&twice, &moved.v[k], 4);
        CHECK(twice == 2 * at[k]);
    }

    mk_regs whole{};
    whole.x[0] = 4;
    CHECK(mk_on_hook(s, 8, &whole, original, nullptr) == 1 && whole.x[0] == 50);
    CHECK(g_log.find("[scoped] error: run failed") != g_log.npos);

    // A thread that ended leaves its memory to the next one
    uint64_t places[2];
    for (uint64_t& place : places)
        std::thread([&] {
            mk_regs inner{};
            mk_on_hook(s, 6, &inner, original, nullptr);
            place = inner.x[0];
        }).join();
    CHECK(places[0] == places[1]);

    mk_frame(s);
    mk_time times[8];
    const size_t timed = mk_times(s, times, 8);
    CHECK(std::any_of(times, times + timed, [](const mk_time& t) { return !std::strcmp(t.mod, "scoped") && t.ms > 0; }));

    mk_regs r{};
    const float half = 0.5f;
    r.x[0] = 2;
    std::memcpy(&r.v[0], &half, 4);
    auto nothing = [](void*, mk_regs* regs) { regs->x[0] = 0; };
    CHECK(mk_on_hook(s, 2, &r, nothing, nullptr) == 1 && r.x[0] == 2);
    r.x[0] = 1;
    CHECK(mk_on_hook(s, 2, &r, nothing, nullptr) == 0 && r.x[0] == 0 && g_log.find("in callback") != g_log.npos);
    CHECK(hook(1, 0, &out) == 0 && g_originals == 0);  // left out
    CHECK(hook(1, 7, &out) == 0 && g_originals == 1 && out == 70);

    // a class's virtual: only its own objects
    const uint64_t vtable = kBase + 0x480, self = kBase + 0x5000;
    r.x[0] = self, r.x[1] = 0x1fe;
    mk_on_hook(s, 4, &r, nothing, nullptr);
    CHECK(r.x[0] == 0 && g_log.find("before") == g_log.npos);
    r.x[0] = self;
    mk_on_hook(s, 5, &r, nothing, nullptr);
    CHECK(g_log.find("own") == g_log.npos);
    std::memcpy(&g_memory[0x5000], &vtable, 8);
    r.x[0] = self, r.x[1] = 0x1fe;
    CHECK(mk_on_hook(s, 4, &r, nothing, nullptr) == 1 && r.x[0] == self && g_log.find("before") != g_log.npos);
    r.x[0] = self;
    mk_on_hook(s, 5, &r, nothing, nullptr);
    CHECK(g_log.find("own") != g_log.npos);

    mk_frame(s), mk_frame(s), mk_frame(s);
    CHECK(g_log.find("bad frame") == g_log.rfind("bad frame"));  // off after its error; the other goes on
    CHECK(mk_has_ui(s));
    mk_ui ui{};
    static std::string drawn;
    ui.begin = [](void*, const char* t, const char*) { drawn += std::string("<") + t; };
    ui.end = [](void*) { drawn += ">"; };
    ui.text = [](void*, const char* t) { drawn += t; };
    ui.button = [](void*, const char* t, const char*) { return drawn += t, 1; };
    ui.checkbox = [](void*, const char* t, const char*, int v) { return drawn += t + std::to_string(v), 1; };
    ui.section = [](void*, const char* t, const char*) { return drawn += t, 1; };
    ui.end_section = [](void*) { drawn += "/"; };
    ui.number = [](void*, const char*, const char*, double* v, double step, int whole) { return drawn += whole ? "I" : "N", *v += step, 1; };
    ui.color = [](void*, const char*, const char*, double* c) { return drawn += "K", c[3] = 5, 1; };
    ui.input = [](void*, const char*, const char*, char* text, size_t size) { return drawn += "T", std::snprintf(text + std::strlen(text), size - 1, "b"), 1; };
    mk_draw_ui(s, &ui);
    CHECK(drawn == "<WhiBC0S/>");  // not open before
    ui.button = [](void*, const char* t, const char*) { return drawn += t, 0; };
    drawn.clear(), mk_frame(s);
    mk_draw_ui(s, &ui), mk_draw_ui(s, &ui);  // the second from what the first made it
    CHECK(drawn == "<WhiBC1SNKIT/><WhiBC1SNKIT/>");
    mk_frame(s);
    CHECK(g_log.find("typed a\n") != g_log.npos && g_log.find("typed abb") != g_log.npos);
    CHECK(g_log.find("number 3 1 2 3 5") != g_log.npos && g_log.find("integer 9") != g_log.npos);
    ui.section = [](void*, const char*, const char*) { return 0; };
    drawn.clear(), mk_draw_ui(s, &ui);
    CHECK(drawn.find('N') == drawn.npos);
    mk_frame(s), mk_frame(s);
    CHECK(g_log.find("[good] clicked") == g_log.rfind("[good] clicked") && g_log.find("[good] clicked") != g_log.npos);
    CHECK(g_log.find("[good] checked true") != g_log.npos);

    CHECK(mk_setting_count(s) == 4);  // none of the bad ones
    const mk_setting mode = mk_get_setting(s, 3);
    CHECK(mode.kind == MK_CHOICE && mode.option_count == 3 && mode.value == 1 && mode.options[2] == std::string("c"));
    CHECK(mk_get_setting(s, 0).kind == MK_HEADING && mk_get_setting(s, 1).info == std::string("So quick"));
    mk_set_setting(s, 0, 1), mk_set_setting(s, 1, 0), mk_set_setting(s, 2, 99), mk_set_setting(s, 3, 2);
    CHECK(saved == "good.quick=0 good.speed=10 good.mode=c ");
    mk_frame(s);
    CHECK(g_log.find("[good] live false 10") != g_log.npos);

    // What failed while it loaded does nothing; an error says where it was, once
    CHECK(!mk_load(s, "half") && g_log.find("half way\n    half/main") != g_log.npos && mk_load(s, "errors"));
    CHECK(hook(int(g_hooked.size()) - 2, 5, &out) == 0 && out == 50);
    const int errors = int(g_hooked.size()) - 1;
    for (int k = 0; k < 2; k++) CHECK(hook(errors, 1, &out) == 0 && out == 10 && hook(errors, 2, &out) == 0 && out == 20);
    for (const char* text : {"a hook returned a string, an integer expected", "argument 1 is a string, an integer expected"})
        CHECK(g_log.find(text) != g_log.npos && g_log.find(text) == g_log.rfind(text));
    // Labels that are there twice, in windows that have the same
    static std::string clicked;
    ui.section = [](void*, const char*, const char*) { return 0; };
    ui.checkbox = [](void*, const char*, const char*, int) { return 0; };
    ui.button = [](void*, const char*, const char* id) { return int(id == std::string("errors/Two/Same#1")); };
    mk_frame(s), mk_draw_ui(s, &ui), mk_frame(s), mk_frame(s);
    CHECK(g_log.find("half runs") == g_log.npos && g_log.find("same Two 2") != g_log.npos && g_log.find("same") == g_log.rfind("same"));

    // Loaded again: what it registered goes, and what it keeps and its place among the hooks stay
    const auto write_again = [](const char* version) {
        write_file("again/part.luau", (std::string("return ") + version).c_str());
        write_file("again/main.luau", R"lua(
            local part, kept = require("./part"), game.keep("kept", { loads = 0 })
            kept.loads += 1
            game.hook(game.base + 0x7200, "i(i)", function(original, v) return original(v) + part * 1000 end)
            if part == 2 then game.hook(game.base + 0x7400, "i(i)", function() return 7 end) end
            game.settings({ { "s" .. part, true } })
            local function dead() print("from", part) end
            kept.run, kept.wasLoaded = game.run, kept.f and game.isLoaded(kept.f)
            assert(kept.f == nil or not kept.wasLoaded and (game.run(kept.f) or true))
            kept.f = dead
            game.onFrame(function() print("frame", part, kept.loads) end)
            game.onUnload(function() print("unload", part, kept.loads) end)
            if part == 3 then error("part 3") end
        )lua");
    };
    write_again("1");
    write_file("after/main.luau", R"lua(game.hook(game.base + 0x7200, "i(i)", function(original, v) return original(v) * 2 end))lua");
    CHECK(mk_load(s, "again") && mk_load(s, "after"));
    const int both = int(g_hooked.size()) - 1;
    const size_t settings = mk_setting_count(s);
    CHECK(hook(both, 5, &out) == 1 && out == 1100);  // (5 * 10) * 2 + 1000
    write_again("2 2");
    CHECK(!mk_load(s, "again") && g_log.find("again/part.luau:1:") != g_log.npos);
    CHECK(hook(both, 5, &out) == 1 && out == 1100 && g_log.find("unload") == g_log.npos);
    write_again("2");
    // while a hook of what it was runs
    struct Inside {
        mk_state* s;
        bool loaded;
    } inside{s, false};
    mk_regs during{};
    during.x[0] = 5;
    mk_on_hook(s, both, &during, [](void* user, mk_regs* regs) {
        auto* in = static_cast<Inside*>(user);
        in->loaded = mk_load(in->s, "again");
        regs->x[0] *= 10;
    }, &inside);
    CHECK(inside.loaded && during.x[0] == 1100 && g_log.find("unload 1 1") != g_log.npos);
    CHECK(hook(both, 5, &out) == 1 && out == 2100 && mk_setting_count(s) == settings);
    CHECK(g_hooked.back() == kBase + 0x7400 && hook(int(g_hooked.size()) - 1, 5, &out) == 1 && out == 7);
    g_log.clear(), mk_frame(s);
    CHECK(g_log.find("frame 2 2") != g_log.npos && g_log.find("frame 1") == g_log.npos && g_log.find("from 1") == g_log.npos);
    write_again("3");
    CHECK(!mk_load(s, "again") && hook(both, 5, &out) == 1 && out == 100);
    write_again("4");
    g_log.clear();
    CHECK(mk_load(s, "again") && hook(both, 5, &out) == 1 && out == 4100 && g_log.find("unload 3 3") != g_log.npos);
    CHECK(mk_get_setting(s, 999).name == std::string());
    std::atomic<bool> done = false;
    std::atomic<int> wrong = 0;
    std::vector<std::thread> threads;
    for (int k = 0; k < 3; k++)
        threads.emplace_back([&] {
            while (!done) {
                mk_regs regs{};
                regs.x[0] = 5;
                mk_on_hook(s, both, &regs, [](void*, mk_regs* r) { std::this_thread::yield(), r->x[0] *= 10; }, nullptr);
                wrong += regs.x[0] != 100 && regs.x[0] != 4100;  // without it, as it is loaded, or with
            }
        });
    for (int k = 0; k < 30; k++) CHECK(mk_load(s, "again"));
    done = true;
    for (std::thread& t : threads) t.join();
    CHECK(!wrong);

    mk_destroy(s);

    // game.data: as the host had it, saved when it changed; the same table when loaded again
    write_file("kept/main.luau", R"lua(
        local d = game.data
        assert(not pcall(function() game.data = {} end))
        if d.count == 2 then
            assert(d.list[1] == 1 and d.list[2] == "a" and d.list[3] == true and d.nested.x == 1.5 and d.text == "é")
            assert(d.gone == nil and d.pair == "\u{1F600}")
            d.count, d.new, d.empty, d["a\0b"] = 3, "é\n\"", {}, 1
        else
            assert(d.count == 3 and d.new == "é\n\"" and d["a\0b"] == 1)
            d.reloaded = true
        end
    )lua");
    write_file("broken/main.luau", "game.data.x = 1");
    write_file("unsaved/main.luau", "game.data.f = print");
    static std::vector<std::pair<std::string, std::string>> data_saved;
    host.load_data = [](void*, const char* mod, char* text, size_t size) -> size_t {
        const std::string has = !std::strcmp(mod, "kept")     ? R"({"count": 2, "gone": null, "list": [1, "a", true], "nested": {"x": 1.5}, "pair": "😀", "text": "é"})"
                                : !std::strcmp(mod, "broken") ? "{oops"
                                                              : "";
        if (size) std::memcpy(text, has.data(), std::min(size, has.size()));
        return has.size();
    };
    host.save_data = [](void*, const char* mod, const char* text, size_t size) { data_saved.emplace_back(mod, std::string(text, size)); };
    s = mk_create(&host);
    CHECK(mk_load(s, "kept") && mk_load(s, "broken") && mk_load(s, "unsaved"));
    CHECK(g_log.find("[broken] error: its game.data could not be read") != g_log.npos);
    mk_save(s);
    CHECK(data_saved.size() == 1 && data_saved[0].first == "kept");
    CHECK(data_saved[0].second == R"({"a\u0000b":1,"count":3,"empty":{},"list":[1,"a",true],"nested":{"x":1.5},"new":"é\n\"","pair":"😀","text":"é"})");
    CHECK(g_log.find("[unsaved] error: its game.data was not saved: it has a function") != g_log.npos);
    mk_save(s);
    CHECK(data_saved.size() == 1);  // the same
    CHECK(mk_load(s, "kept"));
    mk_save(s);
    CHECK(data_saved.size() == 2 && data_saved[1].second.find("\"reloaded\":true") != std::string::npos);
    mk_destroy(s);

    // What one mod may have
    write_file("greedy/main.luau", R"lua(
        assert(not pcall(function()
            local held = {}
            for i = 1, 100 do held[i] = string.rep("x", 100000 + i) end
        end), "no limit of Lua's memory")
        assert(not pcall(buffer.create, 0x300000) and not pcall(table.create, 0x100000))

        for _ = 1, 16 do mem.alloc(0x10000) end
        assert(not pcall(mem.alloc, 16), "no limit of the game's memory")

        for _ = 1, 998 do game.onUnload(print) end
        game.hook(game.base + 0x100, "v()", print)
        game.onFrame(print)
        assert(not pcall(game.hook, game.base + 0x200, "v()", print) and not pcall(game.callback, "v()", print))
        assert(not pcall(game.onFrame, print) and not pcall(game.onUnload, print))
        print("limits hold")
        local all = {}
        while true do all[#all + 1] = string.rep("y", 50000 + #all) end
    )lua");
    write_file("modest/main.luau", R"lua(
        mem.alloc(0x10000)
        game.onFrame(function()
            overlay.window("w", function()
                local n = 0
                assert(not pcall(function() while true do overlay.text("t") n += 1 end end) and n == 9999)
            end)
            print("windows")
        end)
        game.onFrame(function() print("has", #string.rep("z", 800000)) end)
    )lua");
    g_log.clear(), g_hooked.clear();
    host.memory = 1 << 20;
    host.timeout_ms = 2000;
    host.alloc = [](void*, uint64_t) { return kBase + 0x8000; };
    s = mk_create(&host);
    CHECK(!mk_load(s, "greedy") && g_log.find("limits hold") != g_log.npos && g_log.find("more than 1 MB in use") != g_log.npos);
    CHECK(mk_load(s, "modest") && g_hooked.size() == 1);
    for (int k = 0; k < 10; k++) mk_frame(s);
    CHECK(g_log.find("has 800000") != g_log.npos && g_log.find("windows") != g_log.npos && g_log.find("[modest] error") == g_log.npos);
    mk_destroy(s);
    std::filesystem::remove_all(g_mods);
    std::puts("ok");
}
