// The PC keyboard's keys as the game sees them (runtime/src/pad_keys.h). Standalone:
//   c++ -std=c++20 -Iruntime/src -Iruntime/include tests/pad_keys_test.cpp
// or through CMake (-DNX_TESTS=ON, ctest). Exit code 0: every case passed.
#include <cstdio>

#include "pad_keys.h"

using nx::plat::PadKeys;

namespace {

int g_failed = 0;
void expect(bool ok, const char* what, int line) {
    if (!ok) std::printf("FAIL line %d: %s\n", line, what), g_failed++;
}
#define EXPECT(x) expect((x), #x, __LINE__)

constexpr int kSpace = 44, kEnter = 40;  // a key that types, one that does not (USB usages, SDL's scancodes)

// The platform's loop samples each 2 ms; the game reads its input at the start of each frame.
struct Host {
    PadKeys keys;
    PadKeys::Game game;
    bool held[PadKeys::kKeys] = {};
    uint64_t ms = 10'000, frame_ms = 33;
    int key = kSpace;
    bool text_entry = false;             // open: the game turns a key it sees pressed into a character
    bool saw_button = false, saw_key = false;  // the game's last read
    int buttons = 0, chars = 0;          // presses it saw on the pad and on its keyboard
    uint64_t first_button = 0;           // when it saw the first one

    void sample(bool focused = true) {
        keys.update(focused ? held : nullptr, ms, game);
        ms += 2;
        if (ms / frame_ms == (ms - 2) / frame_ms) return;
        game.frame++;
        const bool b = keys.button(key) && !game.typing, d = keys.down(key);
        if (b && !saw_button && !buttons++) first_button = ms;
        if (d && !saw_key && text_entry) chars++, game.typed++, game.typing = true;
        saw_button = b, saw_key = d;
    }
    void run(uint64_t time) {
        for (const uint64_t end = ms + time; ms < end;) sample();
    }
    void tap(uint64_t time, uint64_t after) {
        keys.pressed(key);
        held[key] = true;
        if (time) run(time);  // 0: let go before the next sample
        held[key] = false;
        run(after);
    }
};

void taps() {
    for (int key : {kSpace, kEnter})
        for (uint64_t frame_ms : {8, 16, 33, 66})
            for (bool reads : {false, true})
                for (bool known : {false, true})
                    for (uint64_t start = 0; start < 70; start += 6)
                        for (uint64_t time : {0, 10, 30, 60, 100}) {
                            Host h;
                            h.key = key, h.frame_ms = frame_ms, h.game.reads = reads, h.game.known = known;
                            h.run(100 + start);
                            const uint64_t at = h.ms;
                            h.tap(time, 600);
                            EXPECT(h.buttons == 1 && !h.keys.down(key) && !h.keys.button(key));
                            // At the game's next frame; a key that may type, up to two frames later.
                            const bool waits = key == kSpace && reads && !known;
                            EXPECT(h.first_button - at <= (waits ? 3 * frame_ms : frame_ms) + 6);
                        }
}

void fast_presses() {  // 8 a second, at 30 fps
    for (bool reads : {false, true})
        for (uint64_t start = 0; start < 33; start += 3) {
            Host h;
            h.game.reads = reads;
            h.run(100 + start);
            for (int k = 0; k < 10; k++) h.tap(60, 66);
            h.run(300);
            EXPECT(h.buttons == 10);
        }
}

void text_entry() {
    for (uint64_t frame_ms : {16, 33})
        for (uint64_t start = 0; start < 33; start += 3)
            for (uint64_t time : {0, 30, 60, 200}) {
                Host h;
                h.frame_ms = frame_ms, h.game.reads = true, h.text_entry = true;
                h.run(100 + start);
                h.tap(time, 100);
                EXPECT(h.chars == 1 && h.buttons == 0);  // the first letter presses no button
                for (int k = 0; k < 5; k++) h.tap(60, 70);
                EXPECT(h.chars == 6 && h.buttons == 0);
                // Closed: the next press tells, 250 ms later (hle_hid.cpp), and is given to the pad.
                h.text_entry = false;
                h.tap(60, 190);
                EXPECT(h.buttons == 0);
                h.game.typing = false;
                h.run(200);
                EXPECT(h.buttons == 1 && h.chars == 6);
            }
}

void focus() {
    Host h;
    h.tap(0, 2);
    EXPECT(h.keys.down(kSpace));
    h.sample(false);
    EXPECT(!h.keys.down(kSpace));
    h.run(200);
    EXPECT(!h.keys.down(kSpace));
    EXPECT(!h.keys.down(0) && !h.keys.down(-1) && !h.keys.button(PadKeys::kKeys));
}

}  // namespace

int main() {
    taps();
    fast_presses();
    text_entry();
    focus();
    if (!g_failed) std::printf("pad_keys_test: ok\n");
    return g_failed != 0;
}
