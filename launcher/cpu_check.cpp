// The packages carry two players: acnh, built for x86-64-v3 (AVX2, FMA, BMI1/2, F16C, LZCNT, MOVBE: /arch:AVX2,
// -march=x86-64-v3), and acnh_compat, built for x86-64-v2 (SSE4.2, POPCNT: CMake's NX_X86_LEVEL=v2), for the CPUs
// without AVX2 (ACNHRecomp #46). The game folder's library is built at the level of the CPU that prepares it
// (gamelib.cpp). On a CPU below x86-64-v2 neither runs: they would stop at the first such instruction (0xc000001d on
// Windows). The launcher itself is built without any of it (launcher.cmake), so it can say why instead.
#include "launcher.h"

#include "x86_level.h"

namespace launcher {

const char* cpu_missing_feature() {
    const int level = nx::x86::host();
    if (level == nx::x86::kNotX86 || level >= nx::x86::kV2) return nullptr;
    const char* m = nx::x86::missing(nx::x86::kV2);
    return m ? m : "SSE4.2";  // capped by NX_CPU_LEVEL=1
}

}  // namespace launcher
