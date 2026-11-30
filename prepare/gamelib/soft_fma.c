/* The fma and fmaf of generated code built at x86-64-v2, which has no instruction for the guest's fused multiply-adds
 * (std::fma: fmadd, fmla, ...): soft_fma.h sends them here. The C runtimes' are not all exact without FMA: zig's
 * compiler-rt (the Windows DLL) rounds fmaf twice, and glibc's software fma (2.43) rounds some ties to odd. These are,
 * in the round-to-nearest mode the runtime runs in: the results of the FMA instructions (tests/soft_fma_test.cpp),
 * except the sign and payload of a NaN. Those can differ where
 *   - the guest negates an operand that is a NaN (fmsub, fnmadd, fmls, ...): x86-64-v3's instructions with the negation
 *     in them (vfnmadd, ...) leave a NaN's sign as it is; here the negation is an operation of its own, and flips it;
 *   - an infinity times zero is added to a NaN: the instructions give that NaN, these the default one (negative);
 *   - more than one operand is a NaN: which one comes out depends on the form of the instruction (vfmadd132, 213, 231).
 * Hidden: the calls of the library or player it is linked into only. */
#include <stdint.h>

typedef unsigned __int128 u128;

static uint64_t bits(double d) {
    uint64_t u;
    __builtin_memcpy(&u, &d, 8);
    return u;
}
static double from_bits(uint64_t u) {
    double d;
    __builtin_memcpy(&d, &u, 8);
    return d;
}

/* The product is exact in double. Rounding their sum to double and then to float is wrong only when the double is
 * half-way between two floats: its low 29 bits, or others when the float is subnormal. Then the sum is rounded to odd
 * in double first (Boldo and Melquiond: the rounding error, from Knuth's TwoSum, moves an even inexact sum one step
 * towards the exact one), which rounds to float as the exact sum would: 53 bits are more than 2 * 24 + 2. */
__attribute__((visibility("hidden"))) float nx_fmaf(float x, float y, float z) {
    const double a = (double)x * y, b = z, s = a + b;
    uint64_t u = bits(s);
    const uint64_t exp = u >> 52 & 0x7ff;
    if (__builtin_expect((u & 0x1fffffff) != 0x10000000 && exp >= 1023 - 126, 1) || exp == 0x7ff) return (float)s;
    const double t = s - a;
    const double err = (a - (s - t)) + (b - t);
    if (err != 0 && (u & 1) == 0) u += (bits(err) ^ u) >> 63 ? (uint64_t)-1 : 1;
    return (float)from_bits(u);
}

/* x >> n, with a 1 at the bottom when a set bit is lost: what rounding needs to know of them */
static inline u128 shift_jam(u128 x, unsigned n) {
    if (n == 0) return x;
    if (n >= 128) return x != 0;
    return x >> n | ((x << (128 - n)) != 0);
}

/* The significand of a finite nonzero number, as an integer with its top bit at bit 52, times 2^*e */
static inline uint64_t significand(uint64_t u, int* e) {
    const int be = (int)(u >> 52 & 0x7ff);
    const uint64_t m = u & 0xfffffffffffffull;
    if (be) return *e = be - 1075, m | 1ull << 52;
    const int n = __builtin_clzll(m) - 11;
    *e = -1074 - n;
    return m << n;
}

/* In integers: the 106-bit product and z aligned in 128 bits (two above the top of both for the carry), added, and
 * rounded once. */
__attribute__((visibility("hidden"))) double nx_fma(double x, double y, double z) {
    const uint64_t ux = bits(x), uy = bits(y), uz = bits(z);
    const uint64_t inf = 0x7ffull << 52, abs = ~(1ull << 63);
    if ((ux & inf) == inf || (uy & inf) == inf || x == 0 || y == 0) return x * y + z;
    if ((uz & inf) == inf) return z + z; /* also when x * y overflows to the other infinity; a NaN is quieted */

    int ex, ey;
    u128 p = (u128)significand(ux, &ex) * significand(uy, &ey); /* its top bit at 104 or 105 */
    int e = ex + ey;
    const int up = (p >> 105) ? 20 : 21; /* to bit 125 */
    p <<= up, e -= up;
    uint64_t sign = (ux ^ uy) >> 63;

    u128 r = p;
    if (uz & abs) {
        int ez;
        u128 q = (u128)significand(uz, &ez) << 73; /* to bit 125 */
        ez -= 73;
        const uint64_t zsign = uz >> 63;
        if (e > ez || (e == ez && p >= q)) {
            q = shift_jam(q, (unsigned)(e - ez));
            r = sign == zsign ? p + q : p - q;
        } else {
            p = shift_jam(p, (unsigned)(ez - e));
            r = sign == zsign ? q + p : q - p;
            e = ez;
            sign = zsign;
        }
        if (r == 0) return 0.0; /* opposite and equal: +0 */
    }

    /* r * 2^e, its top bit moved to bit 63 */
    const uint64_t hi = (uint64_t)(r >> 64);
    const int top = hi ? 127 - __builtin_clzll(hi) : 63 - __builtin_clzll((uint64_t)r);
    uint64_t m = top > 63 ? (uint64_t)shift_jam(r, (unsigned)(top - 63)) : (uint64_t)r << (63 - top);
    const int et = e + top; /* the exponent of the top bit */
    sign <<= 63;
    if (et > 1023) return from_bits(sign | inf);
    uint64_t exp = 0;
    if (et >= -1022) exp = (uint64_t)(et + 1022) << 52; /* the top bit itself adds the last 1 */
    else m = (uint64_t)shift_jam(m, (unsigned)(-1022 - et));
    /* 11 bits below the significand, rounded to nearest, ties to even; a carry goes into the exponent, and on to the
     * infinity, as the encoding has it */
    const uint64_t low = m & 0x7ff;
    m >>= 11;
    m += low > 0x400 || (low == 0x400 && (m & 1));
    return from_bits(sign | (exp + m));
}
