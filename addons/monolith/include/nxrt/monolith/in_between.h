// SPDX-License-Identifier: GPL-3.0-or-later
// More pictures per step for games that think 30 times a second and draw one picture in between (Xenoblade Chronicles X at 60).
// The game stays at its 30 steps; K pictures are drawn for each: 2 is the game's own 60, 3 is 90, 4 is 120.
//   phase 0          the picture of the step itself. The game shows what moves halfway between the last step and this one.
//   phase 1 .. K-1   pictures in between. The game shows this step as it is.
// So with P the last step, M the game's own halfway and C this step, picture `phase` belongs at (phase + 1) / K of the way P -> M -> C.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace nxrt::monolith::in_between {

// Counts the pictures. Read from any of the game's threads, moved on by the one that begins a frame.
class Pictures {
public:
    int per_step() const { return k_.load(std::memory_order_relaxed); }
    int phase() const { return phase_.load(std::memory_order_relaxed); }
    uint32_t step() const { return step_.load(std::memory_order_relaxed); }
    bool more() const { return per_step() > 2; }                        // more than the game draws itself
    bool last() const { return phase() >= per_step() - 1; }
    float part() const { return static_cast<float>(phase() + 1) / static_cast<float>(per_step()); }
    float less() const { return 2.0f / static_cast<float>(per_step()); }     // what the game halves for its two pictures: x this
    float longer() const { return static_cast<float>(per_step()) * 0.5f; }   // what it doubles back to a whole step: x this

    // The next picture begins. `was_between`: the game's own flag, which wins over the count. pick() is asked for K at each new step.
    template <class Pick> bool next(bool was_between, Pick&& pick) {
        const int k = per_step();
        int p = phase();
        if (!was_between) p = 0;
        else if (p == 0) p = k - 1;
        if (++p >= k) {
            p = 0;
            k_.store(std::clamp(static_cast<int>(pick()), 2, 8), std::memory_order_relaxed);
            step_.fetch_add(1, std::memory_order_relaxed);
        }
        phase_.store(p, std::memory_order_relaxed);
        return p != 0;
    }
    void off() { k_.store(2, std::memory_order_relaxed); phase_.store(0, std::memory_order_relaxed); step_.fetch_add(1, std::memory_order_relaxed); }

private:
    std::atomic<int> k_{2}, phase_{0};
    std::atomic<uint32_t> step_{0};
};

// Such a game counts steps, not time: with more pictures than the machine can draw it would run in slow motion. This takes a picture away
// when steps keep coming late, and tries again after a while, less often each time that fails. One long frame (loading) does not count.
class Governor {
public:
    explicit Governor(double step_seconds = 1.0 / 30.0) : step_(step_seconds) {}
    int pick(int wanted, double now) {
        const double took = last_ > 0.0 ? now - last_ : 0.0;
        last_ = now;
        if (wanted != wanted_) { wanted_ = allowed_ = wanted; wait_ = kFirstWait; clear(now); return wanted; }
        if (wanted <= 2) return wanted;
        if (took > 0.0 && took < 0.25) {
            late_ += took > step_ * 1.08;
            if (++seen_ >= kWindow) {
                const bool slow = late_ >= kWindow / 4;
                late_ = seen_ = 0;
                if (slow && allowed_ > 2) {
                    --allowed_;
                    retry_ = now + wait_;
                    wait_ = std::min(wait_ * 2.0, kLongestWait);
                    good_since_ = now;
                } else if (slow) good_since_ = now;
            }
        }
        if (allowed_ < wanted && now >= retry_) { ++allowed_; clear(now); retry_ = now + kFirstWait; }
        else if (allowed_ == wanted && now - good_since_ > kLongestWait) wait_ = kFirstWait;
        return allowed_;
    }

private:
    static constexpr int kWindow = 24;
    static constexpr double kFirstWait = 10.0, kLongestWait = 160.0;
    void clear(double now) { late_ = seen_ = 0; good_since_ = now; }
    double step_, last_ = 0.0, retry_ = 0.0, wait_ = kFirstWait, good_since_ = 0.0;
    int wanted_ = 2, allowed_ = 2, late_ = 0, seen_ = 0;
};

// P -> M -> C, t from 0 to 1.
inline float mix(float p, float m, float c, float t) { return t <= 0.5f ? p + (m - p) * (2.0f * t) : m + (c - m) * (2.0f * t - 1.0f); }
inline float mix_angle(float p, float m, float c, float t) {
    constexpr float kTurn = 6.2831855f;
    const auto near = [](float a, float to) { return a + kTurn * std::round((to - a) / kTurn); };
    m = near(m, p);
    return mix(p, m, near(c, m), t);
}
// A 4x4 with the axes in its first three rows and the place in the last. Axes keep their length while they turn.
inline void mix_matrix(float* out, const float* p, const float* m, const float* c, float t) {
    const bool first = t <= 0.5f;
    const float *a = first ? p : m, *b = first ? m : c, u = first ? 2.0f * t : 2.0f * t - 1.0f;
    const auto length = [](const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
    for (int row = 0; row < 4; ++row) {
        const float la = length(a + row * 4), lb = length(b + row * 4);
        float r[4];
        for (int i = 0; i < 4; ++i) r[i] = a[row * 4 + i] + (b[row * 4 + i] - a[row * 4 + i]) * u;
        if (const float l = length(r); row < 3 && l > 1e-6f)
            for (int i = 0; i < 3; ++i) r[i] *= (la + (lb - la) * u) / l;
        std::copy(r, r + 4, out + row * 4);
    }
}

// What was noted down for an object in this step. Objects come and go and several threads update them.
template <class Record> class Notes {
public:
    void put(uint64_t object, uint32_t step, const Record& r) {
        Shard& s = shard(object);
        const std::lock_guard lock(s.mutex);
        if (s.swept != step && s.map.size() > 64) {
            s.swept = step;
            std::erase_if(s.map, [&](const auto& e) { return step - e.second.step > 60u; });
        }
        s.map[object] = {step, r};
    }
    bool get(uint64_t object, uint32_t step, Record& out) {
        Shard& s = shard(object);
        const std::lock_guard lock(s.mutex);
        const auto it = s.map.find(object);
        if (it == s.map.end() || it->second.step != step) return false;
        out = it->second.record;
        return true;
    }
    void drop(uint64_t object) {
        Shard& s = shard(object);
        const std::lock_guard lock(s.mutex);
        s.map.erase(object);
    }
    size_t size() {
        size_t n = 0;
        for (Shard& s : shards_) { const std::lock_guard lock(s.mutex); n += s.map.size(); }
        return n;
    }

private:
    struct Entry { uint32_t step; Record record; };
    struct alignas(64) Shard { std::mutex mutex; std::unordered_map<uint64_t, Entry> map; uint32_t swept = 0; };
    Shard& shard(uint64_t object) { return shards_[(object >> 4 ^ object >> 10) % shards_.size()]; }
    std::array<Shard, 16> shards_;
};

}  // namespace nxrt::monolith::in_between
