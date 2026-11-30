// Whether the display's vsync holds the game to its frame rate (present_vsync_paced, nvn_vk.cpp). No Vulkan here:
// tests/pacing_test.cpp.
#pragma once
#include <atomic>
#include <cstdint>

namespace nx::nvn {

// Compares the game's frame times with the ones its present intervals ask for, 120 frames at a time. At a refresh rate
// where vsync does not hold them the timer paces the game instead (pace_present), until the window is on a display of
// another rate.
class VsyncCheck {
public:
    enum Result { kSame, kTooFast, kTooSlow, kSlowAnyway };

    // Any thread: vsync is trusted on a display of this refresh rate.
    bool trusted(int hz) const { return off_hz_.load(std::memory_order_relaxed) != hz; }

    // The presenting thread, each game frame presented again for the refreshes between two: the shortest of those
    // repeats. They draw next to nothing, so it is the wait for the display.
    void repeated(uint64_t ns) { repeat_ns_ += ns, repeats_++; }

    // Each game frame, on the game's thread: what it took, what its present interval asks for, the display's rate.
    Result frame(uint64_t took_ns, uint64_t asked_ns, int hz) {
        if (hz != hz_) trial_speed_ = 0;
        if (hz != hz_ || trusted(hz) != was_trusted_) reset(), hz_ = hz, was_trusted_ = trusted(hz);
        took_ += took_ns, asked_ += asked_ns;
        if (++frames_ < kFrames) return kSame;
        speed_ = double(asked_) / double(took_ ? took_ : 1);
        const uint64_t repeats = repeats_.exchange(0), repeat_ns = repeat_ns_.exchange(0);
        frames_ = 0, took_ = asked_ = 0;
        if (!was_trusted_) {
            // The timer after kTooSlow: kept if the game is faster with it. If not, something else slows it down.
            const double before = trial_speed_;
            trial_speed_ = 0;
            if (!before || speed_ > before * 1.25) return kSame;
            off_hz_.store(0, std::memory_order_relaxed);
            slow_anyway_hz_ = hz;
            return kSlowAnyway;
        }
        // Faster by a third, twice in a row: not what a hitch does (it makes frames longer, and the few queued frames
        // that follow it do not make up a quarter of 120), nor a window that was just shown.
        fast_ = speed_ > 4.0 / 3.0 ? fast_ + 1 : 0;
        if (fast_ >= 2) {
            off_hz_.store(hz, std::memory_order_relaxed);
            return kTooFast;
        }
        // Slower than three quarters, each repeat waiting clearly longer than a refresh: the display takes fewer presents than
        // its refresh rate. At 60 a second on a 240 Hz display, 4 of them a frame, 60 fps became 15.
        if (speed_ < 0.75 && hz != slow_anyway_hz_ && repeats >= kFrames * 3 / 4 &&
            double(repeat_ns) / double(repeats) > 1.5e9 / hz) {
            trial_speed_ = speed_;
            off_hz_.store(hz, std::memory_order_relaxed);
            return kTooSlow;
        }
        return kSame;
    }

    // Not paced by vsync at all now (minimized, VSync off): what was counted so far says nothing.
    void reset() { frames_ = fast_ = 0, took_ = asked_ = 0, repeats_ = repeat_ns_ = 0; }

    double speed() const { return speed_; }  // of the last 120 frames, 1: the frame rate asked for

private:
    static constexpr int kFrames = 120;
    std::atomic<int> off_hz_{0};  // the refresh rate at which vsync is not trusted, 0: none
    std::atomic<uint64_t> repeat_ns_{0}, repeats_{0};
    int hz_ = 0, frames_ = 0, fast_ = 0;
    int slow_anyway_hz_ = 0;   // the refresh rate at which the timer did not help (kSlowAnyway), 0: none
    double trial_speed_ = 0;   // the speed before the timer that kTooSlow started; 0: not on trial
    bool was_trusted_ = true;
    uint64_t took_ = 0, asked_ = 0;
    double speed_ = 1;
};

}  // namespace nx::nvn
