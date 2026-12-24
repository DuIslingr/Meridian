// SPDX-License-Identifier: GPL-3.0-or-later
// The mouse in a game's menus when the game has no pointer of its own: wheel notches become single steps of the stick, and a click only
// counts once the buttons were up while the game had the mouse (so the click that focuses the window or closes a menu is not a press).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace nxrt::input {

class WheelSteps {
public:
    static constexpr uint64_t kPressMs = 66, kGapMs = 50;   // two frames at 30 fps down, then long enough up to be read as a new press
    static constexpr int kMaxQueued = 6;                    // a fast spin must not keep scrolling for seconds
    void add(float notches) {
        acc_ += notches;
        const int whole = static_cast<int>(std::trunc(acc_));   // high resolution wheels send parts of a notch
        acc_ -= static_cast<float>(whole);
        if (!whole) return;
        if (queued_ && (queued_ > 0) != (whole > 0)) queued_ = 0;   // turned round: what is left of the old direction is dropped
        queued_ = std::clamp(queued_ + whole, -kMaxQueued, kMaxQueued);
    }
    void clear() { queued_ = 0; acc_ = 0; dir_ = 0; }
    // The direction pressed at this time: 1 up, -1 down, 0 none.
    int poll(uint64_t now_ms) {
        if (dir_ && now_ms - since_ >= kPressMs) { dir_ = 0; since_ = now_ms; resting_ = true; }
        if (resting_ && now_ms - since_ >= kGapMs) resting_ = false;
        if (!dir_ && !resting_ && queued_) {
            dir_ = queued_ > 0 ? 1 : -1;
            queued_ -= dir_;
            since_ = now_ms;
        }
        return dir_;
    }

private:
    float acc_ = 0;
    int queued_ = 0, dir_ = 0;
    bool resting_ = false;
    uint64_t since_ = 0;
};

class ClickGate {
public:
    static constexpr uint64_t kSettleMs = 200;   // the click that gives the window the focus can arrive just after the focus does
    // `ours`: the window has the focus and no menu of the port is open. Returns the buttons that count.
    unsigned poll(bool ours, unsigned buttons, uint64_t now_ms) {
        if (!ours) { armed_ = false; waiting_ = false; return 0; }
        if (!armed_) {
            if (!waiting_) { waiting_ = true; since_ = now_ms; }
            if (buttons == 0 && now_ms - since_ >= kSettleMs) armed_ = true;
            return 0;
        }
        return buttons;
    }

private:
    bool armed_ = false, waiting_ = false;
    uint64_t since_ = 0;
};

}  // namespace nxrt::input
