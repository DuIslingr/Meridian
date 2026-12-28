// SPDX-License-Identifier: GPL-3.0-or-later
// The rhythm in which a film's pictures reach the game's frames (src/media/film_pace.h).
#include <cstdint>
#include <random>
#include <vector>

#include "../src/media/film_pace.h"
#include "test_framework.h"

NXTEST_GROUP(film_pace)

namespace {
// Pictures come due every `due` ms, some `noise` ms late; the game looks every `frame` ms, some `shake` ms late. How many pictures are seen for
// another number of frames than the one before them?
int uneven(double due, double frame, double noise, double shake, bool paced, int pictures = 1800) {
    nxrt::media::FilmPace pace;
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> late(0.0, 1.0);
    const double cost = 3.0;
    std::vector<int> seen;
    int shown = -1, look = 0;
    double next_look = 0, finished = -1, last_finish = 0;
    int finishing = -1;
    auto run_to = [&](double t) {
        while (next_look <= t) {
            if (finishing >= 0 && finished <= next_look) { shown = finishing; finishing = -1; }
            if (shown >= 0) { if (static_cast<int>(seen.size()) <= shown) seen.resize(shown + 1); ++seen[shown]; }
            pace.tick(static_cast<int64_t>(next_look * 1e6) + 1'000'000'000);
            next_look = ++look * frame + late(rng) * shake;
        }
    };
    for (int p = 0; p < pictures; ++p) {
        double t = 500.0 + p * due + late(rng) * noise;
        t = std::max(t, last_finish);
        run_to(t);
        if (paced) t = static_cast<double>(pace.begin(static_cast<int64_t>(t * 1e6) + 1'000'000'000, static_cast<int64_t>(cost * 1e6)) - 1'000'000'000) / 1e6;
        run_to(t + cost - 1e-6);
        finishing = p;
        finished = last_finish = t + cost;
    }
    int n = 0;
    for (size_t i = 11; i + 1 < seen.size(); ++i) n += seen[i] != seen[i - 1];
    return n;
}
}  // namespace

// 30 pictures at 59.94 frames a second: the clocks slip by one frame about every 33 s, twice in this minute. Without the pacing every slip is a
// long run of threes and ones.
NXTEST(a_picture_stays_for_two_frames) {
    CHECK(uneven(1000.0 / 30, 1000.0 / 59.94, 5, 1, false) > 60);
    CHECK(uneven(1000.0 / 30, 1000.0 / 59.94, 5, 1, true) <= 6);
}
NXTEST(on_a_busy_processor) {
    CHECK(uneven(1000.0 / 30, 1000.0 / 59.94, 5, 7, false) > 100);
    CHECK(uneven(1000.0 / 30, 1000.0 / 59.94, 5, 7, true) <= 12);
}
// Above the range it covers and before it has seen enough frames a picture is not held.
NXTEST(lets_go_where_it_does_not_apply) {
    nxrt::media::FilmPace p;
    CHECK(p.begin(5'000'000, 3'000'000) == 5'000'000);
    for (int i = 0; i < 100; ++i) p.tick(int64_t{1'000'000'000} + i * int64_t{6'944'444});
    const int64_t now = 1'000'000'000 + 100 * int64_t{6'944'444};
    CHECK(p.begin(now, 3'000'000) == now);
    for (int i = 0; i < 100; ++i) p.tick(int64_t{3'000'000'000} + i * int64_t{16'683'333});
    const int64_t last = 3'000'000'000 + 99 * int64_t{16'683'333}, at = p.begin(last, 3'000'000);
    CHECK(at >= last && at < last + 34'000'000);
    CHECK(p.begin(last + 400'000'000, 3'000'000) == last + 400'000'000);   // the game stopped looking
}
