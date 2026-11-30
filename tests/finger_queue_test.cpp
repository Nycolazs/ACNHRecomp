// The fingers' touches on their way to the game (runtime/src/finger_queue.h): what each sample of the game sees, when
// several touches come and go between two. Exit 0 when all pass.
#include <cstdio>
#include <random>
#include <string>

#include "finger_queue.h"

using nx::FingerQueue;
using State = FingerQueue::State;

static int g_failed = 0;

// The next `count` samples: "S1" a start at x 1, "H1" held, "E1" an end (a click; "e1" after a drag), "-" no touch.
static std::string samples(FingerQueue& q, int count) {
    std::string all;
    for (int k = 0; k < count; k++) {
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
    FingerQueue q;
    EXPECT(q, "- -");
    CHECK(!q.busy());
    q.begin(1, 0);
    EXPECT(q, "S1 H1 H1");
    q.end();
    EXPECT(q, "E1 - -");
    CHECK(!q.busy());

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
    FingerQueue q;
    q.begin(1, 0);
    EXPECT(q, "S1");
    q.move(2, 0, false);
    q.cancel();
    EXPECT(q, "- -");

    q.begin(1, 0);  // the game never saw it
    q.move(2, 0, false);
    q.cancel();
    CHECK(!q.busy());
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
        FingerQueue q;
        q.tap(1, 0);
        q.begin(2, 0);
        EXPECT(q, "S1 E1 S2 H2");
        q.end();
        EXPECT(q, "E2 -");
    }
    {  // (b) a sample later
        FingerQueue q;
        q.tap(1, 0);
        EXPECT(q, "S1");
        q.begin(2, 0);
        EXPECT(q, "E1 S2");
        q.end();
        EXPECT(q, "E2 -");
    }
    {  // (c) the right one down before the left one lifts: the left tap first, then the right one's touch again
        FingerQueue q;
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
    {  // a drag is not cut: the tap comes after it
        FingerQueue q;
        q.begin(2, 0);
        q.move(3, 0, true);
        EXPECT(q, "S2 H3");
        q.tap(1, 0);
        EXPECT(q, "H3 H3");
        q.end();
        EXPECT(q, "e3 S1 E1 -");

        q.begin(2, 0);  // or never, after a long one
        q.move(3, 0, true);
        q.tap(1, 0);
        samples(q, FingerQueue::kTapWait + 1);
        q.end();
        EXPECT(q, "e3 - -");

        q.begin(2, 0);
        q.move(3, 0, true);
        EXPECT(q, "S2 H3");
        q.tap(1, 0);
        q.cancel();
        EXPECT(q, "- S1 E1 -");
    }
    {  // (d) cancelled, and a new one before the next sample: the game sees the first go
        FingerQueue q;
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
        FingerQueue q;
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
        CHECK(!q.busy());
    }
    for (int taps = 0; taps < 40; taps++) {  // whatever does not fit, its end included, leaves nothing held
        FingerQueue q;
        q.begin(1, 0);
        samples(q, taps % 3);
        for (int k = 0; k < taps; k++) q.tap(5, 0);
        q.move(2, 0, true);
        q.end();
        samples(q, int(FingerQueue::kMax) + 1);
        CHECK(!q.busy());
        EXPECT(q, "-");
    }
    FingerQueue q;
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
    CHECK(!q.busy());
    q.begin(1, 0);  // before the game saw it; and the tap that waits for a drag goes too
    q.move(2, 0, true);
    q.tap(3, 0);
    q.clear();
    EXPECT(q, "- -");
    q.begin(4, 0);  // the next one works
    q.end();
    EXPECT(q, "S4 E4 -");
}

// Anything, in any order: a touch starts after none or an end, holds or ends only once started, where it was begun,
// and all of them end.
static void anything() {
    std::mt19937 rng(1);
    FingerQueue q;
    bool held = false;
    for (int k = 0; k < 200000; k++) {
        const int x = int(rng() % 1000);
        switch (rng() % 12) {
            case 0: case 1: q.begin(x, 0); break;
            case 2: case 3: q.end(); break;
            case 4: q.cancel(); break;
            case 5: q.tap(x, 0); break;
            case 6: q.move(x, 0, rng() % 2); break;
            case 7: if (rng() % 20 == 0) q.clear(); break;
            default: {
                const State s = q.sample().state;
                if (s == State::Start ? held : s != State::None && !held) {
                    CHECK(!"a sample out of order");
                    return;
                }
                held = s == State::Start || s == State::Held;
            }
        }
    }
    q.cancel();
    samples(q, int(FingerQueue::kMax) + 3);
    CHECK(!q.busy());
}

int main() {
    touches();
    cancels();
    two_thumbs();
    full_and_clear();
    anything();
    if (g_failed) std::printf("%d check(s) failed\n", g_failed);
    else std::printf("finger_queue: all checks passed\n");
    return g_failed ? 1 : 0;
}
