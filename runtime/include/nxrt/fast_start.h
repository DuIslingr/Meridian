// SPDX-License-Identifier: GPL-3.0-or-later
// Runs the game faster while its opening screens are up. They load nothing: the game only watches its clock, so a faster PC does not shorten
// them. [boot] fast_start = N (1..4, default 1 = off) runs the game's clock, its vsync event and the frame rate N times faster, from the
// moment the start-up loading is over until the title scene is drawn, a button is pressed, or a minute has passed.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace nxrt::fast_start {

// A clock that can change speed without ever stepping: every change carries on from the value it had.
class Warp {
public:
    uint64_t apply(uint64_t raw) const {
        const Map* m = map_.load(std::memory_order_acquire);
        while (m && raw < m->raw0) m = m->before;   // a change that is still ahead
        return m ? m->out0 + (raw - m->raw0) * m->speed : raw;
    }
    // The change takes effect `ahead` ticks after `raw`. Changing at `raw` itself would let the clock step back: other threads read times past
    // `raw` at the old speed before they see the change. `ahead` has to outlast a pause of the calling thread in here.
    void set_speed(uint64_t raw, unsigned speed, uint64_t ahead) {
        std::lock_guard<std::mutex> lk(mu_);
        const Map* old = map_.load(std::memory_order_relaxed);
        if (!old && speed == 1) return;
        const uint64_t at = (old ? std::max(raw, old->raw0) : raw) + ahead;
        // the old one stays: it is the clock until `at`, and a reader may hold it (two per run)
        map_.store(new Map{at, apply(at), speed, old}, std::memory_order_release);
    }

private:
    struct Map { uint64_t raw0, out0, speed; const Map* before; };
    std::atomic<const Map*> map_{nullptr};
    std::mutex mu_;
};

unsigned speed();                       // now: 1 or [boot] fast_start
uint64_t warp_tick(uint64_t raw);       // kernel::system_tick's last step
void on_present(uint64_t presents);     // every presented frame
void end(const char* why);              // any thread, any number of times: only the first counts

}  // namespace nxrt::fast_start
