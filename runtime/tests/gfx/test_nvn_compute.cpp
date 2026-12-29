// SPDX-License-Identifier: GPL-3.0-or-later
// Dispatches with the default settings: small ones work in the pool, large ones in its device-local copy.
#include "compute_cases.h"
NXTEST_GROUP(gfx_nvn_compute)

using namespace nvnapp;

NXTEST(small_and_large_dispatches_share_buffers) {
    if (!synth("add.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Compute k;
    REQUIRE(k.init());
    compute_chain(k);
}

NXTEST(small_dispatches_need_no_copies) {
    if (!synth("add.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Compute k;
    REQUIRE(k.init());
    CHECK(barriers_per_small_dispatch(k) <= 2);      // the dispatch's own and the game's
}

NXTEST(a_cleared_counter_starts_again) {
    if (!synth("add.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Compute k;
    REQUIRE(k.init());
    counts_after_a_clear(k);
}
