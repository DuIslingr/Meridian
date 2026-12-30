// SPDX-License-Identifier: GPL-3.0-or-later
// Dispatches with [nvn] compute_shadow_small = 0 (every range in device-local memory) and robust_ssbo = true.
#include "compute_cases.h"
#include "nxrt/config.h"
NXTEST_GROUP(gfx_nvn_compute_copies)

using namespace nvnapp;

static bool start(Compute& k) {
    nxrt::config_set("nvn", "compute_shadow_small", "0");
    nxrt::config_set("nvn", "robust_ssbo", "true");
    return k.init();
}

NXTEST(small_and_large_dispatches_share_buffers) {
    if (!synth("add.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Compute k;
    REQUIRE(start(k));
    compute_chain(k);
    barriers_per_small_dispatch(k);
}

// The input range ends after 16 of the 64 words.
NXTEST(words_past_a_storage_buffer_are_zero) {
    if (!synth("add.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Compute k;
    REQUIRE(start(k));
    if (k.app.dev->features().ubo_robustness < 2) { nxtest::skip("no robustBufferAccess2 per pipeline on this GPU"); return; }
    const App::Buf in = k.words(1024, 7), out = k.words(1024);
    k.begin();
    k.add(in.address, 64, out.address, 256, 100, 1);
    k.run();
    for (uint32_t i = 0; i < 64; ++i) CHECK_EQ(k.get(out, i), i < 16 ? i + 107 : 100u);
    CHECK_EQ(k.app.validation().errors, 0ull);
}

NXTEST(storage_buffers_between_the_steps) {
    if (!synth("add.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Compute k;
    REQUIRE(start(k));
    buffers_between_the_steps(k);
}
