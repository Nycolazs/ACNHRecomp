// The frame pacing's decisions: whether vsync holds the game to its frame rate (nvn_vsync_check.h), and the display's
// rate from its vblanks (vblank_rate.h). Standalone:
//   c++ -std=c++20 -Iruntime/src -Iruntime/src/nvn tests/pacing_test.cpp
// or through CMake (-DNX_TESTS=ON, ctest). Exit code 0: every case passed.
#include <cmath>
#include <cstdio>
#include <random>
#include <utility>

#include "nvn_vsync_check.h"
#include "vblank_rate.h"

using nx::VblankMeasure;
using nx::VblankTicks;
using nx::vblanks_per_tick;
using nx::nvn::VsyncCheck;

namespace {

int g_failed = 0;
constexpr uint64_t kTick = 16'666'667, kMs = 1'000'000;

void expect(bool ok, const char* what, int line) {
    if (!ok) std::printf("FAIL line %d: %s\n", line, what), g_failed++;
}
#define EXPECT(x) expect((x), #x, __LINE__)

// `frames` frames of `took` ns each, with repeats of `repeat` ns each (0: none); the last result other than kSame.
VsyncCheck::Result run(VsyncCheck& c, int frames, uint64_t took, uint64_t asked, int hz, uint64_t repeat = 0) {
    VsyncCheck::Result r = VsyncCheck::kSame;
    for (int k = 0; k < frames; k++) {
        if (repeat && c.trusted(hz)) c.repeated(repeat);
        if (VsyncCheck::Result x = c.frame(took, asked, hz); x != VsyncCheck::kSame) r = x;
    }
    return r;
}

void too_fast() {
    VsyncCheck c;
    EXPECT(run(c, 1000, kTick, kTick, 60) == VsyncCheck::kSame && c.trusted(60));
    for (int k = 0; k < 20; k++) {  // a hitch, then a few queued frames at once
        EXPECT(run(c, 1, 300 * kMs, kTick, 60) == VsyncCheck::kSame);
        EXPECT(run(c, 3, kMs, kTick, 60) == VsyncCheck::kSame);
        EXPECT(run(c, 100, kTick, kTick, 60) == VsyncCheck::kSame);
    }
    EXPECT(run(c, 60, kMs, kTick, 60) == VsyncCheck::kSame);  // a burst, as when the window was just shown
    EXPECT(run(c, 600, kTick, kTick, 60) == VsyncCheck::kSame && c.trusted(60));
    EXPECT(run(c, 360, kTick, 2 * kTick, 60) == VsyncCheck::kTooFast);  // 60 fps where 30 is asked for
    EXPECT(!c.trusted(60) && c.trusted(144) && c.trusted(120));
    EXPECT(run(c, 600, 2 * kTick, 2 * kTick, 60) == VsyncCheck::kSame && !c.trusted(60));  // now the timer
    EXPECT(run(c, 600, kTick, kTick, 120) == VsyncCheck::kSame && c.trusted(120));         // another display
}

void too_slow() {
    VsyncCheck c;
    EXPECT(run(c, 1000, kTick, kTick, 240, kTick / 4) == VsyncCheck::kSame);
    EXPECT(run(c, 1000, 4 * kTick, kTick, 240, kTick / 4) == VsyncCheck::kSame && c.trusted(240));  // the GPU is slow
    EXPECT(run(c, 1000, 4 * kTick, kTick, 60) == VsyncCheck::kSame && c.trusted(60));  // no repeats: nothing to gain
    EXPECT(run(c, 120, 4 * kTick, kTick, 240, kTick) == VsyncCheck::kTooSlow && !c.trusted(240));  // 60 presents a second
    EXPECT(run(c, 600, kTick, kTick, 240) == VsyncCheck::kSame && !c.trusted(240));  // 60 fps with the timer: kept
    EXPECT(run(c, 600, 3 * kTick, kTick, 240) == VsyncCheck::kSame && !c.trusted(240));
    EXPECT(run(c, 120, 4 * kTick, 2 * kTick, 60, 2 * kTick) == VsyncCheck::kTooSlow);  // 30 fps on 60 Hz, a limit of 30
    VsyncCheck d;
    EXPECT(run(d, 120, 4 * kTick, kTick, 120, 2 * kTick) == VsyncCheck::kTooSlow);
    EXPECT(run(d, 120, 4 * kTick, kTick, 120) == VsyncCheck::kSlowAnyway && d.trusted(120));
    EXPECT(run(d, 1200, 4 * kTick, kTick, 120, 2 * kTick) == VsyncCheck::kSame && d.trusted(120));  // not tried again
}

// The wake-ups of a thread that waits for each vblank: `late` ms after it on average (exponential), and none for those
// that passed meanwhile, as with WaitForVBlank.
struct Display {
    double at = 1e9, hz;
    std::mt19937 rng;
    Display(double hz, unsigned seed = 1) : hz(hz), rng(seed) {}
    uint64_t wait(double late = 0) {
        const double p = 1e9 / hz;
        const double wake = at + p + (late > 0 ? std::exponential_distribution<>(1 / late)(rng) * 1e6 : 0);
        at += p * std::floor((wake - at) / p);  // the last vblank before it
        return uint64_t(wake);
    }
};

// The loop of real_vsync before these changes (hle_vi.cpp), word for word.
struct Reference {
    double p, period;
    int k;
    uint64_t prev, n = 0;
    bool vblank(uint64_t now) {
        double d = double(now - prev);
        prev = now;
        if (d > 0.5 * p && d < 1.5 * p) period = period * 0.99 + d * 0.01;
        return ++n % uint64_t(k) == 0;
    }
};

// While the display stays the same, the start and each tick are exactly the ones from before, however late the thread.
void vblanks_as_before() {
    for (double hz : {59.94, 60.0, 75.0, 119.88, 120.0, 143.9, 144.0, 164.8, 165.0, 179.95, 239.76, 240.0})
        for (double late : {0.0, 0.2, 0.5, 1.0, 2.0}) {
            Display d(hz, 7);
            const uint64_t t0 = d.wait(late);
            uint64_t t = t0;
            for (int i = 0; i < 30; i++) t = d.wait(late);
            const double p = double(t - t0) / 30.0, r = 16'666'667.0 / p;
            int k = int(std::lround(r));
            if (k < 1 || k > 4 || std::fabs(r - k) > 0.03 * k) k = 0;
            EXPECT(vblanks_per_tick(p) == k);
            if (!k) continue;
            Reference before{p, p, k, t};
            VblankTicks now(p, k, t);
            bool same = true;
            for (int i = 0; i < 20000; i++) {
                t = i == 10000 ? (d.at += 3600e9, d.wait(late)) : d.wait(late);  // asleep for an hour
                same &= before.vblank(t) == now.vblank(t) && uint64_t(before.period * k) == now.tick_period();
            }
            EXPECT(same);
        }
}

// The display changed. The vblanks until its rate is taken, 0: not in 10 s; `period` as measured then.
int measured(Display& d, int reported, double before, double late, double& period) {
    VblankMeasure m(reported, before);
    const double until = d.at + 10e9;
    for (int n = 1; d.at < until; n++)
        if (m.vblank(d.wait(late))) {
            period = m.period();
            return n;
        }
    return 0;
}

void vblanks_measured_again() {
    double period = 0;
    // A busy CPU: 200 runs each, all of them right, the slowest within 6 s.
    for (auto [hz, late] : {std::pair{60.0, 2.0}, {60.0, 4.0}, {120.0, 0.5}, {120.0, 1.0}, {120.0, 2.0}, {240.0, 0.3},
                            {240.0, 0.5}, {240.0, 1.0}})
        for (unsigned seed = 1; seed <= 200; seed++) {
            Display d(hz, seed);
            const int n = measured(d, int(hz), 1e9 / 144, late, period);
            EXPECT(n > 0 && n <= int(6 * hz) && vblanks_per_tick(period) == int(hz / 60));
        }
    {  // the window moves from a 240 Hz display to a 60 Hz one (4 vblanks a tick there: a quarter of the frame rate)
        Display d(60);
        EXPECT(measured(d, 60, 1e9 / 240, 0.5, period) == 31 && vblanks_per_tick(period) == 1);
        Display e(144);
        EXPECT(measured(e, 144, period, 0.2, period) == 31 && vblanks_per_tick(period) == 0);
        Display f(239.76);
        EXPECT(measured(f, 240, period, 0.2, period) == 31 && vblanks_per_tick(period) == 4);
    }
    {  // asleep in the middle of the measurement
        Display d(120);
        VblankMeasure m(120, 0);
        bool known = false;
        for (int n = 0; n < 31; n++) {
            if (n == 12) d.at += 60e9;
            known |= m.vblank(d.wait(0.2));
        }
        EXPECT(known && vblanks_per_tick(m.period()) == 2);
    }
    {  // reported at 240 Hz but 60 a second, as with a variable refresh rate: not taken, unless it was so before
        Display d(60);
        EXPECT(measured(d, 240, 1e9 / 240, 0.2, period) == 0);
        EXPECT(measured(d, 240, 1e9 / 60, 0.2, period) == 121 && vblanks_per_tick(period) == 1);
        VblankMeasure m(144, 1e9 / 144);
        std::mt19937 rng(3);
        double at = 1e9;
        bool known = false;
        std::uniform_real_distribution<> fps(48, 100);
        for (int n = 0; n < 3000; n++) known |= m.vblank(uint64_t(at += 1e9 / fps(rng)));
        EXPECT(!known);
    }
}

}  // namespace

int main() {
    too_fast();
    too_slow();
    vblanks_as_before();
    vblanks_measured_again();
    if (!g_failed) std::printf("pacing_test: ok\n");
    return g_failed != 0;
}
