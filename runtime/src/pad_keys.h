// The PC keyboard's keys as the game sees them, on the pad and on its USB keyboard (platform_sdl.cpp,
// platform_linux.cpp, platform_mac.cpp). No SDL calls here: tests/pad_keys_test.cpp.
#pragma once
#include <cstdint>

#include "platform.h"

namespace nx::plat {

// The game reads its input once a frame. A press lasts until it had a whole frame to see it, also when the key was let
// go before (a quick tap was lost), and one that comes before the game saw the last release waits for that.
//
// A key that types may be the first letter of the game's text entry, which must not press a pad button too. Only a
// game that does not report its text entry needs to be waited for (keyboard_state_known): until it turned the key into
// a character (then it is only that) or had a whole frame to do so, if it reads the keyboard at all. The press is then
// given to the pad, also when the key was let go meanwhile. (It had to be held for 120 ms.)
class PadKeys {
public:
    static constexpr int kKeys = 512;  // SDL_SCANCODE_COUNT

    struct Game {
        uint64_t frame = 0;   // the frames it presented
        uint64_t typed = 0;   // keyboard_typed()
        bool known = false;   // keyboard_state_known()
        bool typing = false;  // keyboard_typing()
        bool reads = false;   // keyboard_read()
    };

    // A key-down event (not a repeat): a key pressed and let go between two samples counts too.
    void pressed(int key) {
        if (key >= 0 && key < kKeys) keys_[key].hit = true;
    }

    // Each sample. held: SDL_GetKeyboardState, null while the window does not have the focus.
    void update(const bool* held, uint64_t now_ms, const Game& game) {
        now_ = now_ms, frame_ = game.frame;
        for (int i = 0; i < kKeys; i++) {
            Key& k = keys_[i];
            if (!held) {
                k = {};
                continue;
            }
            const bool press = k.hit || (held[i] && !k.held);
            k.hit = false, k.held = held[i];
            step(k.down, press, k.held, false);
            if (!key_types(i)) continue;
            if (press) k.typed = game.typed;
            step(k.button, press, k.held, game.known ? false : game.reads, !game.known && game.typing);
            if (game.known ? press && game.typing : k.button.state == kWait && game.typed != k.typed)
                k.button.state = kUp;  // a character
            // Pressed in a text entry that gave no character and did not close either.
            if (k.button.state == kWait && !k.held && now_ - k.button.ms > 500) k.button.state = kUp;
        }
    }

    // Held, or let go before the game had a frame to see it.
    bool down(int key) const { return key > 0 && key < kKeys && keys_[key].down.state == kDown; }
    // The same for the pad's buttons: not a key that types while it may be a character.
    bool button(int key) const {
        return key > 0 && key < kKeys && (key_types(key) ? keys_[key].button : keys_[key].down).state == kDown;
    }

private:
    enum State : uint8_t { kUp, kWait, kDown };
    struct Press {
        State state = kUp;
        bool again = false;  // pressed again before the game saw the last release
        uint64_t ms = 0, frame = 0;  // when this state began
    };
    struct Key {
        bool held = false, hit = false;
        Press down, button;
        uint64_t typed = 0;
    };

    // Two more frames presented: the game had one from its start to its end. At most 120 ms (a loading screen).
    bool frame_passed(const Press& p) const { return frame_ >= p.frame + 2 || now_ - p.ms >= 120; }

    void step(Press& p, bool press, bool held, bool wait, bool blocked = false) {
        if (press) p = {kWait, p.state == kDown, now_, frame_};
        if (p.state == kWait && !blocked && (!(wait || p.again) || frame_passed(p))) p = {kDown, false, now_, frame_};
        else if (p.state == kDown && !held && frame_passed(p)) p.state = kUp;
    }

    Key keys_[kKeys];
    uint64_t now_ = 0, frame_ = 0;
};

}  // namespace nx::plat
