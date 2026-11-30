// nx_fma and nx_fmaf, the std::fma of code built at x86-64-v2 (prepare/gamelib/soft_fma.c, soft_fma.h). Known results first: ties and
// double roundings, subnormals, zeros, overflow and NaN. Then, on a CPU with FMA, against its instructions over
// random operands: any bits, near exponents, short significands (exact products, ties) and near cancellations.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <limits>
#include <type_traits>

#include "soft_fma.h"
#include "x86_level.h"

namespace {

int g_failed = 0;

bool same(double a, double b) { return (a != a && b != b) || std::memcmp(&a, &b, sizeof a) == 0; }
bool same(float a, float b) { return (a != a && b != b) || std::memcmp(&a, &b, sizeof a) == 0; }

template <class F>
void check(F x, F y, F z, F got, F want) {
    if (same(got, want)) return;
    if (g_failed++ < 20)
        std::printf("FAIL: %s %a * %a + %a = %a, not %a\n", sizeof(F) == 4 ? "fmaf" : "fma", double(x), double(y),
                    double(z), double(got), double(want));
}
void f(float x, float y, float z, float want) { check(x, y, z, nx_fmaf(x, y, z), want); }
void d(double x, double y, double z, double want) { check(x, y, z, nx_fma(x, y, z), want); }

__attribute__((target("fma"))) float hw(float x, float y, float z) {
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(x), _mm_set_ss(y), _mm_set_ss(z)));
}
__attribute__((target("fma"))) double hw(double x, double y, double z) {
    return _mm_cvtsd_f64(_mm_fmadd_sd(_mm_set_sd(x), _mm_set_sd(y), _mm_set_sd(z)));
}

uint64_t random64() {
    static uint64_t s = 88172645463325252ull;
    s ^= s << 13, s ^= s >> 7, s ^= s << 17;
    return s;
}

}  // namespace

int main() {
    const float inff = std::numeric_limits<float>::infinity(), nanf = std::numeric_limits<float>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity(), nan = std::numeric_limits<double>::quiet_NaN();
    f(2, 3, 4, 10), f(0, 5, -0.0f, 0), f(-0.0f, 5, -0.0f, -0.0f), f(1, 1, -1, 0);
    f(inff, 0, 1, nanf), f(inff, 1, -inff, nanf), f(0x1p127f, 2, -inff, -inff), f(0x1p127f, 2, 0, inff), f(nanf, 1, 1, nanf);
    // just below half-way between two floats, by less than a double's last bit: rounded twice, it goes to the upper,
    // even one (the second: subnormal floats)
    f(0x1.000002p0f, 0x1.fffffcp-25f, 0x1.000002p0f, 0x1.000002p0f);
    f(0x1.000002p-75f, 0x1.fffffcp-76f, 0x1.00001p-129f, 0x1.00001p-129f);
    f(0x1p-60f, 0x1p-60f, 0x1p-149f, 0x1p-120f);
    f(0x1p-60f, -0x1p-60f, 0, -0x1p-120f);

    d(2, 3, 4, 10), d(0, 5, -0.0, 0), d(-0.0, 5, -0.0, -0.0), d(1, 1, -1, 0);
    d(inf, 0, 1, nan), d(inf, 1, -inf, nan), d(0x1p1023, 2, -inf, -inf), d(0x1p1023, 2, 0, inf), d(nan, 1, 1, nan);
    d(0x1p1023, 2, -0x1p1023, 0x1p1023);  // the product alone overflows
    d(-0x1p-600, 0x1p-600, 0, -0.0), d(0x1p-600, 0x1p-600, -0x1p-1074, -0x1p-1074);
    d(0x1p-1074, 0x1p-1, 0, 0), d(0x1.8p-1074, 1, 0, 0x1p-1073);
    d(0x1p-1022, 0x1.fffffffffffffp-1, 0, 0x1p-1022);  // a subnormal rounded up to the least normal
    // ties, to even: glibc 2.43 without FMA gives the odd ones
    d(-0x1.e54e8p+15, -0x1.040c0a8p-8, 0x1.5c835daeed8c6p+18, 0x1.5cc0fd00a0436p+18);
    d(0x1.80dbbap+20, 0x1.feeb6p-10, 0x1.e1c618b02faa7p+21, 0x1.e2261ba301eeep+21);
    d(0x1.0000000000001p0, 0x1.0000000000001p0, -0x1.0000000000002p0, 0x1p-104);

    // std::fma through soft_fma.h: its overloads' types, and not the C runtime's
    static_assert(std::is_same_v<decltype(std::fma(1.0f, 1.0f, 1.0f)), float>);
    static_assert(std::is_same_v<decltype(std::fma(1.0, 1.0f, 1.0f)), double>);
    static_assert(std::is_same_v<decltype(std::fma(1, 1, 1)), double>);
    check(0x1.000002p0f, 0x1.fffffcp-25f, 0x1.000002p0f, std::fma(0x1.000002p0f, 0x1.fffffcp-25f, 0x1.000002p0f),
          0x1.000002p0f);

    const bool fma3 = nx::x86::host() >= nx::x86::kV3;
    if (!fma3) std::puts("no FMA on this CPU: compared with the known results only");
    for (long i = 0; fma3 && i < 20'000'000; i++) {
        uint32_t u[3];
        uint64_t q[3];
        for (int k = 0; k < 3; k++) u[k] = uint32_t(random64() >> 7), q[k] = random64();
        if (i & 1) {  // near exponents; every other one at the bottom of the range
            const bool low = i & 16;
            for (int k = 0; k < 3; k++) {
                const uint64_t r = random64();
                u[k] = (u[k] & 0x807fffff) | uint32_t(low ? (k < 2 ? 40 + r % 30 : r % 8) : 112 + r % 30) << 23;
                q[k] = (q[k] & 0x800fffffffffffffull) | (low ? (k < 2 ? 480 + r % 40 : r % 8) : 1000 + r % 46) << 52;
            }
        }
        if ((i & 3) == 3)
            for (int k = 0; k < 2; k++) u[k] &= 0xfffff000, q[k] &= ~0x3ffffffull;
        float a[3];
        double b[3];
        std::memcpy(a, u, sizeof a), std::memcpy(b, q, sizeof b);
        if ((i & 7) == 7) a[2] = -(a[0] * a[1]), b[2] = -(b[0] * b[1]);
        f(a[0], a[1], a[2], hw(a[0], a[1], a[2]));
        d(b[0], b[1], b[2], hw(b[0], b[1], b[2]));
    }
    if (g_failed) return std::printf("%d wrong\n", g_failed), 1;
    std::puts("soft_fma_test: ok");
    return 0;
}
