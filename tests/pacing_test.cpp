// The frame pacing's decisions: whether vsync holds the game to its frame rate (nvn_vsync_check.h), and the display's
// rate from its vblanks (vblank_rate.h). Standalone:
//   c++ -std=c++20 -Iruntime/src -Iruntime/src/nvn tests/pacing_test.cpp
// or through CMake (-DNX_TESTS=ON, ctest). Exit code 0: every case passed.
#include <cstdio>
#include <random>

#include "nvn_vsync_check.h"
#include "vblank_rate.h"

using nx::VblankRate;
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

struct Display {
    VblankRate rate;
    uint64_t now = 1'000'000'000;
    int changes = 0, counted = 0;
    std::mt19937 rng{1};

    // `n` vblanks at `hz`; a thread woken up to `late` of a period after each; every `miss`th one is missed.
    void run(int n, double hz, double late = 0, int miss = 0) {
        const double p = 1e9 / hz;
        counted = 0;
        for (int k = 1; k <= n; k++) {
            if (miss && k % miss == 0) continue;
            const double at = double(now) + k * p + std::uniform_real_distribution<>(0, late)(rng) * p;
            changes += rate.vblank(uint64_t(at));
            counted += rate.count();
        }
        now += uint64_t(n * p);
    }
};

void vblanks() {
    for (double hz : {59.94, 60.0, 119.88, 144.0, 165.0, 179.95, 239.73, 240.0}) {
        Display d;
        d.run(31, hz, 0.1);
        const double k = hz / 60;
        const int want = hz == 144 || hz == 165 ? 0 : int(k + 0.5);
        EXPECT(d.changes == 1 && d.rate.per_tick() == want);
        d.run(20000, hz, 0.2);
        EXPECT(d.changes == 1);
        EXPECT(d.counted >= 19999 && d.counted <= 20001);  // each vblank once, whatever the jitter
    }
    {  // every 4th vblank missed at the start (240 Hz looked like 180 Hz: three vblanks a tick, 80 fps)
        Display d;
        d.run(48, 240, 0.05, 4);
        EXPECT(d.rate.per_tick() == 4);
        d.run(4000, 240, 0.05, 4);
        EXPECT(d.changes == 1 && d.counted >= 3990 && d.counted <= 4001);  // the missed ones counted too
    }
    {  // the window moves from a 240 Hz display to a 60 Hz one (a quarter of the frame rate), to 144 Hz and back
        Display d;
        d.run(200, 240, 0.1);
        EXPECT(d.changes == 1 && d.rate.per_tick() == 4);
        d.run(20, 60, 0.02);
        EXPECT(d.counted >= 79 && d.counted <= 81);  // not measured yet, the time already counts: 4 for each vblank
        d.run(80, 60, 0.02);
        EXPECT(d.changes == 2 && d.rate.per_tick() == 1);
        d.run(100, 144, 0.1);
        EXPECT(d.changes == 3 && d.rate.per_tick() == 0);
        d.run(100, 240, 0.1);
        EXPECT(d.changes == 4 && d.rate.per_tick() == 4);
    }
    {  // a second asleep, and 30 vblanks at another rate: the same display
        Display d;
        d.run(300, 120, 0.1);
        d.now += 1'000'000'000;
        d.run(30, 60);
        d.run(300, 120, 0.1);
        EXPECT(d.changes == 1 && d.rate.per_tick() == 2);
    }
}

}  // namespace

int main() {
    too_fast();
    too_slow();
    vblanks();
    if (!g_failed) std::printf("pacing_test: ok\n");
    return g_failed != 0;
}
