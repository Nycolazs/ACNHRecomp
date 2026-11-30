// The x86-64 microarchitecture level of this CPU (the psABI's levels), for the builds of the player and the game's
// library: x86-64-v3 (AVX2, FMA, BMI1/2, F16C, LZCNT, MOVBE: Intel Haswell, AMD Zen and newer) where the CPU has it,
// x86-64-v2 (SSE4.2, SSSE3, POPCNT, CX16: Intel Nehalem, AMD Bulldozer and newer, the Ivy Bridge of ACNHRecomp #46)
// otherwise. Header only, read with cpuid: the launcher (cpu_check.cpp), the preparation (gamelib.cpp), the player
// (game_folder.cpp, cpu_guard.cpp). Every function is static: an inline one is a single copy for the whole program,
// and the linker may keep the one of a file built for x86-64-v3, which cpu_guard.cpp would then run on any CPU.
#pragma once

#include <cstdlib>
#include <cstring>

#if defined(__x86_64__) || defined(_M_X64)
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

namespace nx::x86 {

// 0: not an x86-64 CPU (ARM: the levels do not apply); 1: below x86-64-v2; 2; 3.
constexpr int kNotX86 = 0, kV1 = 1, kV2 = 2, kV3 = 3;

#if defined(__x86_64__) || defined(_M_X64)
namespace detail {
static inline void cpuid(unsigned leaf, unsigned sub, unsigned r[4]) {
#if defined(_MSC_VER)
    int v[4];
    __cpuidex(v, int(leaf), int(sub));
    for (int i = 0; i < 4; ++i) r[i] = unsigned(v[i]);
#else
    __cpuid_count(leaf, sub, r[0], r[1], r[2], r[3]);
#endif
}
static inline unsigned long long xgetbv0() {
#if defined(_MSC_VER)
    return _xgetbv(0);
#else
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return (unsigned long long)hi << 32 | lo;
#endif
}
}  // namespace detail

// The first feature of `level` this CPU lacks (its usual name: "SSE4.2", "AVX2", ...), nullptr when it has them all.
static inline const char* missing(int level) {
    using detail::cpuid;
    unsigned r[4];
    cpuid(0, 0, r);
    const unsigned max = r[0];
    cpuid(0x80000000u, 0, r);
    const unsigned max_ext = r[0];
    cpuid(1, 0, r);
    const unsigned ecx1 = r[2];
    unsigned ecx81 = 0;
    if (max_ext >= 0x80000001u) cpuid(0x80000001u, 0, r), ecx81 = r[2];
    if (level >= kV2) {
        if (!(ecx1 >> 0 & 1)) return "SSE3";
        if (!(ecx1 >> 9 & 1)) return "SSSE3";
        if (!(ecx1 >> 19 & 1)) return "SSE4.1";
        if (!(ecx1 >> 20 & 1)) return "SSE4.2";
        if (!(ecx1 >> 23 & 1)) return "POPCNT";
        if (!(ecx1 >> 13 & 1)) return "CMPXCHG16B";
        if (!(ecx81 >> 0 & 1)) return "LAHF/SAHF";
    }
    if (level >= kV3) {
        // AVX needs the OS to keep the YMM registers (OSXSAVE, and XCR0's SSE and AVX state)
        if (!(ecx1 >> 28 & 1) || !(ecx1 >> 27 & 1) || (detail::xgetbv0() & 6) != 6) return "AVX";
        if (!(ecx1 >> 12 & 1)) return "FMA";
        if (!(ecx1 >> 29 & 1)) return "F16C";
        if (!(ecx1 >> 22 & 1)) return "MOVBE";
        if (max < 7) return "AVX2";
        cpuid(7, 0, r);
        if (!(r[1] >> 5 & 1)) return "AVX2";
        if (!(r[1] >> 3 & 1)) return "BMI1";
        if (!(r[1] >> 8 & 1)) return "BMI2";
        if (!(ecx81 >> 5 & 1)) return "LZCNT";
    }
    return nullptr;
}

// This CPU's level, at most `cap` ("2", "1"; nullptr or anything else: no cap)
static inline int detect(const char* cap) {
    const int l = !missing(kV3) ? kV3 : !missing(kV2) ? kV2 : kV1;
    return cap && cap[0] >= '1' && cap[0] < '0' + l && cap[1] == 0 ? cap[0] - '0' : l;
}
// This CPU's level, found once; NX_CPU_LEVEL=2 (or 1) in the environment caps it, to try the x86-64-v2 path on a newer
// CPU.
static inline int host() {
    static const int level = [] {
#if defined(_MSC_VER)
        char* v = nullptr;
        size_t n = 0;
        if (_dupenv_s(&v, &n, "NX_CPU_LEVEL") != 0) v = nullptr;
        const int l = detect(v);
        std::free(v);
        return l;
#else
        return detect(std::getenv("NX_CPU_LEVEL"));
#endif
    }();
    return level;
}
#else
static inline const char* missing(int) { return nullptr; }
static inline int detect(const char*) { return kNotX86; }
static inline int host() { return kNotX86; }
#endif

// "x86-64-v2" for 2 (what a game folder's game/<platform>/cpu.txt says), "" for other values
static inline const char* name(int level) {
    return level == kV1 ? "x86-64" : level == kV2 ? "x86-64-v2" : level == kV3 ? "x86-64-v3" : "";
}
// The level a name gives, 0 when it is none of them
static inline int parse(const char* s) {
    if (!s) return 0;
    for (int l = kV1; l <= kV3; l++)
        if (std::strcmp(s, name(l)) == 0) return l;
    if (std::strcmp(s, "v2") == 0) return kV2;
    if (std::strcmp(s, "v3") == 0) return kV3;
    return 0;
}

}  // namespace nx::x86
