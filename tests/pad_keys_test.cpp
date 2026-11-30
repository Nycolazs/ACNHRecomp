// The PC keyboard's keys on the pad (runtime/src/pad_keys.h). Standalone:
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

constexpr int kX = 27, kEnter = 40, kSpace = 44;  // USB usages, SDL's scancodes: two keys that type, one that does not

// The platform's loop samples each 2 ms; the game reads its input once a frame, right after it presented the last.
// Its text entry is like hle_hid.cpp sees it on 3.0.x: it types from the first key turned into a character until
// 250 ms after one that was not.
struct Host {
    PadKeys keys;
    PadKeys::Game game;
    bool held[PadKeys::kKeys] = {};
    int key = kSpace;
    uint64_t ms = 10'000, frame_ms = 33, next_frame = 10'000, probe = 0;
    bool text_entry = false, full = false;
    bool saw_button = false, saw_key = false, was_held = false;  // the game's last read, the last sample
    int buttons = 0, chars = 0;                                  // presses it saw on the pad and characters typed
    uint64_t pressed_for = 0;                                    // the first button press it saw: after how long

    uint64_t down_ms = 0;

    void sample(bool focused = true) {
        keys.update(focused ? held : nullptr, ms, game);
        if (held[key] && !was_held) {
            down_ms = ms;
            if (game.typing && !game.known && !probe) probe = ms;
        }
        was_held = held[key];
        if (probe && ms - probe > 250) probe = 0, game.typing = game.known && game.typing;
        ms += 2;
        if (ms < next_frame) return;
        next_frame = ms + frame_ms;
        game.frame++;
        const bool b = keys.button(key) && !game.typing, d = held[key];
        if (b && !saw_button && !buttons++) pressed_for = ms - down_ms;
        if (d && !saw_key && text_entry && !full) chars++, game.typing = true, probe = 0;
        saw_button = b, saw_key = d;
    }
    void run(uint64_t time) {
        for (const uint64_t end = ms + time; ms < end;) sample();
    }
    void stall(uint64_t time) { next_frame = ms + time; }  // the frame that begins now takes this long
    void tap(uint64_t time, uint64_t after) {
        held[key] = true;
        run(time);
        held[key] = false;
        run(after);
    }
};

void playing() {
    for (uint64_t frame_ms : {16, 33, 50})
        for (uint64_t start = 0; start < 50; start += 3) {
            for (int key : {kSpace, kEnter})
                for (bool known : {false, true}) {
                    Host h;
                    h.key = key, h.frame_ms = frame_ms, h.game.known = known;
                    h.run(100 + start);
                    h.tap(300, 300);
                    EXPECT(h.buttons == 1);
                    // At the game's next frame; a key that may type after 120 ms, or two frames if they take longer.
                    const uint64_t wait = key == kSpace && !known ? 120 : 0;
                    EXPECT(h.pressed_for >= wait && h.pressed_for <= wait + frame_ms + 6);
                }
            Host h;  // a stick direction, at once
            h.frame_ms = frame_ms;
            h.run(100 + start);
            h.held[kX] = true;
            h.sample();
            EXPECT(h.keys.held(kX) && !h.keys.button(kX));
        }
}

// The first letter in the text entry presses no button, nor does any after it.
void typing() {
    for (int key : {kSpace, kX})
        for (uint64_t frame_ms : {16, 33, 66, 100})
            for (uint64_t start = 0; start < 100; start += 7)
                for (uint64_t time : {30, 60, 90, 200, 400}) {
                    Host h;
                    h.key = key, h.frame_ms = frame_ms, h.text_entry = true;
                    h.run(200 + start);
                    for (int k = 0; k < 6; k++) h.tap(time, 130);
                    h.run(600);
                    EXPECT(h.buttons == 0);
                    EXPECT(time < frame_ms + 2 || h.chars == 6);
                }
}

// The frame in which the first letter is pressed takes long: no button, and a key still held then is typed.
void typing_stall() {
    for (int key : {kSpace, kX})
        for (uint64_t frame_ms : {16, 33, 66, 100})
            for (uint64_t stall : {150, 200, 300, 1000, 5000})
                for (uint64_t time : {20, 60, 90, 150, 250, 400, 1200, 6000}) {
                    Host h;
                    h.key = key, h.frame_ms = frame_ms, h.text_entry = true;
                    h.run(1000);
                    h.stall(stall);
                    h.run(10);
                    h.tap(time, 6000);
                    EXPECT(h.buttons == 0);
                    EXPECT(time < stall || h.chars == 1);
                }
}

// Full, the text entry turns no key into a character: 250 ms after such a key it looks closed (hle_hid.cpp).
void typing_full() {
    for (int key : {kSpace, kX})
        for (uint64_t frame_ms : {16, 33, 66})
            for (uint64_t time : {30, 80, 110}) {
                Host h;
                h.key = key, h.frame_ms = frame_ms, h.text_entry = true;
                h.run(200);
                for (int k = 0; k < 3; k++) h.tap(110, 100);
                h.full = true;
                for (int k = 0; k < 6; k++) h.tap(time, 120);
                h.run(600);
                EXPECT(h.chars == 3 && h.buttons == 0);
                // Already full when it opened: no sign of it at all.
                Host f;
                f.key = key, f.frame_ms = frame_ms, f.text_entry = f.full = true;
                f.run(200);
                for (int k = 0; k < 6; k++) f.tap(time, 120);
                EXPECT(f.buttons == 0);
            }
    // Pressed while it typed and held for longer than those 250 ms: still no button; the next press is one again.
    Host h;
    h.text_entry = true;
    h.run(200);
    h.tap(60, 200);
    h.text_entry = false;
    h.tap(1500, 100);
    EXPECT(h.chars == 1 && h.buttons == 0 && !h.game.typing);
    h.tap(300, 100);
    EXPECT(h.buttons == 1);
    // The same for a game that reports its text entry, which closes while the key is held.
    Host k;
    k.game.known = k.game.typing = true;
    k.held[kSpace] = true;
    k.run(100);
    k.game.typing = false;
    k.run(500);
    EXPECT(k.buttons == 0);
}

// Taps in quick succession: each press counts by itself, the third one too.
void third_tap() {
    for (uint64_t frame_ms : {16, 33, 50})
        for (uint64_t gap : {2, 20, 60}) {
            Host h;
            h.frame_ms = frame_ms;
            h.run(100);
            for (int k = 0; k < 8; k++) h.tap(80, gap);  // 80 ms each: together long enough, but none of them is
            EXPECT(h.buttons == 0);
        }
    for (uint64_t gap : {60, 100}) {
        Host h;
        h.key = kEnter;
        h.run(100);
        for (int k = 0; k < 6; k++) h.tap(60, gap);
        EXPECT(h.buttons == 6);
    }
}

void focus() {
    Host h;
    h.held[kSpace] = true;
    h.run(300);
    EXPECT(h.keys.held(kSpace) && h.keys.button(kSpace));
    h.sample(false);
    EXPECT(!h.keys.held(kSpace) && !h.keys.button(kSpace));
    h.sample();
    EXPECT(h.keys.held(kSpace) && !h.keys.button(kSpace));  // counted from now
    EXPECT(!h.keys.held(0) && !h.keys.held(-1) && !h.keys.button(PadKeys::kKeys));
}

}  // namespace

int main() {
    playing();
    typing();
    typing_stall();
    typing_full();
    third_tap();
    focus();
    if (!g_failed) std::printf("pad_keys_test: ok\n");
    return g_failed != 0;
}
