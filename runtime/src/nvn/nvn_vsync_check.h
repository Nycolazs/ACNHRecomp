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
    enum Result { kSame, kTooFast };

    // Any thread: vsync is trusted on a display of this refresh rate.
    bool trusted(int hz) const { return off_hz_.load(std::memory_order_relaxed) != hz; }

    // Each game frame, on the game's thread: what it took, what its present interval asks for, the display's rate.
    Result frame(uint64_t took_ns, uint64_t asked_ns, int hz) {
        if (hz != hz_ || trusted(hz) != was_trusted_) reset(), hz_ = hz, was_trusted_ = trusted(hz);
        took_ += took_ns, asked_ += asked_ns;
        if (++frames_ < kFrames) return kSame;
        speed_ = double(asked_) / double(took_ ? took_ : 1);
        frames_ = 0, took_ = asked_ = 0;
        // Faster by a third, twice in a row: not what a hitch does (it makes frames longer, and the few queued frames
        // that follow it do not make up a quarter of 120), nor a window that was just shown.
        fast_ = speed_ > 4.0 / 3.0 ? fast_ + 1 : 0;
        if (!was_trusted_ || fast_ < 2) return kSame;
        off_hz_.store(hz, std::memory_order_relaxed);
        return kTooFast;
    }

    // Not paced by vsync at all now (minimized, VSync off): what was counted so far says nothing.
    void reset() { frames_ = fast_ = 0, took_ = asked_ = 0; }

    double speed() const { return speed_; }  // of the last 120 frames, 1: the frame rate asked for

private:
    static constexpr int kFrames = 120;
    std::atomic<int> off_hz_{0};  // the refresh rate at which vsync is not trusted, 0: none
    int hz_ = 0, frames_ = 0, fast_ = 0;
    bool was_trusted_ = true;
    uint64_t took_ = 0, asked_ = 0;
    double speed_ = 1;
};

}  // namespace nx::nvn
