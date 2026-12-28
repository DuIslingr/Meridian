// SPDX-License-Identifier: GPL-3.0-or-later
// When a film's picture is handed to the game. The game's player decides by its own clock when a picture is due, and the game looks for
// the newest finished picture once a frame. The two clocks drift past each other: at 30 pictures and 60 frames a second each picture is
// seen for two frames, but while "finished" falls close to the moment the game looks, a few milliseconds either way decide, and
// pictures stay for three frames, one, two, three, one. Here a picture is finished halfway between two looks, and a whole number of frames
// after the last picture until the clocks have really moved apart by one. Pure arithmetic, no clock of its own (test_film_pace.cpp).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace nxrt::media {

class FilmPace {
public:
    // The game has looked, for one of its frames. On a busy processor single looks come some milliseconds early or late: what counts is the
    // rhythm behind them, look number count_ at phase_.
    void tick(int64_t ns) {
        const double t = static_cast<double>(ns);
        if (!seen_ || t - at_[(seen_ - 1) % kLooks] > 100e6 || t < at_[(seen_ - 1) % kLooks]) {   // the first one, or a stall: count anew
            seen_ = 0;
            count_ = 0;
            phase_ = t;
            period_ = 0;
            has_ = false;
        } else {
            const double step = period_ > 0 ? std::max(1.0, std::round((t - phase_) / period_)) : 1.0;
            count_ += step;
            const double due = phase_ + step * period_;
            phase_ = period_ > 0 ? due + (t - due) / 8 : t;
        }
        at_[seen_ % kLooks] = t;
        no_[seen_ % kLooks] = count_;
        ++seen_;
        if (seen_ >= kFirst) {
            const uint64_t back = std::min<uint64_t>(seen_, kLooks) - 1, then = (seen_ - 1 - back) % kLooks;
            const bool first = period_ <= 0;
            period_ = (t - at_[then]) / (count_ - no_[then]);
            if (first) phase_ = t;
        }
    }

    // A picture may be handed over at `now`, which takes `cost`. The time to begin.
    int64_t begin(int64_t now_ns, int64_t cost_ns) {
        const double now = static_cast<double>(now_ns), cost = static_cast<double>(cost_ns);
        if (period_ < kShortest || period_ > kLongest || now - phase_ > 4 * period_) { has_ = false; return now_ns; }
        // the first look after which it can still be finished in time, as a number with a fraction
        const double ready = count_ + (now + cost - phase_) / period_ - kLatest;
        if (has_ && now - asked_ > 250e6) has_ = false;
        double look = has_ ? std::round(look_ + (ready - ready_)) : std::ceil(ready + 0.3);
        if (look < ready) look = std::ceil(ready);
        if (look > ready + kReach) look = std::floor(ready + kReach);
        has_ = true;
        asked_ = now;
        ready_ = ready;
        look_ = look;
        return std::max(now_ns, static_cast<int64_t>(phase_ + (look - count_ + kAim) * period_ - cost));
    }

    double period() const { return period_; }

private:
    static constexpr uint64_t kLooks = 32, kFirst = 9;
    static constexpr double kShortest = 12e6, kLongest = 25e6;   // about 40 to 80 frames a second: with more, one frame hardly shows
    static constexpr double kAim = 0.4, kLatest = 0.65;          // finished this part of a frame after a look; at the latest
    static constexpr double kReach = 1.35;   // more than one frame: what the clocks move apart before a picture stays a frame longer or shorter
    double at_[kLooks] = {}, no_[kLooks] = {};
    uint64_t seen_ = 0;
    double count_ = 0, phase_ = 0, period_ = 0;
    double ready_ = 0, look_ = 0, asked_ = 0;
    bool has_ = false;
};

}  // namespace nxrt::media
