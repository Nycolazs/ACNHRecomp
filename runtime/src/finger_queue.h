// A finger's touches on their way to the game's touch screen (hle_hid.cpp; Android). The game samples its screen once a
// frame and fingers come and go faster: what begins, ends and cancels a touch waits here, and each sample takes one in
// order. Only moves merge. One touch at a time: each ends, or is cancelled, before the next begins.
// What waits gets old when the game stops sampling (a stall): it would press what is on the screen by then. A touch
// that ended more than kMaxAgeNs ago is dropped whole, or cancelled if the game saw it start; after a stall one click
// at most is left. A touch still down is kept, however long: its finger is there. Not thread-safe.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nx {

class FingerQueue {
public:
    static constexpr size_t kMax = 16;  // what waits at most; one more (the game does not sample) drops it all
    // Three quick taps take 6 samples, 300 ms at 20 fps. No sample for longer than this is a stall.
    static constexpr uint64_t kMaxAgeNs = 500'000'000;

    // `clock`: nanoseconds that only go up (plat::monotonic_ns).
    explicit FingerQueue(uint64_t (*clock)()) : clock_(clock) {}

    // None: no touch. After Held (or Start), it was cancelled; a touch that lifts has its End first.
    enum class State { None, Start, Held, End };
    struct Sample {
        State state = State::None;
        int32_t x = 0, y = 0;
        bool click = false;  // End: not after a drag
    };

    void begin(int32_t x, int32_t y) {
        cancel();
        room(1);
        events_.push_back({Kind::Begin, x, y});
        open_ = true, drag_ = false, x_ = x, y_ = y;
    }

    void move(int32_t x, int32_t y, bool drag) {
        if (!open_) return;
        drag_ = drag_ || drag;  // once a drag, one until it ends
        if (x == x_ && y == y_) return;
        x_ = x, y_ = y;
        if (!events_.empty() && events_.back().kind == Kind::Move) events_.back().x = x, events_.back().y = y;
        else if (events_.size() < kMax) events_.push_back({Kind::Move, x, y});
    }

    // The touch lifts where it is. A drag's last move is a sample of its own; a click's is its End's place.
    void end() {
        if (!open_) return;
        open_ = false;
        if (!drag_ && !events_.empty() && events_.back().kind == Kind::Move) events_.pop_back();
        if (room(1)) events_.push_back({Kind::End, x_, y_, !drag_, clock_()});
    }

    // The touch never was: the game drops what it holds, or sees nothing of one it has not seen begin.
    void cancel() {
        if (!open_) return;
        open_ = false;
        while (!events_.empty() && events_.back().kind == Kind::Move) events_.pop_back();
        if (!events_.empty() && events_.back().kind == Kind::Begin) events_.pop_back();
        else if (room(1)) events_.push_back({Kind::Cancel});
    }

    // Another finger's whole tap. It lifted before the open touch did, so it comes first: the open touch is cancelled
    // and begins again after it. But not if it is a drag (move()), which would be cut in two: then there is no tap.
    // After the drag it would be late, on what may have scrolled.
    void tap(int32_t x, int32_t y) {
        if (open_ && drag_) return;
        const bool again = open_;
        const int32_t ox = x_, oy = y_;
        cancel();
        room(again ? 3 : 2);
        events_.push_back({Kind::Begin, x, y});
        events_.push_back({Kind::End, x, y, true, clock_()});
        if (again) begin(ox, oy);
    }

    // Everything that waits is dropped, and the game's touch, if it holds one, is cancelled.
    void clear() {
        events_.clear();
        open_ = false;
        if (held_) events_.push_back({Kind::Cancel});
    }

    // Every sample of the game, with or without a touch (that is how a stall shows): drops what is too old. Whether
    // sample() then has anything to say: the game holds a touch, or something waits.
    bool poll() {
        const uint64_t now = clock_();
        const bool stalled = now - polled_ > kMaxAgeNs;
        polled_ = now;
        auto old = [&](const Event& e) { return now - e.ns > kMaxAgeNs; };
        size_t k = 0;  // past what is left of the touch the game holds: a move, then its end or its cancel
        bool click = false;
        while (held_ && k < events_.size() && events_[k].kind != Kind::Begin) {
            if (events_[k].kind == Kind::End) {
                if (old(events_[k])) {  // and its move with it
                    events_.erase(events_.begin(), events_.begin() + ptrdiff_t(k));
                    events_[0] = {Kind::Cancel};
                    k = 0;
                } else {
                    click = events_[k].click;
                }
            }
            k++;
        }
        // Then whole touches, which the game has not seen: all ended but the last, which may still be down. After a
        // stall only the newest that ended is left, and not even that one after a click of the touch the game holds.
        size_t last_end = 0;
        for (size_t e = k; e < events_.size(); e++)
            if (events_[e].kind == Kind::End) last_end = e;
        std::vector<Event> kept(events_.begin(), events_.begin() + ptrdiff_t(k));
        for (size_t from = k; from < events_.size();) {
            size_t to = from;
            while (to < events_.size() && events_[to].kind != Kind::End) to++;
            const bool ended = to < events_.size();
            const size_t next = ended ? to + 1 : to;
            if (!ended || !(old(events_[to]) || (stalled && (click || to != last_end))))
                kept.insert(kept.end(), events_.begin() + ptrdiff_t(from), events_.begin() + ptrdiff_t(next));
            from = next;
        }
        events_.swap(kept);
        return held_ || !events_.empty();
    }

    // After poll().
    Sample sample() {
        if (events_.empty()) return held_ ? Sample{State::Held, at_x_, at_y_} : Sample{};
        const Event e = events_.front();
        events_.erase(events_.begin());
        held_ = e.kind == Kind::Begin || e.kind == Kind::Move;
        if (e.kind == Kind::Cancel) return {};
        at_x_ = e.x, at_y_ = e.y;
        return {e.kind == Kind::Begin ? State::Start : e.kind == Kind::Move ? State::Held : State::End, e.x, e.y, e.click};
    }

private:
    enum class Kind { Begin, Move, End, Cancel };
    struct Event {
        Kind kind;
        int32_t x = 0, y = 0;
        bool click = false;
        uint64_t ns = 0;  // an End: when the finger lifted
    };

    // Room for n more; false: there was none, and clear() made it (the touch they were for is gone too).
    bool room(size_t n) {
        if (events_.size() + n <= kMax) return true;
        clear();
        return false;
    }

    uint64_t (*clock_)();
    uint64_t polled_ = 0;  // the last poll()
    std::vector<Event> events_;
    bool open_ = false, drag_ = false;  // the touch begun and not ended, and where it is
    int32_t x_ = 0, y_ = 0;
    bool held_ = false;  // the game's: the last sample was Start or Held
    int32_t at_x_ = 0, at_y_ = 0;
};

}  // namespace nx
