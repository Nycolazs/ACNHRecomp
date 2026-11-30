// The display's vblanks as ticks of 60 Hz (hle_vi.cpp). No OS calls here: tests/pacing_test.cpp.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace nx {

// How many vblanks, `period` ns apart, make a 60 Hz tick: 1 to 4, or 0 when the display's rate is no multiple of 60 Hz.
inline int vblanks_per_tick(double period) {
    const double r = 16'666'667.0 / period;
    const long k = std::lround(r);
    return k < 1 || k > 4 || std::fabs(r - double(k)) > 0.03 * double(k) ? 0 : int(k);
}

// The ticks while the display stays the same: one every per_tick vblanks, and their period, averaged.
class VblankTicks {
public:
    VblankTicks(double period, int per_tick, uint64_t last)
        : measured_(period), period_(period), per_tick_(per_tick), prev_(last) {}

    bool vblank(uint64_t now) {  // true: a tick
        const double d = double(now - prev_);
        prev_ = now;
        if (d > 0.5 * measured_ && d < 1.5 * measured_) period_ = period_ * 0.99 + d * 0.01;
        return ++n_ % uint64_t(per_tick_) == 0;
    }
    uint64_t tick_period() const { return uint64_t(period_ * per_tick_); }

private:
    double measured_, period_;
    int per_tick_;
    uint64_t prev_, n_ = 0;
};

// The vblanks' rate after the display changed. A waiting thread wakes up late, or misses some when the CPU is busy:
// over 30 waits the time is divided by the vblanks it holds (each wait by the median one, rounded), where only the
// first and the last wake-up count. Taken only if it is the display's reported rate, or four times in a row the one
// from before (the display did not really change): with FreeSync or G-Sync the vblanks follow the game's presents.
class VblankMeasure {
public:
    VblankMeasure(int reported_hz, double period_before)
        : reported_(reported_hz > 0 ? 1e9 / reported_hz : 0), before_(period_before) {}

    bool vblank(uint64_t now) {  // true: the rate is known
        if (prev_) times_[n_++] = double(now - prev_);
        prev_ = now;
        if (n_ < kTimes) return false;
        n_ = 0;
        double sorted[kTimes], sum = 0;
        std::copy(times_, times_ + kTimes, sorted);
        std::nth_element(sorted, sorted + kTimes / 2, sorted + kTimes);
        const double median = sorted[kTimes / 2];
        if (median <= 0) return false;
        long vblanks = 0;
        for (double t : times_) sum += t, vblanks += std::lround(std::min(t / median, 1e6));
        period_ = sum / double(std::max(vblanks, 1L));
        as_before_ = same(before_) ? as_before_ + 1 : 0;
        return same(reported_) || as_before_ == 4;
    }
    double period() const { return period_; }  // of the last 30 waits, ns; 0: not yet

private:
    static constexpr int kTimes = 30;
    bool same(double period) const { return period > 0 && std::fabs(period_ / period - 1) <= 0.025; }

    double reported_, before_, period_ = 0;
    double times_[kTimes] = {};
    uint64_t prev_ = 0;
    int n_ = 0, as_before_ = 0;
};

}  // namespace nx
