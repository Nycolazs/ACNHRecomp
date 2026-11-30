// Frames below their rate with each repeated present longer than a refresh: for the log only, the pacing does not
// depend on it. No Vulkan here: tests/pacing_test.cpp.
#pragma once
#include <cstdint>
#include <set>
#include <utility>

namespace nx::nvn {

// With VSync each game frame is presented for every refresh it lasts (gpu_present): 4 times at 60 fps on a 240 Hz
// display. If each of those took the time of a 60 Hz refresh, the game would run at a quarter of its frame rate; but a
// repeat also takes long when it waits for the GPU. What was measured goes into the log once for each refresh rate and
// count of repeats, after 240 frames of which at least 90% of each 120 were like that, none of them a stall.
class SlowPresents {
public:
    // Each game frame with repeats, on the presenting thread: the time since the previous one and the one its present
    // interval asks for, the shortest of its repeats, the display's reported rate. true: log speed() and present_ms().
    bool frame(uint64_t took_ns, uint64_t asked_ns, uint64_t shortest_ns, int hz, int repeats) {
        if (hz <= 0) return false;
        if (hz != hz_ || repeats != repeats_) reset(), hz_ = hz, repeats_ = repeats;
        if (took_ns > 8 * asked_ns) {  // a stall: what was counted up to it says nothing
            reset();
            return false;
        }
        took_ += took_ns, asked_ += asked_ns, shortest_ += shortest_ns;
        slow_ += took_ns * 3 > asked_ns * 4 && double(shortest_ns) > 1.5e9 / hz;
        if (++frames_ < kFrames) return false;
        speed_ = double(asked_) / double(took_), present_ms_ = double(shortest_) / kFrames / 1e6;
        const int windows = slow_ * 10 >= kFrames * 9 ? windows_ + 1 : 0;
        reset();
        windows_ = windows;
        return windows_ == 2 && logged_.insert({hz, repeats}).second;
    }

    // A frame without repeats or that was not presented.
    void reset() { frames_ = slow_ = windows_ = 0, took_ = asked_ = shortest_ = 0; }

    double speed() const { return speed_; }            // over the last 120 frames, 1: the frame rate asked for
    double present_ms() const { return present_ms_; }  // their average shortest repeat

private:
    static constexpr int kFrames = 120;
    int hz_ = 0, repeats_ = 0, frames_ = 0, slow_ = 0, windows_ = 0;
    uint64_t took_ = 0, asked_ = 0, shortest_ = 0;
    double speed_ = 1, present_ms_ = 0;
    std::set<std::pair<int, int>> logged_;
};

}  // namespace nx::nvn
