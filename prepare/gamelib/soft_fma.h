// Included before everything else in every file of generated code built at x86-64-v2 (gamelib.cpp: -include;
// CMakeLists.txt: -include or /FI): its std::fma, nx/cpu.h's too, is soft_fma.c's exact one. By names of its own: no
// C runtime or compiler-rt has them, so a library or player linked without soft_fma.c does not link, instead of
// taking another fma. Not for x86-64-v3 code, where std::fma is the instruction.
#ifndef NX_SOFT_FMA_H
#define NX_SOFT_FMA_H

// What declares fma, before the macro below: the headers nx/*.h include, and <math.h>.
#include <immintrin.h>
#include <math.h>

#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <type_traits>

#if defined(_WIN32)
#define NX_SOFT_FMA_API
#else
#define NX_SOFT_FMA_API __attribute__((visibility("hidden")))
#endif
extern "C" NX_SOFT_FMA_API __attribute__((const)) float nx_fmaf(float x, float y, float z) noexcept;
extern "C" NX_SOFT_FMA_API __attribute__((const)) double nx_fma(double x, double y, double z) noexcept;

namespace std {
// std::fma's overloads: float of three floats, else double. Only for std::fma(...): std::fma<float>(...) is not
// replaced, and the generated code and cpu.h do not use it.
template <typename X, typename Y, typename Z>
__attribute__((always_inline)) inline auto nx_soft_fma(X x, Y y, Z z) noexcept {
    if constexpr (is_same_v<X, float> && is_same_v<Y, float> && is_same_v<Z, float>) return ::nx_fmaf(x, y, z);
    else return ::nx_fma(double(x), double(y), double(z));
}
}  // namespace std
#define fma(...) nx_soft_fma(__VA_ARGS__)

#endif
