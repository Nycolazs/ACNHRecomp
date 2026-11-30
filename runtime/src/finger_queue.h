// A finger's touches on their way to the game's touch screen (hle_hid.cpp; Android). The game samples its screen once a
// frame and fingers come and go faster: what begins, ends and cancels a touch waits here, and each sample takes one in
// order. Only moves merge. One touch at a time: each ends, or is cancelled, before the next begins. Not thread-safe.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace nx {

class FingerQueue {
public:
    static constexpr size_t kMax = 16;  // what waits at most; one more (the game does not sample) drops it all
    static constexpr int kTapWait = 30;  // samples (a second at 30 fps) a tap waits for a drag to end, then it is dropped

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
        drag_ = drag_ || drag;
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
        if (room(1)) events_.push_back({Kind::End, x_, y_, !drag_});
        tap_waiting();
    }

    // The touch never was: the game drops what it holds, or sees nothing of one it has not seen begin.
    void cancel() {
        if (!open_) return;
        open_ = false;
        while (!events_.empty() && events_.back().kind == Kind::Move) events_.pop_back();
        if (!events_.empty() && events_.back().kind == Kind::Begin) events_.pop_back();
        else if (room(1)) events_.push_back({Kind::Cancel});
        tap_waiting();
    }

    // Another finger's whole tap. It lifted before the open touch did, so it comes first: the open touch is cancelled
    // and begins again after it. A drag is not cut in two: the tap waits for its end (kTapWait).
    void tap(int32_t x, int32_t y) {
        if (open_ && drag_) {
            waiting_ = Tap{x, y};
            return;
        }
        const bool again = open_;
        const int32_t ox = x_, oy = y_;
        cancel();
        room(again ? 3 : 2);
        events_.push_back({Kind::Begin, x, y});
        events_.push_back({Kind::End, x, y, true});
        if (again) begin(ox, oy);
    }

    // Everything that waits is dropped, and the game's touch, if it holds one, is cancelled.
    void clear() {
        events_.clear();
        open_ = false;
        waiting_.reset();
        if (held_) events_.push_back({Kind::Cancel});
    }

    // Whether sample() has anything to say: the game holds a touch, or something waits.
    bool busy() const { return held_ || !events_.empty(); }

    Sample sample() {
        if (waiting_ && ++waiting_->samples > kTapWait) waiting_.reset();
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
    };
    struct Tap {
        int32_t x, y;
        int samples = 0;
    };

    // Room for n more; false: there was none, and clear() made it (the touch they were for is gone too).
    bool room(size_t n) {
        if (events_.size() + n <= kMax) return true;
        clear();
        return false;
    }

    void tap_waiting() {
        if (!waiting_) return;
        const Tap t = *waiting_;
        waiting_.reset();
        tap(t.x, t.y);
    }

    std::vector<Event> events_;
    std::optional<Tap> waiting_;
    bool open_ = false, drag_ = false;  // the touch begun and not ended, and where it is
    int32_t x_ = 0, y_ = 0;
    bool held_ = false;  // the game's: the last sample was Start or Held
    int32_t at_x_ = 0, at_y_ = 0;
};

}  // namespace nx
