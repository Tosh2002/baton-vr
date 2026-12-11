#pragma once
// Press-type recognition for one button (portable, unit tested).
//
// A button can "claim" any of Single / Double / Long. Claimed press types fire an
// event and never reach the output. Presses of types that are NOT claimed still reach
// the output, so the SteamVR driver's own single/double/long bindings keep working:
//   * nothing claimed            -> the button passes straight through
//   * only Single claimed        -> fires on the press edge, no delay
//   * Double and/or Long claimed -> the button is held back until the press type is
//     known; an unclaimed short press is then replayed as a short tap, and an
//     unclaimed hold is passed through for as long as it is held.
#include <cstdint>

namespace press {

enum class Press : int { None = 0, Single = 1, Double = 2, Long = 3 };

struct Timing {
    uint64_t doubleMs = 300; // max gap between release and the second press
    uint64_t longMs   = 650; // hold time for a long press
    uint64_t tapMs    = 70;  // length of a replayed tap
};

class Button {
public:
    void Claim(bool single, bool dbl, bool lng)
    {
        if (single == single_ && dbl == double_ && lng == long_) return;
        single_ = single; double_ = dbl; long_ = lng;
        state_ = State::Idle;
        tapUntil_ = 0;
    }
    bool Claimed() const { return single_ || double_ || long_; }

    // After a mode switch: ignore the current press until it is released.
    void Reset(bool held)
    {
        state_ = held ? State::Consumed : State::Idle;
        tapUntil_ = 0;
    }

    struct Result {
        Press fired = Press::None;
        bool  output = false; // what the rest of the system should see for this button
    };

    Result Update(bool down, uint64_t now, const Timing& t = Timing{})
    {
        Result r;
        if (!Claimed()) { r.output = down; return r; }

        switch (state_) {
        case State::Idle:
            if (down) {
                if (single_ && !double_ && !long_) { r.fired = Press::Single; state_ = State::Consumed; }
                else { state_ = State::Down1; start_ = now; }
            }
            break;
        case State::Down1:
            if (!down) {
                if (double_) { state_ = State::WaitSecond; start_ = now; }
                else r.fired = ResolveSingle(now, t);
            } else if (long_ && now - start_ >= t.longMs) {
                r.fired = Press::Long; state_ = State::Consumed;
            } else if (!long_ && now - start_ >= t.doubleMs) {
                // A hold, and holds are not claimed: hand the button through.
                state_ = State::PassHold;
            }
            break;
        case State::WaitSecond:
            if (down && now - start_ <= t.doubleMs) { r.fired = Press::Double; state_ = State::Consumed; }
            else if (down) { r.fired = ResolveSingle(now, t); state_ = State::Down1; start_ = now; }
            else if (now - start_ > t.doubleMs) r.fired = ResolveSingle(now, t);
            break;
        case State::Consumed:
            if (!down) state_ = State::Idle;
            break;
        case State::PassHold:
            if (!down) state_ = State::Idle;
            break;
        }
        r.output = state_ == State::PassHold || now < tapUntil_;
        return r;
    }

    bool Pending() const { return state_ == State::Down1 || state_ == State::WaitSecond; }

private:
    enum class State { Idle, Down1, WaitSecond, Consumed, PassHold };

    Press ResolveSingle(uint64_t now, const Timing& t)
    {
        state_ = State::Idle;
        if (single_) return Press::Single;
        tapUntil_ = now + t.tapMs; // not claimed: replay the tap
        return Press::None;
    }

    bool single_ = false, double_ = false, long_ = false;
    State state_ = State::Idle;
    uint64_t start_ = 0, tapUntil_ = 0;
};

} // namespace press
