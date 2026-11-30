// The fingers' touches on their way to the game (runtime/src/finger_queue.h): what each sample of the game sees, when
// several touches come and go between two. Exit 0 when all pass.
#include <cstdio>
#include <random>
#include <string>

#include "finger_queue.h"

using nx::FingerQueue;
using State = FingerQueue::State;

static int g_failed = 0;

static uint64_t g_ns = 1'000'000'000'000;  // the queue's clock, which only the tests move
static uint64_t test_clock() { return g_ns; }
static void wait_ms(uint64_t ms) { g_ns += ms * 1'000'000; }
static uint64_t g_frame_ms = 33;

// The next `count` samples, a frame apart: "S1" a start at x 1, "H1" held, "E1" an end (a click; "e1" after a drag), "-" no touch.
static std::string samples(FingerQueue& q, int count) {
    std::string all;
    for (int k = 0; k < count; k++) {
        wait_ms(g_frame_ms);
        q.poll();
        const FingerQueue::Sample s = q.sample();
        if (k) all += ' ';
        switch (s.state) {
            case State::None: all += '-'; continue;
            case State::Start: all += 'S'; break;
            case State::Held: all += 'H'; break;
            case State::End: all += s.click ? 'E' : 'e'; break;
        }
        all += std::to_string(s.x);
    }
    return all;
}

#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            g_failed++;                                              \
        }                                                            \
    } while (0)

static void expect(int line, FingerQueue& q, const std::string& want) {
    int count = 1;
    for (char c : want) count += c == ' ';
    const std::string got = samples(q, count);
    if (got == want) return;
    std::printf("FAIL line %d: want \"%s\", got \"%s\"\n", line, want.c_str(), got.c_str());
    g_failed++;
}
#define EXPECT(q, want) expect(__LINE__, q, want)

static void touches() {
    FingerQueue q(test_clock);
    EXPECT(q, "- -");
    CHECK(!q.poll());
    q.begin(1, 0);
    EXPECT(q, "S1 H1 H1");
    q.end();
    EXPECT(q, "E1 - -");
    CHECK(!q.poll());

    q.begin(1, 0);  // a whole tap between two samples
    q.end();
    EXPECT(q, "S1 E1 -");

    q.begin(1, 0);  // only moves merge: the start stays where it was
    q.move(2, 0, false);
    q.move(3, 0, true);
    EXPECT(q, "S1 H3 H3");
    q.move(4, 0, false);  // once a drag, always one
    q.end();
    EXPECT(q, "H4 e4 -");

    q.begin(1, 0);  // a click's small moves do not make it longer
    q.move(2, 0, false);
    q.end();
    EXPECT(q, "S1 E2 -");

    q.end(), q.cancel(), q.move(5, 0, true);  // of no touch
    EXPECT(q, "- -");
}

static void cancels() {
    FingerQueue q(test_clock);
    q.begin(1, 0);
    EXPECT(q, "S1");
    q.move(2, 0, false);
    q.cancel();
    EXPECT(q, "- -");

    q.begin(1, 0);  // the game never saw it
    q.move(2, 0, false);
    q.cancel();
    CHECK(!q.poll());
    EXPECT(q, "-");

    q.begin(1, 0);  // one finger at a time: a second start cancels the first
    EXPECT(q, "S1");
    q.begin(2, 0);
    EXPECT(q, "- S2 H2");
    q.end();
    EXPECT(q, "E2 -");
}

// The cases of two thumbs typing, left (1) and right (2).
static void two_thumbs() {
    {  // (a) the left one's tap, and the right one down before the next sample
        FingerQueue q(test_clock);
        q.tap(1, 0);
        q.begin(2, 0);
        EXPECT(q, "S1 E1 S2 H2");
        q.end();
        EXPECT(q, "E2 -");
    }
    {  // (b) a sample later
        FingerQueue q(test_clock);
        q.tap(1, 0);
        EXPECT(q, "S1");
        q.begin(2, 0);
        EXPECT(q, "E1 S2");
        q.end();
        EXPECT(q, "E2 -");
    }
    {  // (c) the right one down before the left one lifts: the left tap first, then the right one's touch again
        FingerQueue q(test_clock);
        q.begin(2, 0);
        EXPECT(q, "S2 H2");
        q.tap(1, 0);
        EXPECT(q, "- S1 E1 S2 H2");
        q.end();
        EXPECT(q, "E2 -");

        q.begin(2, 0);  // the game had not seen it yet
        q.tap(1, 0);
        q.end();
        EXPECT(q, "S1 E1 S2 E2 -");
    }
    {  // a drag is not cut, and a tap during it is none, also after a long one or a cancel
        FingerQueue q(test_clock);
        for (int frames : {2, 60}) {
            q.begin(2, 0);
            q.move(3, 0, true);
            EXPECT(q, "S2 H3");
            q.tap(1, 0);
            samples(q, frames);
            q.move(2, 0, false);  // back where it was: still one
            q.tap(1, 0);
            q.end();
            EXPECT(q, "H2 e2 - -");
        }
        q.begin(2, 0);
        q.move(3, 0, true);
        EXPECT(q, "S2 H3");
        q.tap(1, 0);
        q.cancel();
        EXPECT(q, "- - -");
        q.tap(1, 0);  // the next one is not lost
        EXPECT(q, "S1 E1 -");
    }
    {  // a finger that only rests is no drag, however long
        FingerQueue q(test_clock);
        q.begin(2, 0);
        samples(q, 90);
        q.move(3, 0, false);
        q.tap(1, 0);
        EXPECT(q, "- S1 E1 S3 H3");
        q.end();
        EXPECT(q, "E3 -");
    }
    {  // (d) cancelled, and a new one before the next sample: the game sees the first go
        FingerQueue q(test_clock);
        q.begin(1, 0);
        EXPECT(q, "S1");
        q.cancel();
        q.begin(2, 0);
        EXPECT(q, "- S2 H2");
        q.end();
        EXPECT(q, "E2 -");
    }
}

static void full_and_clear() {
    for (bool held : {false, true}) {  // more than fits, unsampled: the game's touch is cancelled, the newest one stays
        FingerQueue q(test_clock);
        if (held) {  // its last move and its end wait: two of what fits, as a tap
            q.begin(1, 0);
            EXPECT(q, "S1");
            q.move(2, 0, true);
            q.end();
        }
        for (int k = 0; k < int(FingerQueue::kMax) / 2 - held; k++) q.tap(5, 0);
        q.begin(9, 0);
        if (held) EXPECT(q, "-");
        EXPECT(q, "S9 H9");
        q.end();
        EXPECT(q, "E9 - -");
        CHECK(!q.poll());
    }
    for (int taps = 0; taps < 40; taps++) {  // whatever does not fit, its end included, leaves nothing held
        FingerQueue q(test_clock);
        q.begin(1, 0);
        samples(q, taps % 3);
        for (int k = 0; k < taps; k++) q.tap(5, 0);
        q.move(2, 0, true);
        q.end();
        samples(q, int(FingerQueue::kMax) + 1);
        CHECK(!q.poll());
        EXPECT(q, "-");
    }
    FingerQueue q(test_clock);
    q.begin(1, 0);  // cleared while the game holds it: cancelled, not clicked, also when its end waits
    EXPECT(q, "S1");
    q.clear();
    q.end();
    EXPECT(q, "- -");
    q.begin(1, 0);
    EXPECT(q, "S1");
    q.end();
    q.tap(2, 0);
    q.clear();
    q.clear();
    EXPECT(q, "- -");
    CHECK(!q.poll());
    q.begin(1, 0);  // before the game saw it
    q.move(2, 0, true);
    q.clear();
    EXPECT(q, "- -");
    q.begin(4, 0);  // the next one works
    q.end();
    EXPECT(q, "S4 E4 -");
}

// The game does not sample for a while.
static void stalls() {
    for (bool seen : {false, true}) {  // 8 taps in 2 s: one click, the newest's (with `seen`, the first one's start was)
        FingerQueue q(test_clock);
        samples(q, 3);
        for (int k = 1; k <= 8; k++) {
            q.begin(k, 0);
            if (seen && k == 1) EXPECT(q, "S1");
            wait_ms(50);
            q.end();
            wait_ms(200);
        }
        EXPECT(q, seen ? "- S8 E8 - - -" : "S8 E8 - - - -");
        CHECK(!q.poll());
    }
    {  // taps too old: none at all
        FingerQueue q(test_clock);
        samples(q, 3);
        for (int k = 1; k <= 8; k++) q.tap(k, 0);
        wait_ms(501);
        CHECK(!q.poll());
        EXPECT(q, "- -");
    }
    {  // a start the game saw: its end in time is one, with no other click; too late, it is a cancel, also after a move
        FingerQueue q(test_clock);
        q.begin(1, 0);
        EXPECT(q, "S1");
        wait_ms(600);
        q.end();
        q.tap(2, 0);
        EXPECT(q, "E1 - -");
        for (bool drag : {false, true}) {
            q.begin(1, 0);
            EXPECT(q, "S1");
            q.move(2, 0, drag);
            q.end();
            wait_ms(600);
            q.begin(3, 0);
            EXPECT(q, "- S3 H3");
            q.end();
            EXPECT(q, "E3 -");
        }
    }
    {  // a finger still down stays, the game having seen it or not, and its end is one
        FingerQueue q(test_clock);
        q.begin(1, 0);
        EXPECT(q, "S1 H1");
        wait_ms(5000);
        q.move(2, 0, false);
        EXPECT(q, "H2 H2");
        q.end();
        EXPECT(q, "E2 -");
        q.begin(1, 0);
        wait_ms(5000);
        EXPECT(q, "S1 H1");
        q.tap(5, 0);  // with the taps of another finger during a stall, it stays too
        wait_ms(300);
        q.tap(6, 0);
        wait_ms(600);
        EXPECT(q, "- S1 H1");
        q.end();
        EXPECT(q, "E1 -");
    }
    {  // three quick taps at 20 fps, all before the first sample: all three; and after nothing was touched for long
        g_frame_ms = 50;
        FingerQueue q(test_clock);
        samples(q, 200);
        for (int k = 1; k <= 3; k++) q.tap(k, 0);
        EXPECT(q, "S1 E1 S2 E2 S3 E3 -");
        g_frame_ms = 33;
    }
}

// Anything, in any order and with any time between: a touch starts after none or an end, holds or ends only once
// started; none that ended over kMaxAgeNs ago ends or starts; a finger down is never forgotten (its end, right after,
// is one); all of them end.
static void anything() {
    std::mt19937 rng(1);
    FingerQueue q(test_clock);
    bool held = false, down = false;
    uint64_t ended[1000] = {};  // by x, a tap's or a touch's: when it ended last, 0 while down
    int at = 0, late = 0, polled_ends = 0;
    for (int k = 0; k < 400000; k++) {
        const int x = int(rng() % 1000);
        wait_ms(rng() % 2000 == 0 ? 400 + rng() % 3000 : rng() % 12);
        switch (rng() % 14) {
            case 0: case 1: q.begin(x, 0), down = true, at = x, ended[x] = 0; break;
            case 2: case 3: if (down) q.end(), down = false, ended[at] = g_ns; break;
            case 4: q.cancel(), down = false; break;
            case 5: if (x != at) q.tap(x, 0), ended[x] = g_ns; break;
            case 6: if (rng() % 20 == 0) q.clear(), down = false; break;
            default: {
                q.poll();
                const FingerQueue::Sample s = q.sample();
                if (s.state == State::Start ? held : s.state != State::None && !held) {
                    CHECK(!"a sample out of order");
                    return;
                }
                held = s.state == State::Start || s.state == State::Held;
                if (s.state == State::End) {
                    polled_ends++;
                    if (ended[s.x] && g_ns - ended[s.x] > FingerQueue::kMaxAgeNs) late++;
                }
            }
        }
        if (down && rng() % 5000 == 0) {  // the finger is down for the caller: so it is for the queue
            samples(q, int(FingerQueue::kMax) + 2);
            CHECK(q.poll() && q.sample().state == State::Held);
            q.end();
            down = false, ended[at] = g_ns;
            samples(q, 2);
            CHECK(!q.poll());
            held = false;
        }
    }
    CHECK(late == 0 && polled_ends > 1000);
    q.cancel();
    samples(q, int(FingerQueue::kMax) + 3);
    CHECK(!q.poll());
}

int main() {
    touches();
    cancels();
    two_thumbs();
    full_and_clear();
    stalls();
    anything();
    if (g_failed) std::printf("%d check(s) failed\n", g_failed);
    else std::printf("finger_queue: all checks passed\n");
    return g_failed ? 1 : 0;
}
