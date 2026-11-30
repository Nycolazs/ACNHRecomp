// The frame pacing's decisions: the cap over the frame rate vsync gives (nvn_frame_cap.h), what goes into the log
// about slow presents (nvn_slow_presents.h), and the display's vblanks (vblank_rate.h). Standalone:
//   c++ -std=c++20 -Iruntime/src -Iruntime/src/nvn tests/pacing_test.cpp
// or through CMake (-DNX_TESTS=ON, ctest). Exit code 0: every case passed.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <utility>

#include "nvn_frame_cap.h"
#include "nvn_slow_presents.h"
#include "vblank_rate.h"

using nx::VblankMeasure;
using nx::VblankTicks;
using nx::vblanks_per_tick;
using nx::nvn::FrameCap;
using nx::nvn::SlowPresents;

namespace {

int g_failed = 0;
constexpr uint64_t kTick = 16'666'667, kMs = 1'000'000;

void expect(bool ok, const char* what, int line) {
    if (!ok) std::printf("FAIL line %d: %s\n", line, what), g_failed++;
}
#define EXPECT(x) expect((x), #x, __LINE__)

// A game whose frames go through a queue of 6 that the display takes one from every `period` ticks (0: at once).
struct Game {
    FrameCap cap;
    bool capped;
    double period = 1, interval = 1;  // in ticks, what the display does and what the game asks for
    uint64_t now = 1'000'000'000, shown = 0;
    uint64_t taken[6] = {}, last_taken = 0;
    int n = 0, switches = 0;
    bool held = false;

    explicit Game(bool capped = true) : capped(capped) {}

    void frame(uint64_t work) {
        now += work;
        now = std::max(now, taken[n % 6]);  // until the queue has room
        last_taken = std::max(now, last_taken + uint64_t(period * kTick));
        taken[n++ % 6] = last_taken;
        if (!capped) return;
        const bool timer = cap.timer();
        const uint64_t at = cap.frame(now, uint64_t(interval * kTick), shown, true);
        held |= at != now;
        now = std::max(now, at);
        switches += cap.timer() != timer;
    }
    double run(double seconds, uint64_t work = 4 * kMs) {  // the speed, 1: the frame rate asked for
        const uint64_t start = now;
        int frames = 0;
        for (; double(now - start) < seconds * 1e9; frames++) frame(work);
        return frames * interval * kTick / double(now - start);
    }
};

// Where vsync works, up to 3% off, the cap changes nothing: each frame comes at the same time as without it.
void cap_does_nothing() {
    for (double interval : {1.0, 2.0})
        for (double off : {0.97, 0.99, 1.0, 1.01, 1.03}) {
            Game with, without(false);
            for (Game* g : {&with, &without}) {
                g->interval = interval, g->period = interval * off;
                std::mt19937 rng(5);
                for (int k = 0; k < 100000; k++) {
                    uint64_t work = rng() % (uint64_t(interval) * 14 * kMs);
                    if (k % 50 == 0) work = rng() % (200 * kMs);       // a hitch, the queue empties and fills again
                    if (k % 5000 == 0) work = rng() % (8000 * kMs);    // a stall
                    if (k % 20000 < 3000) work += uint64_t(interval) * 10 * kMs;  // a heavy area, then a light one
                    if (k % 1000 == 0) g->shown++;
                    g->frame(work);
                }
            }
            EXPECT(!with.held && with.now == without.now && with.switches == 0);
        }
}

void cap_holds() {
    // FIFO not held to anything, 144 Hz reported as 60, 75 as 60, 144 as 120, 7% too fast.
    for (double interval : {1.0, 2.0})
        for (double faster : {0.0, 2.4, 1.25, 1.2, 1.07}) {
            Game g;
            g.interval = interval, g.period = faster ? interval / faster : 0;
            EXPECT(g.run(2) < 1.3);   // the reserve: 12 frames
            EXPECT(g.run(30) < 1.06);
            EXPECT(g.cap.timer());
            EXPECT(g.run(20) < 1.001);
            EXPECT(g.run(4 * 3600) < 1.002 && g.switches < 30);  // the exact rate, but for a retry now and then
            double speed = 0;
            for (int k = 0; k < 600; k++) g.shown++, speed += g.run(1) / 600;  // the focus changes every second
            EXPECT(speed < 1.07);
        }
}

void cap_lets_go() {
    for (bool event : {true, false}) {
        Game g;
        g.run(600);
        EXPECT(g.switches == 0);
        g.period = 0;  // covered for an hour, not held to the refresh meanwhile
        g.run(3600);
        g.period = 1.002;
        if (event) g.shown++;
        g.run(event ? 60 : 33 * 60);
        EXPECT(!g.cap.timer());  // at once when SDL says that it is seen again, else at the next retry
        const int switches = g.switches;
        g.held = false;
        g.run(4 * 3600);
        EXPECT(g.switches == switches && !g.held);
    }
    Game g;  // suspended with the timer on
    g.period = 0;
    g.run(30);
    EXPECT(g.cap.timer());
    g.now += uint64_t(8 * 3600e9);
    g.period = 1;
    g.run(60);
    EXPECT(!g.cap.timer());
}

// Minimized, then back on a display where vsync works: as if the cap had never been there.
void cap_minimized() {
    for (double interval : {1.0, 2.0})
        for (int seconds = 1; seconds <= 30; seconds++) {
            Game g;
            g.interval = g.period = interval;
            g.run(20);
            for (int times = 0; times < 20; times++) {  // minimized again and again
                const uint64_t asked = uint64_t(interval * kTick), from = g.now;
                int frames = 0;
                for (; g.now - from < seconds * 1000 * kMs; frames++) {
                    g.now += 3 * kMs;
                    g.now = std::max(g.now, g.cap.frame(g.now, asked, g.shown, false));
                    EXPECT(!g.cap.timer());
                }
                EXPECT(frames <= int((g.now - from) / asked) + 2);  // at the rate asked for, with no reserve
                g.shown++;
                g.held = false;
                g.run(seconds % 3 ? 5 : 70);
                EXPECT(!g.held && !g.cap.timer());
            }
            EXPECT(g.switches == 0);
        }
    Game g;  // vsync does not work, before, while and after it is minimized
    g.period = 0;
    g.run(30);
    EXPECT(g.cap.timer());
    for (int k = 0; k < 20000; k++) g.now = std::max(g.now, g.cap.frame(g.now + 3 * kMs, kTick, g.shown, false));
    EXPECT(g.cap.timer());
    EXPECT(g.run(60) < 1.06);
}

// Covered: presented, but not held to the refresh. The event that says it is seen again is used once the timer has been
// on for 10 s, however early it came, and doing this again and again does not lengthen the wait for a retry.
void cap_covered() {
    for (double interval : {1.0, 2.0})
        for (int seconds = 1; seconds <= 30; seconds++) {
            Game g;
            g.interval = g.period = interval;
            g.run(100);
            for (int times = 0; times < 20; times++) {
                g.period = 0;
                g.run(seconds);
                if (g.cap.timer()) EXPECT(g.cap.retry() - g.now <= 60'000 * kMs);
                g.period = interval;
                g.shown++;
                g.run(11);
                EXPECT(!g.cap.timer());
                g.run(20);
                EXPECT(!g.cap.timer());
            }
        }
}

// The game goes from 30 to 60 fps or back, also right after a retry: no frame waits longer than one of its own.
void cap_interval_changes() {
    for (int after = 0; after < 60; after++) {
        FrameCap cap;
        uint64_t now = 1'000'000'000, longest = 0;
        while (!cap.timer()) now = cap.frame(now + kMs, 2 * kTick, 0, true);
        while (cap.timer()) now = cap.frame(now + kMs, 2 * kTick, 0, true);
        for (int k = 0; k < 200; k++) {
            const uint64_t asked = k < after || k % 50 < 10 ? 2 * kTick : kTick, from = now + kMs;
            now = cap.frame(from, asked, 0, true);
            if (!cap.timer() && k) longest = std::max(longest, (now - from) / (asked / 1000));
        }
        EXPECT(longest <= 1000);  // thousandths of what was asked for
    }
    // Changing all the time is no way around the cap.
    FrameCap cap;
    uint64_t now = 1'000'000'000, asked_total = 0;
    const uint64_t start = now;
    for (int k = 0; k < 20000; k++) {
        const uint64_t asked = k % 2 ? kTick : 2 * kTick;
        now = cap.frame(now + kMs, asked, 0, true), asked_total += asked;
    }
    EXPECT(double(asked_total) / double(now - start) < 1.06);
    // Where vsync works, the changes hold nothing either.
    Game with, without(false);
    for (Game* g : {&with, &without}) {
        std::mt19937 rng(7);
        for (int k = 0; k < 100000; k++) {
            if (rng() % 100 == 0) g->interval = 1 + rng() % 2, g->period = g->interval * 0.97;
            g->frame(rng() % 50 == 0 ? rng() % (300 * kMs) : rng() % (14 * kMs));
        }
    }
    EXPECT(!with.held && with.now == without.now && with.switches == 0);
}

// No vsync, and a 60 ms stall (120 at 30 fps) about every second: still the timer, soon.
void cap_stalls() {
    for (double interval : {1.0, 2.0}) {
        Game g;
        g.interval = interval, g.period = 0;
        std::mt19937 rng(3);
        const uint64_t start = g.now;
        while (!g.cap.timer() && g.now - start < 120'000 * kMs)
            g.frame(rng() % 60 == 0 ? uint64_t(interval) * 60 * kMs : 3 * kMs);
        EXPECT(g.cap.timer());
    }
}

// `frames` frames with repeats, like the last one of each part; how many times it logged.
struct Frames {
    SlowPresents slow;
    int hz, repeats, logged = 0;
    void run(int frames, double took, double asked, double shortest) {
        for (int k = 0; k < frames; k++)
            logged += slow.frame(uint64_t(took * kTick), uint64_t(asked * kTick), uint64_t(shortest * kTick), hz,
                                 repeats);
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
        for (int k = 0; k < 20; k++) {
            f.run(100, 2 * interval, interval, 2 * refresh);
            f.run(20, interval, interval, refresh);
        }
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
        EXPECT(f.logged == 1 && std::fabs(f.slow.speed() - 0.25) < 0.01);
        EXPECT(std::fabs(f.slow.present_ms() - 16.67) < 0.01);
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
    cap_does_nothing();
    cap_holds();
    cap_lets_go();
    cap_minimized();
    cap_covered();
    cap_interval_changes();
    cap_stalls();
    slow_presents();
    vblanks_as_before();
    vblanks_measured_again();
    if (!g_failed) std::printf("pacing_test: ok\n");
    return g_failed != 0;
}
