// The frame pacing's decisions: whether vsync holds the game to its frame rate (nvn_vsync_check.h), what
// goes into the log about slow presents (nvn_slow_presents.h), and the display's vblanks (vblank_rate.h). Standalone:
//   c++ -std=c++20 -Iruntime/src -Iruntime/src/nvn tests/pacing_test.cpp
// or through CMake (-DNX_TESTS=ON, ctest). Exit code 0: every case passed.
#include <cmath>
#include <cstdio>
#include <random>
#include <utility>

#include "nvn_slow_presents.h"
#include "nvn_vsync_check.h"
#include "vblank_rate.h"

using nx::VblankMeasure;
using nx::VblankTicks;
using nx::vblanks_per_tick;
using nx::nvn::SlowPresents;
using nx::nvn::VsyncCheck;

namespace {

int g_failed = 0;
constexpr uint64_t kTick = 16'666'667, kMs = 1'000'000;

void expect(bool ok, const char* what, int line) {
    if (!ok) std::printf("FAIL line %d: %s\n", line, what), g_failed++;
}
#define EXPECT(x) expect((x), #x, __LINE__)

// `frames` frames of `took` ns each; the last result other than kSame.
VsyncCheck::Result run(VsyncCheck& c, int frames, uint64_t took, uint64_t asked, int hz) {
    VsyncCheck::Result r = VsyncCheck::kSame;
    for (int k = 0; k < frames; k++) {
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

// `frames` frames with repeats, like the last one of each part; how many times it logged.
struct Frames {
    SlowPresents slow;
    int hz, repeats, logged = 0;
    void run(int frames, double took, double asked, double shortest) {
        for (int k = 0; k < frames; k++)
            logged += slow.frame(uint64_t(took * kTick), uint64_t(asked * kTick), uint64_t(shortest * kTick), hz, repeats);
    }
};

void slow_presents() {
    for (auto [hz, interval] : {std::pair{60, 2}, {120, 1}, {120, 2}, {240, 1}, {240, 2}}) {
        const double refresh = 60.0 / hz;
        Frames f{{}, hz, interval * hz / 60 - 1};
        f.run(1000, interval, interval, refresh);
        f.run(1000, 3 * interval, interval, refresh);  // the GPU or the CPU is slow, not the presents
        for (double ms : {700.0, 1500.0, 5000.0}) {     // single stalls, in the repeat too
            f.run(400, interval, interval, refresh);
            f.run(1, ms * 1e6 / double(kTick), interval, ms * 1e6 / double(kTick));
        }
        f.run(150, 2 * interval, interval, 2 * refresh);  // a heavy area whose repeats wait for the GPU, a light one
        f.run(1000, interval, interval, refresh);
        for (int k = 0; k < 20; k++) f.run(100, 2 * interval, interval, 2 * refresh), f.run(20, interval, interval, refresh);
        EXPECT(f.logged == 0);
        for (int k = 0; k < 20; k++) {  // slow all the time, but with a stall in each 100 frames: says nothing
            f.run(100, 4 * interval, interval, 4 * refresh);
            f.run(1, 60, interval, 60);
        }
        EXPECT(f.logged == 0);
    }
    for (auto [interval, repeats] : {std::pair{1, 3}, {2, 7}}) {  // 240 Hz, 60 presents a second: 15 and 7.5 fps
        Frames f{{}, 240, repeats};
        f.run(239, 4 * interval, interval, 1);
        EXPECT(f.logged == 0);
        f.run(5000, 4 * interval, interval, 1);
        EXPECT(f.logged == 1 && std::fabs(f.slow.speed() - 0.25) < 0.01 && std::fabs(f.slow.present_ms() - 16.67) < 0.01);
        f.run(500, interval, interval, 0.25);
        f.run(5000, 4 * interval, interval, 1);
        EXPECT(f.logged == 1);  // once
    }
    Frames f{{}, 0, 1};  // the rate is not known
    f.run(1000, 4, 1, 1);
    EXPECT(f.logged == 0);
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
    slow_presents();
    vblanks_as_before();
    vblanks_measured_again();
    if (!g_failed) std::printf("pacing_test: ok\n");
    return g_failed != 0;
}
