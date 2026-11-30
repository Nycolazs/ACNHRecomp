// The display's refresh rate from the times of its vblanks (real_vsync, hle_vi.cpp). No OS calls here:
// tests/pacing_test.cpp.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace nx {

// Fed each vblank's time. The rate is the usual time between two of them, 30 at a time (a thread woken late, at the
// start of the game above all, makes a few of those times longer: their plain average gave a lower rate), and is
// measured all the while: the window may move to another display, or its display change mode or follow the game
// (FreeSync, G-Sync). A new rate is taken once 60 vblanks in a row have it.
class VblankRate {
public:
    // true: the rate is known for the first time, or changed.
    bool vblank(uint64_t now) {
        count_ = 0;
        const double d = double(now - prev_);
        const bool first = !prev_;
        prev_ = now;
        if (first) return false;
        if (period_ > 0) {
            // Missed ones count too. What is left over is carried to the next (a late wake-up, then a short wait), and
            // fades, as it also holds the error of the period.
            const double n = std::min(d / period_, 1000.0) + carry_;
            count_ = std::max(int(std::lround(n)), 0);
            carry_ = (n - count_) * 0.9;
            if (std::fabs(d / measured_ - 1) < 0.5)
                period_ = std::clamp(period_ * 0.99 + d * 0.01, measured_ * 0.98, measured_ * 1.02);
        }
        times_[n_++] = d;
        if (n_ < kTimes) return false;
        n_ = 0;
        const double p = usual();
        if (p <= 0) return false;
        const bool again = candidate_ > 0 && std::fabs(p / candidate_ - 1) < kSame;
        candidate_ = p;
        if (measured_ > 0 && (std::fabs(p / measured_ - 1) < kSame || !again)) return false;
        period_ = measured_ = p;
        carry_ = 0;
        const double ticks = kTick / p;
        const int k = int(std::lround(ticks));
        per_tick_ = k >= 1 && k <= 4 && std::fabs(ticks - k) <= 0.03 * k ? k : 0;
        return true;
    }

    int per_tick() const { return per_tick_; }    // vblanks per 60 Hz tick; 0: not a multiple of 60 Hz, or not known
    double period() const { return period_; }     // ns, averaged over ~100 vblanks; 0: not known
    double measured() const { return measured_; }  // ns, when the rate was taken
    int count() const { return count_; }          // the vblanks since the last call (1, or more with missed ones)

private:
    static constexpr int kTimes = 30;
    static constexpr double kTick = 16'666'667.0, kSame = 0.05;

    // The average of the times close to their median; 0 when most are not (no steady rate).
    double usual() {
        std::nth_element(times_, times_ + kTimes / 2, times_ + kTimes);
        const double median = times_[kTimes / 2];
        double sum = 0;
        int n = 0;
        for (double t : times_)
            if (std::fabs(t - median) < 0.25 * median) sum += t, n++;
        return n > kTimes / 2 ? sum / n : 0;
    }

    double times_[kTimes] = {};
    int n_ = 0, count_ = 0, per_tick_ = 0;
    uint64_t prev_ = 0;
    double period_ = 0, measured_ = 0, candidate_ = 0, carry_ = 0;
};

}  // namespace nx
