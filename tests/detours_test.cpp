// The mods' hooks (runtime/src/detours.cpp) on functions as the recompiler writes them: no game code.
#include <cstdio>
#include <cstdlib>

#include <nx/runtime.h>

#include "mods.h"

bool nx_detour(nx::CPU& c, uint64_t pc);

namespace {

constexpr uint64_t kBase = 0x40000000;
uint8_t t_hooked[2];

#define CHECK(x) ((x) ? void() : (std::printf("failed: %s, line %d\n", #x, __LINE__), std::exit(1)))

// Their first line is the one prepare/recomp/recomp_test.cpp checks
void t_00000010(nx::CPU& c) {
    if (t_hooked[0] && nx_detour(c, kBase + 0x10ull)) [[unlikely]] return;
    c.x[0] += 1;
}
void t_00000020(nx::CPU& c) {  // calls itself while x1 is not 0
    if (t_hooked[1] && nx_detour(c, kBase + 0x20ull)) [[unlikely]] return;
    c.x[0] += 10;
    if (c.x[1]) c.x[1]--, t_00000020(c);
}

const nx::FuncEntry kFuncs[] = {{0x10, t_00000010}, {0x20, t_00000020}};
nx::ModuleInfo g_info{};
nx::LoadedModule g_module{&g_info, kBase, 0x100};

int g_calls = 0, g_slot = 0;

void around(nx::CPU& c, uint64_t address, nx::Fn original, int slot) {
    g_calls++, g_slot = slot;
    nx::call_past_detour(c, address, original);
    c.x[0] += 1000;
}

void instead(nx::CPU& c, uint64_t, nx::Fn, int) { c.x[0] = 7; }

uint64_t run(nx::Fn fn, uint64_t times = 0) {
    static nx::CPU c;
    c.x[0] = 0, c.x[1] = times, g_calls = 0;
    fn(c);
    return c.x[0];
}

}  // namespace

const nx::LoadedModule* nx::module_at(uint64_t address) {
    return address - g_module.base < g_module.size ? &g_module : nullptr;
}

int main() {
    g_info.funcs = kFuncs, g_info.func_count = 2, g_info.hooked = t_hooked;
    CHECK(run(t_00000010) == 1);

    CHECK(!nx::set_detour(kBase + 0x14, around, 0) && !nx::set_detour(kBase + 0x30, around, 0));  // no function starts there
    CHECK(!nx::set_detour(kBase + 0x1000, around, 0));                                            // no module
    CHECK(!t_hooked[0] && !t_hooked[1]);

    CHECK(nx::set_detour(kBase + 0x10, around, 3) && t_hooked[0] && !t_hooked[1]);
    CHECK(run(t_00000010) == 1001 && g_calls == 1 && g_slot == 3);
    CHECK(run(t_00000010) == 1001 && g_calls == 1);  // the next call is hooked again
    CHECK(run(t_00000020) == 10 && g_calls == 0);

    CHECK(nx::set_detour(kBase + 0x20, around, 4));
    CHECK(run(t_00000020, 2) == 3030 && g_calls == 3 && g_slot == 4);  // also the calls the original makes to itself

    CHECK(nx::set_detour(kBase + 0x20, instead, 5));  // a mod loaded again
    CHECK(run(t_00000020, 2) == 7 && run(t_00000010) == 1001);
    std::puts("ok");
}
