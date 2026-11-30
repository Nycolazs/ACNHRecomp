// Which controller drives player 1 on Windows, where one does (platform_sdl.cpp). No SDL calls here:
// tests/pad_choice_test.cpp.
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace nx::plat {

// The first of SDL's list, as long as it is connected, unless another one's button is pressed and it does not react:
// it is one that gives no input (a receiver, another program's virtual controller, an interface of the controller that
// stays silent). The one in use is passed on at once; only the change takes kTogether.
//
// - Buttons already down when a controller connects do not count until they are pressed again, nor do triggers make a
//   controller take over (some rest half way), but they show that the one in use reacts.
// - Two that react to the same press, within kTogether of each other, are copies of one controller (the real one and
//   DS4Windows' virtual one, say): the first in SDL's list is the one in use. Each such press (up to 5) also makes the
//   other copy's next press alone not count: a button the remapping leaves out.
// - While the one in use has a button down that changed in the last kBusy, it is being played with; one that stays
//   down longer may be stuck.
class PadChoice {
public:
    struct Pad {
        uint32_t id = 0;
        uint64_t buttons = 0;                      // without the triggers
        int left_trigger = 0, right_trigger = 0;  // 0..32767
    };

    // Each sample: the open controllers in SDL's order. The id of the one in use, 0: none.
    uint32_t choose(const std::vector<Pad>& pads, uint64_t now_ms) {
        std::vector<Known> known;
        for (const Pad& p : pads) {
            const auto old = std::find_if(known_.begin(), known_.end(), [&](const Known& k) { return k.id == p.id; });
            Known k = old != known_.end() ? *old : Known{};
            uint64_t down = p.buttons;
            if (p.left_trigger > (k.down & kLeftTrigger ? kTriggerUp : kTriggerDown)) down |= kLeftTrigger;
            if (p.right_trigger > (k.down & kRightTrigger ? kTriggerUp : kTriggerDown)) down |= kRightTrigger;
            if (old == known_.end()) {
                k.id = p.id;
            } else if (down != k.down) {
                k.changed = now_ms;
                const uint64_t pressed = down & ~k.down;
                if (pressed) k.pressed = now_ms, k.any = true;
                if ((pressed & ~(kLeftTrigger | kRightTrigger)) && !k.waits) k.waits = true, k.since = now_ms;
            }
            k.down = down;
            known.push_back(k);
        }
        known_ = std::move(known);
        auto used = find(used_);
        if (used == known_.end()) {
            used = known_.begin();
            used_ = used != known_.end() ? used->id : 0;
            for (Known& k : known_) k.waits = false, k.together = 0;
            return used_;
        }
        used->waits = false;
        for (auto k = known_.begin(); k != known_.end(); ++k) {
            if (!k->waits) continue;
            if (used->any && used->pressed + kTogether >= k->since && used->pressed <= k->since + kTogether) {
                k->waits = false;
                k->together = std::min(k->together + 1, 5);
                if (k < used) return use(*used, *k);
            } else if (now_ms - k->since > kTogether) {
                k->waits = false;
                const bool busy = (used->down & ~(kLeftTrigger | kRightTrigger)) && now_ms - used->changed < kBusy;
                if (busy) continue;
                if (k->together) k->together--;
                else return use(*used, *k);
            }
        }
        return used_;
    }

private:
    static constexpr uint64_t kTogether = 50, kBusy = 2000;  // ms
    static constexpr int kTriggerDown = 12000, kTriggerUp = 6000;
    static constexpr uint64_t kLeftTrigger = 1ull << 62, kRightTrigger = 1ull << 63;
    struct Known {
        uint32_t id = 0;
        uint64_t down = 0, pressed = 0, changed = 0;  // what is down, when something was pressed and changed
        bool any = false;                             // something was pressed
        bool waits = false;                           // a press at `since` the one in use has not reacted to yet
        uint64_t since = 0;
        int together = 0;  // presses together with the one in use
    };

    std::vector<Known>::iterator find(uint32_t id) {
        return std::find_if(known_.begin(), known_.end(), [&](const Known& k) { return k.id == id; });
    }
    uint32_t use(Known& used, Known& next) {
        used.together = next.together, next.together = 0;
        for (Known& k : known_) k.waits = false;
        return used_ = next.id;
    }

    std::vector<Known> known_;
    uint32_t used_ = 0;
};

}  // namespace nx::plat
