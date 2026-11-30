// The frame rate's upper limit while the display's vsync paces the game (pace_present, nvn_queue.cpp). No OS calls
// here: tests/pacing_test.cpp.
#pragma once
#include <algorithm>
#include <cstdint>

namespace nx::nvn {

// VSync alone capped the frame rate, at whatever the display really does: a FIFO queue that is not held to the refresh
// rate reported for the window's display (another display's, none at all, a wrong rate) let the game run too fast.
//
// Game frames may be up to 5% faster than their present intervals ask, over 12 frames of reserve: more than vsync
// makes them where it works (at most 3%: refresh_is_multiple_of_60) and than the queued frames after a hitch, so it
// does nothing there. If it has to hold 300 frames in a row, vsync does not pace the game, and a timer does, at the
// exact rate. Vsync is tried again after 1 minute, 2, 4, ... up to 32 (and when the window is shown again, gets the
// focus or is on another display, at most every 10 s), still within the 5%: a retry that fails cannot be felt much.
// Where vsync works again, it goes on as if nothing had happened.
class FrameCap {
public:
    // Each game frame: the time, the one its present interval asks for, plat::window_shown_count(). The time it may go
    // on at (`now`: at once).
    uint64_t frame(uint64_t now, uint64_t asked, uint64_t shown) {
        const uint64_t reserve = kReserve * asked;
        if (timer_ && (now >= retry_ || (shown != shown_ && now - timer_since_ >= kShownRetry))) {
            timer_ = false, held_ = 0, vsync_since_ = now;
            next_ = now + reserve;  // without the reserve
        }
        shown_ = shown;
        uint64_t at = now;
        if (timer_) {  // as pace_present's
            at = std::max(now, next_);
            next_ = (next_ > now || now - next_ < asked ? next_ : now) + asked;
            return at;
        }
        if (next_ > now + reserve) at = next_ - reserve, held_++;
        else held_ = 0;
        next_ = std::max(next_, at) + asked * 20 / 21;
        if (held_ >= kHeld) {
            if (at - vsync_since_ > kWorked) wait_ = kFirstWait;  // vsync had worked: not the same failure as before
            timer_ = true, timer_since_ = at, retry_ = at + wait_, next_ = at + asked;
            wait_ = std::min(wait_ * 2, kLastWait);
        }
        return at;
    }

    bool timer() const { return timer_; }
    uint64_t retry() const { return retry_; }  // with the timer: when vsync is tried again

private:
    static constexpr uint64_t kSecond = 1'000'000'000, kReserve = 12, kHeld = 300;
    static constexpr uint64_t kFirstWait = 60 * kSecond, kLastWait = 32 * kFirstWait, kShownRetry = 10 * kSecond;
    static constexpr uint64_t kWorked = 60 * kSecond;
    bool timer_ = false;
    uint64_t next_ = 0, held_ = 0, shown_ = 0;
    uint64_t vsync_since_ = 0, timer_since_ = 0, retry_ = 0, wait_ = kFirstWait;
};

}  // namespace nx::nvn
