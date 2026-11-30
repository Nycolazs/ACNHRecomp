// Which controller drives player 1 (runtime/src/pad_choice.h). Standalone:
//   c++ -std=c++20 -Iruntime/src tests/pad_choice_test.cpp
// or through CMake (-DNX_TESTS=ON, ctest). Exit code 0: every case passed.
#include <cstdio>
#include <cstdlib>

#include "pad_choice.h"

using nx::plat::PadChoice;

namespace {

int g_failed = 0;
void expect(bool ok, const char* what, int line) {
    if (!ok) std::printf("FAIL line %d: %s\n", line, what), g_failed++;
}
#define EXPECT(x) expect((x), #x, __LINE__)

constexpr uint64_t kA = 1, kB = 2;

struct Host {
    PadChoice choice;
    std::vector<PadChoice::Pad> pads;
    uint64_t ms = 1000;
    uint32_t used = 0;
    int changes = 0;  // of the one in use

    PadChoice::Pad& pad(uint32_t id) {
        for (auto& p : pads)
            if (p.id == id) return p;
        std::abort();
    }
    void run(uint64_t time) {
        for (const uint64_t end = ms + time; ms < end; ms += 2) {
            const uint32_t now = choice.choose(pads, ms);
            if (used && now != used) changes++;
            used = now;
        }
    }
    void tap(uint32_t id, uint64_t button = kA, uint64_t time = 80) {
        pad(id).buttons |= button;
        run(time);
        pad(id).buttons &= ~button;
        run(200);
    }
    // One press on two copies of a controller, the second `late` ms after the first.
    void tap_both(uint32_t first, uint32_t second, uint64_t late) {
        pad(first).buttons |= kA;
        run(late);
        pad(second).buttons |= kA;
        run(80);
        pad(first).buttons &= ~kA;
        run(late);
        pad(second).buttons &= ~kA;
        run(100);
    }
};

void one() {
    Host h;
    h.run(10);
    EXPECT(h.used == 0);
    h.pads = {{1}};
    h.run(2);
    EXPECT(h.used == 1);  // at once, without a press
    h.tap(1);
    EXPECT(h.used == 1);
}

void silent_first() {  // the first one gives no input: the press of another takes over
    Host h;
    h.pads = {{1}, {2}, {3}};
    h.run(100);
    EXPECT(h.used == 1);
    h.pad(2).buttons = kA;
    h.run(40);
    EXPECT(h.used == 1);
    h.run(20);
    EXPECT(h.used == 2);
    h.pad(2).buttons = 0;
    h.run(100);
    h.tap(2, kB);
    EXPECT(h.used == 2 && h.changes == 1);
    h.tap(3, kB, 10);  // a short tap too
    EXPECT(h.used == 3);
    h.tap(1);
    EXPECT(h.used == 1);
}

void held_when_it_connects() {
    Host h;
    h.pads = {{1}};
    h.tap(1);
    h.pads.push_back({2, kA | kB});
    h.run(5000);
    h.tap(1);
    EXPECT(h.used == 1 && h.changes == 0);
    h.pad(2).buttons = kB;  // let go, pressed: now it counts
    h.run(100);
    EXPECT(h.used == 1);
    h.pad(2).buttons |= kA;
    h.run(60);
    EXPECT(h.used == 2);
    // In use, its other button stays down, stuck. The first controller takes over again all the same.
    h.pad(2).buttons = kB;
    h.run(500);
    h.tap(1);
    EXPECT(h.used == 2);  // not yet: it was used half a second ago
    h.run(2000);
    h.tap(1);
    EXPECT(h.used == 1);
    h.tap(1);
    EXPECT(h.used == 1 && h.changes == 2);
    Host first;  // the only one, held when it connects
    first.pads = {{1, kA}};
    first.run(10);
    EXPECT(first.used == 1);
    first.run(3000);
    first.pads.push_back({2});
    first.run(10);
    first.tap(2);
    EXPECT(first.used == 2);
}

void stuck_trigger() {
    Host h;
    h.pads = {{1}};
    h.tap(1);
    h.pads.push_back({2, 0, 16384, 0});
    h.run(100);
    h.pads.push_back({3, 0, 0, 0});  // reported at rest at first, half way then
    h.run(10);
    h.pad(3).right_trigger = 16384;
    h.run(100);
    for (int k = 0; k < 200; k++) {  // noise around the threshold
        h.pad(2).left_trigger = k % 2 ? 11900 : 12100;
        h.pad(3).right_trigger = k % 2 ? 12100 : 5000;
        h.run(20);
    }
    EXPECT(h.used == 1 && h.changes == 0);
    h.tap(1);
    EXPECT(h.used == 1);
    // The one in use has the stuck trigger: the other's press takes over.
    Host s;
    s.pads = {{1, 0, 32767, 32767}, {2}};
    s.run(100);
    s.tap(2);
    EXPECT(s.used == 2);
    // Its trigger is how a remapped controller in use reacts to the other copy's button.
    Host r;
    r.pads = {{1}, {2}};
    r.run(100);
    for (int k = 0; k < 10; k++) {
        r.pad(2).buttons = kA;
        r.run(6);
        r.pad(1).left_trigger = 32767;
        r.run(100);
        r.pad(2).buttons = 0;
        r.pad(1).left_trigger = 0;
        r.run(100);
    }
    EXPECT(r.used == 1 && r.changes == 0);
}

void copies() {  // whichever comes first, the first of SDL's list is used, all the time
    for (uint64_t late : {0, 2, 10, 30, 48})
        for (int first : {1, 2, 0}) {  // 0: in turns
            Host h;
            h.pads = {{1}, {2}};
            h.run(100);
            for (int k = 0; k < 20; k++) {
                const uint32_t a = first ? uint32_t(first) : 1 + k % 2;
                h.tap_both(a, 3 - a, late);
            }
            EXPECT(h.used == 1 && h.changes == 0);
            // A button the remapping leaves out, pressed now and then.
            for (int k = 0; k < 20; k++) {
                h.tap(2, kB);
                h.tap_both(2, 1, late);
            }
            EXPECT(h.used == 1 && h.changes == 0);
            for (int k = 0; k < 6; k++) h.tap(2, kB);  // the first one no longer reacts
            EXPECT(h.used == 2 && h.changes == 1);
            h.tap_both(2, 1, late);  // it does again
            EXPECT(h.used == 1 && h.changes == 2);
            h.tap(2, kB);
            EXPECT(h.used == 1);
        }
}

void removed() {
    Host h;
    h.pads = {{1}, {2}};
    h.run(100);
    h.tap(2);
    EXPECT(h.used == 2);
    h.pad(2).buttons = kA;  // unplugged with a button down
    h.run(20);
    h.pads = {{1}};
    h.run(2);
    EXPECT(h.used == 1);
    h.pads = {{1}, {5, kA}};  // back with another id, its button still down
    h.run(1000);
    EXPECT(h.used == 1);
    h.pad(5).buttons = 0;
    h.run(50);
    h.tap(5);
    EXPECT(h.used == 5);
    h.pads = {};
    h.run(10);
    EXPECT(h.used == 0);
    h.pads = {{6}, {7}};
    h.run(2);
    EXPECT(h.used == 6);
    h.pads = {{8}, {6}, {7}};  // a new one before the one in use, as the base: that one stays
    h.run(100);
    h.tap(6);
    EXPECT(h.used == 6);
    h.tap_both(6, 8, 4);  // unless it is a copy of it
    EXPECT(h.used == 8);
}

void busy() {  // being played with, a button held: another's press does not interrupt it
    Host h;
    h.pads = {{1}, {2}};
    h.run(100);
    h.pad(1).buttons = kB;
    h.run(1000);
    h.tap(2);
    EXPECT(h.used == 1);
}

}  // namespace

int main() {
    one();
    silent_first();
    held_when_it_connects();
    stuck_trigger();
    copies();
    removed();
    busy();
    if (!g_failed) std::printf("pad_choice_test: ok\n");
    return g_failed != 0;
}
