// The frame rate's upper limit while the display's vsync paces the game (pace_present, nvn_queue.cpp). No OS calls
// here: tests/pacing_test.cpp.
#pragma once
#include <algorithm>
#include <cstdint>
#include <utility>

namespace nx::nvn {

// VSync alone capped the frame rate, at whatever the display really does: a FIFO queue that is not held to the refresh
// rate reported for the window's display (another display's, none at all, a wrong rate) let the game run too fast.
//
// Game frames may be up to 5% faster than their present intervals ask, over 12 frames of reserve: more than vsync
// makes them where it works (at most 3%: refresh_is_multiple_of_60) and than the queued frames after a hitch, so it
// does nothing there. If it has to hold more than nine frames in ten until that adds up (300 in a row, at the earliest),
// vsync does not pace the game, and a timer does, at the exact rate. A game that stalls more often than that (the
// frames that catch up are not held) may stay up to 5% too fast instead. Vsync is tried again after 1 minute, 2, 4, ...
// up to 32 (and, without making that longer, when the window is shown again, gets the focus or is on another display,
// at most every 10 s), still within the 5%: a retry that fails cannot be felt much. Where vsync works again, it goes on
// as if nothing had happened.
//
// Frames that are not presented (minimized) say nothing about vsync: a timer holds them, apart from all of the above.
class FrameCap {
public:
    // Each game frame: the time, the one its present interval asks for, plat::window_shown_count(), whether the game's
    // frames are being presented. The time it may go on at (`now`: at once).
    uint64_t frame(uint64_t now, uint64_t asked, uint64_t shown, bool presented) {
        const uint64_t reserve = kReserve * asked;
        if (!presented) {
            if (!hidden_) hidden_ = true, hidden_since_ = now, hidden_next_ = now;
            return timed(hidden_next_, now, asked);
        }
        if (std::exchange(hidden_, false)) {
            held_ = 0;
            vsync_since_ += now - hidden_since_;
            if (!timer_) next_ = std::min(next_, now);  // the whole reserve
        }
        if (timer_) {  // an event stays pending until it can be used
            const bool event = shown != shown_ && now - timer_since_ >= kShownRetry;
            if (now < retry_ && !event) return timed(next_, now, asked);
            by_event_ = now < retry_;
            timer_ = false, held_ = 0, vsync_since_ = now;
            next_ = now + reserve, asked_ = asked;  // without the reserve
        } else if (shown != shown_) {
            held_ = 0;  // what was held before is not about the window as it is now
        }
        shown_ = shown;
        // Another interval: as many frames of the reserve used as before, not as much time (2 to 1 held a frame 0.2 s).
        if (asked != asked_ && asked_ && next_ > now) next_ = now + (next_ - now) * asked / asked_;
        asked_ = asked;
        uint64_t at = now;
        if (next_ > now + reserve) at = next_ - reserve, held_++;
        else held_ -= std::min<uint64_t>(held_, 9);
        next_ = std::max(next_, at) + asked * 20 / 21;
        if (held_ >= kHeld) {
            if (!wait_ || at - vsync_since_ > kWorked) wait_ = kFirstWait;  // vsync had worked: not the same failure
            else if (!by_event_) wait_ = std::min(wait_ * 2, kLastWait);
            timer_ = true, timer_since_ = at, retry_ = at + wait_, next_ = at + asked;
        }
        return at;
    }

    bool timer() const { return timer_; }
    uint64_t retry() const { return retry_; }  // with the timer: when vsync is tried again

private:
    static uint64_t timed(uint64_t& next, uint64_t now, uint64_t asked) {  // as pace_present's
        const uint64_t at = std::max(now, next);
        next = (next > now || now - next < asked ? next : now) + asked;
        return at;
    }

    static constexpr uint64_t kSecond = 1'000'000'000, kReserve = 12, kHeld = 300;
    static constexpr uint64_t kFirstWait = 60 * kSecond, kLastWait = 32 * kFirstWait, kShownRetry = 10 * kSecond;
    static constexpr uint64_t kWorked = 60 * kSecond;
    bool timer_ = false, by_event_ = false;  // by_event_: vsync is being tried because of an event
    bool hidden_ = false;  // the last frame was not presented
    uint64_t hidden_since_ = 0, hidden_next_ = 0;
    uint64_t next_ = 0, asked_ = 0, held_ = 0, shown_ = 0;
    uint64_t vsync_since_ = 0, timer_since_ = 0, retry_ = 0, wait_ = 0;  // wait_: the last one
};

}  // namespace nx::nvn
