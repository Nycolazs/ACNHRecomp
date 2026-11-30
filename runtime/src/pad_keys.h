// The PC keyboard's keys on the pad (platform_sdl.cpp, platform_linux.cpp, platform_mac.cpp). No SDL calls here:
// tests/pad_keys_test.cpp.
#pragma once
#include <cstdint>

#include "platform.h"

namespace nx::plat {

// A key that types may be the first letter of the game's text entry, which must not press a button of the pad too.
// Unless the game reports its text entry (keyboard_state_known), the only sign of it is that the game turns a key
// into a character; one it does not turn into one (a full text, say) looks like a key outside of it, and is a button
// there too when held for long enough. So such a key is a button only while it is held, after 120 ms and two frames presented since it was pressed (one whole frame in which
// the game could type it, also when a frame takes long), and not at all if the keys typed at any time since then:
// that they no longer do may only be because this key gave no character. A key let go before is no button.
//
// For a stick a key counts at once: in the text entry it only moves the cursor.
class PadKeys {
public:
    static constexpr int kKeys = 512;  // SDL_SCANCODE_COUNT

    struct Game {
        uint64_t frame = 0;   // the frames it presented
        bool known = false;   // keyboard_state_known()
        bool typing = false;  // keyboard_typing()
    };

    // Each sample. held: SDL_GetKeyboardState, null while the window does not have the focus.
    void update(const bool* held, uint64_t now_ms, const Game& game) {
        for (int i = 0; i < kKeys; i++) {
            Key& k = keys_[i];
            if (!held || !held[i]) {
                k = {};
                continue;
            }
            if (!k.held) k = {true, false, false, now_ms, game.frame};
            k.typed |= game.typing;
            k.button = !key_types(i) || (!k.typed && (game.known || (now_ms - k.ms >= 120 && game.frame >= k.frame + 2)));
        }
    }

    bool held(int key) const { return key > 0 && key < kKeys && keys_[key].held; }      // for a stick
    bool button(int key) const { return key > 0 && key < kKeys && keys_[key].button; }  // for a button

private:
    struct Key {
        bool held = false, typed = false, button = false;
        uint64_t ms = 0, frame = 0;  // when it was pressed
    };
    Key keys_[kKeys];
};

}  // namespace nx::plat
