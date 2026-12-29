// SPDX-License-Identifier: GPL-3.0-or-later
// "A film is playing": every film path (src/media) notes when one opens and each time the game takes a picture of it. It counts as playing for
// two seconds after that, so a film that stutters or ends needs no call of its own.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>

namespace nxrt::media {

inline std::atomic<int64_t> g_film_noted_ns{0};

inline int64_t film_clock_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline void film_note() { g_film_noted_ns.store(film_clock_ns(), std::memory_order_relaxed); }
inline bool film_playing() {
    const int64_t at = g_film_noted_ns.load(std::memory_order_relaxed);
    return at != 0 && film_clock_ns() - at < 2'000'000'000;
}

}  // namespace nxrt::media
