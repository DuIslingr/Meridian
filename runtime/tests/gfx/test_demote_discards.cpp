// SPDX-License-Identifier: GPL-3.0-or-later
// nvn_spirv_demote.h: a pixel that is cut out runs on for its neighbours; what decides about early tests.
#include <cstdint>
#include <iterator>
#include <vector>

#include "../test_framework.h"
#include "demote_discards_spirv.inc"
#include "nvn_spirv_demote.h"

NXTEST_GROUP(demote_discards)

namespace {
std::vector<uint32_t> shader() { return {std::begin(kDiscardSpv), std::end(kDiscardSpv)}; }
struct Op { uint32_t op; std::vector<uint32_t> w; };
std::vector<Op> ops(const std::vector<uint32_t>& w) {
    std::vector<Op> v;
    for (size_t i = 5; i < w.size() && (w[i] >> 16); i += w[i] >> 16)
        v.push_back({w[i] & 0xffffu, {w.begin() + static_cast<std::ptrdiff_t>(i + 1), w.begin() + static_cast<std::ptrdiff_t>(i + (w[i] >> 16))}});
    return v;
}
}  // namespace

// Both kills: one inside an `if` inside an `if`, one behind an `if` that ended. Each goes on at the end of the `if` it stands in.
NXTEST(kills_become_demotes_that_leave_their_if) {
    std::vector<uint32_t> w = shader();
    const std::vector<Op> before = ops(w);
    std::vector<uint32_t> want;                      // the merge block of the construct whose branch the kill ends, in order
    std::vector<uint32_t> open;
    for (const Op& o : before) {
        if (o.op == 248 && !open.empty() && open.back() == o.w[0]) open.pop_back();
        if (o.op == 247) open.push_back(o.w[0]);
        if (o.op == 252) want.push_back(open.back());
    }
    CHECK_EQ(want.size(), size_t{2});
    REQUIRE(nxrt::nvn::demote_discards(w));
    const std::vector<Op> after = ops(w);
    size_t seen = 0;
    bool cap = false, ext = false;
    for (size_t i = 0; i < after.size(); ++i) {
        CHECK(after[i].op != 252);
        cap |= after[i].op == 17 && after[i].w[0] == 5379;
        ext |= after[i].op == 10;
        if (after[i].op != 5380) continue;
        CHECK(seen < want.size() && after[i + 1].op == 249 && after[i + 1].w[0] == want[seen]);
        ++seen;
    }
    CHECK(seen == 2 && cap && ext);
    CHECK_EQ(after.size(), before.size() + 4);       // the capability, the extension and two branches
    CHECK(!nxrt::nvn::demote_discards(w));           // done
}

NXTEST(shaders_without_slopes_after_a_kill_stay) {
    std::vector<uint32_t> w = shader();
    for (size_t i = 5; i < w.size(); i += w[i] >> 16)
        if ((w[i] & 0xffffu) == 87) w[i] = (w[i] & 0xffff0000u) | 88u;      // a sample at a given detail level
    const std::vector<uint32_t> before = w;
    CHECK(!nxrt::nvn::demote_discards(w));
    CHECK(w == before);
    w.resize(w.size() - 1);
    CHECK(!nxrt::nvn::demote_discards(w));
    std::vector<uint32_t> none;
    CHECK(!nxrt::nvn::demote_discards(none));
}

// Behind the `if` a value of its surviving way is used. With the kill gone there would be a way there without it: such a shader is left alone.
NXTEST(a_value_of_the_surviving_way_keeps_the_kill) {
    std::vector<uint32_t> w(std::begin(kOneWaySpv), std::end(kOneWaySpv));
    const std::vector<uint32_t> before = w;
    CHECK(!nxrt::nvn::demote_discards(w));
    CHECK(w == before);
    for (size_t i = 5; i < w.size(); i += w[i] >> 16)
        if ((w[i] & 0xffffu) == 207) {                                       // the slope of the input instead, which was there before
            for (size_t k = 5; k < w.size(); k += w[k] >> 16)
                if ((w[k] & 0xffffu) == 61) w[i + 3] = w[k + 2];
        }
    CHECK(nxrt::nvn::demote_discards(w));
}

NXTEST(facts_about_a_fragment_shader) {
    std::vector<uint32_t> w = shader();
    nxrt::nvn::FragmentFacts f = nxrt::nvn::fragment_facts(w);
    CHECK(f.fragment && f.kills && f.stores && f.colour);
    for (size_t i = 5; i < w.size(); i += w[i] >> 16) {
        if ((w[i] & 0xffffu) == 252) w[i] = 1u << 16 | 253u;
        if ((w[i] & 0xffffu) == 71 && w[i + 2] == 30) w[i + 2] = 34;
        if ((w[i] & 0xffffu) == 59 && w[i + 3] == 12) w[i + 3] = 2;
    }
    f = nxrt::nvn::fragment_facts(w);
    CHECK(f.fragment && !f.kills && !f.stores && !f.colour);
    for (size_t i = 5; i < w.size(); i += w[i] >> 16) {                       // the way older modules declare the same buffer
        if ((w[i] & 0xffffu) == 71 && w[i + 2] == 2) w[i + 2] = 3;
        if ((w[i] & 0xffffu) == 32 && w[i + 2] == 12) w[i + 2] = 2;
    }
    CHECK(nxrt::nvn::fragment_facts(w).stores);
}
