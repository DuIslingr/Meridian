// SPDX-License-Identifier: GPL-3.0-or-later
// Dispatches with the default settings: small ones work in the pool, large ones in its device-local copy.
#include "compute_cases.h"
#include "../../src/gfx/nvn/nvn_gpu.h"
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

// Games keep the addresses of their buffers in uniform blocks of their own. The shader names the word of the block, no binding.
NXTEST(buffers_by_an_address_in_a_uniform_block) {
    if (!synth("add_by_address.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Compute k;
    REQUIRE(k.init());
    auto by_address = k.app.make_program({synth("add_by_address.comp")});
    REQUIRE(by_address != nullptr);
    auto& api = k.app.api;
    const App::Buf in = k.words(256, 1000), out = k.words(256), behind = k.words(1024, 7000), later = k.words(256);
    struct Block { uint32_t plus[4]; uint64_t out, in, pad[28]; };
    const auto block = [&](uint32_t plus, uint64_t to, uint64_t from) {
        const App::Buf u = k.app.make_buffer(256);
        Block b{};
        b.plus[0] = plus, b.out = to, b.in = from;
        std::memcpy(u.ptr, &b, sizeof b);
        return u;
    };
    k.begin();
    api.nvnCommandBufferBindProgram(k.c, by_address.get(), NVN_SHADER_STAGE_COMPUTE_BIT);
    const App::Buf first = block(5, out.address, in.address), second = block(100, later.address, out.address + 4), none = block(9, 0, in.address);
    api.nvnCommandBufferBindUniformBuffer(k.c, NVN_SHADER_STAGE_COMPUTE, 0, first.address, 256);
    api.nvnCommandBufferDispatchCompute(k.c, 4, 1, 1);
    api.nvnCommandBufferBarrier(k.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_SHADER_BIT);
    api.nvnCommandBufferBindUniformBuffer(k.c, NVN_SHADER_STAGE_COMPUTE, 0, second.address, 256);      // only the block changes: other buffers
    api.nvnCommandBufferDispatchCompute(k.c, 3, 1, 1);
    api.nvnCommandBufferBindUniformBuffer(k.c, NVN_SHADER_STAGE_COMPUTE, 0, none.address, 256);        // no target: nothing is written
    api.nvnCommandBufferDispatchCompute(k.c, 4, 1, 1);
    k.run();
    CHECK_EQ(Compute::get(out, 0), 1005u);
    CHECK_EQ(Compute::get(out, 255), 1260u);
    CHECK_EQ(Compute::get(later, 0), 1106u);
    CHECK_EQ(Compute::get(later, 191), 1297u);
    CHECK_EQ(Compute::get(later, 192), 192u);
    size_t changed = 0;
    for (uint32_t i = 0; i < 1024; ++i) changed += Compute::get(behind, i) != 7000 + i;      // what lies in the pool behind the target stays
    CHECK_EQ(changed, size_t{0});
    // Where storage buffers have to lie on more than words, one of unknown size, too large to copy, is bound as it is.
    if (k.app.dev->properties().limits.minStorageBufferOffsetAlignment <= 4) CHECK_EQ(k.app.validation().errors, 0ull);
}

// The shader compares addresses with the descriptors in c[0] to find which of two buffers it was told to read.
NXTEST(a_storage_buffer_picked_at_run_time) {
    if (!synth("choose.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Compute k;
    REQUIRE(k.init());
    auto choose = k.app.make_program({synth("choose.comp")});
    REQUIRE(choose != nullptr);
    auto& api = k.app.api;
    const App::Buf a = k.words(256, 1000), b = k.words(256, 5000), out = k.words(512), one = k.words(64, 1), zero = k.words(64, 0);
    k.begin();
    api.nvnCommandBufferBindProgram(k.c, choose.get(), NVN_SHADER_STAGE_COMPUTE_BIT);
    const auto run = [&](const App::Buf& pick, uint64_t second, size_t size, uint64_t to) {
        api.nvnCommandBufferBindUniformBuffer(k.c, NVN_SHADER_STAGE_COMPUTE, 0, pick.address, 256);
        api.nvnCommandBufferBindStorageBuffer(k.c, NVN_SHADER_STAGE_COMPUTE, 0, a.address, 256);
        api.nvnCommandBufferBindStorageBuffer(k.c, NVN_SHADER_STAGE_COMPUTE, 1, second, size);
        api.nvnCommandBufferBindStorageBuffer(k.c, NVN_SHADER_STAGE_COMPUTE, 2, to, 128);
        api.nvnCommandBufferDispatchCompute(k.c, 1, 1, 1);
        api.nvnCommandBufferBarrier(k.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_SHADER_BIT);
    };
    run(zero, b.address, 512, out.address);
    run(one, b.address, 512, out.address + 256);
    run(one, b.address + 16, 32, out.address + 512);      // eight words: the shader finds nothing behind them
    k.run();
    CHECK_EQ(Compute::get(out, 0), 1000u);
    CHECK_EQ(Compute::get(out, 15), 1015u);
    CHECK_EQ(Compute::get(out, 16), 256u);
    CHECK_EQ(Compute::get(out, 64), 5000u);
    CHECK_EQ(Compute::get(out, 79), 5015u);
    CHECK_EQ(Compute::get(out, 80), 512u);
    CHECK_EQ(Compute::get(out, 128), 5004u);
    CHECK_EQ(Compute::get(out, 135), 5011u);
    CHECK_EQ(Compute::get(out, 136), 0u);
    CHECK_EQ(Compute::get(out, 144), 32u);
    CHECK_EQ(k.app.validation().errors, 0ull);
}

// What a shader only reads is not written back over the CPU's newer words.
NXTEST(a_buffer_that_is_only_read_does_not_count_as_written) {
    if (!synth("add.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Compute k;
    REQUIRE(k.init());
    auto add = k.app.make_program({synth("add.comp")});
    REQUIRE(add != nullptr);
    auto& api = k.app.api;
    constexpr uint32_t kWords = 65536;
    const App::Buf in = k.words(kWords, 1000), out = k.words(kWords), plus = k.words(64, 5);
    for (uint32_t frame = 0; frame < 6; ++frame) {
        const uint64_t before = nxrt::nvn::be::gpu::dispatch_written_bytes();
        auto* w = reinterpret_cast<uint32_t*>(in.ptr);
        for (uint32_t i = 0; i < kWords; ++i) w[i] = 1000 * frame + i;
        k.begin();
        api.nvnCommandBufferBindProgram(k.c, add.get(), NVN_SHADER_STAGE_COMPUTE_BIT);
        api.nvnCommandBufferBindUniformBuffer(k.c, NVN_SHADER_STAGE_COMPUTE, 0, plus.address, 256);
        api.nvnCommandBufferBindStorageBuffer(k.c, NVN_SHADER_STAGE_COMPUTE, 0, out.address, kWords * 4);
        api.nvnCommandBufferBindStorageBuffer(k.c, NVN_SHADER_STAGE_COMPUTE, 1, in.address, kWords * 4);
        api.nvnCommandBufferDispatchCompute(k.c, kWords / 64, 1, 1);
        k.run();
        CHECK_EQ(nxrt::nvn::be::gpu::dispatch_written_bytes() - before, uint64_t{kWords} * 4);
        CHECK_EQ(Compute::get(out, 7), 1000 * frame + 12);
        CHECK_EQ(Compute::get(out, kWords - 1), 1000 * frame + kWords - 1 + 5);
        CHECK_EQ(Compute::get(in, 7), 1000 * frame + 7);
    }
    CHECK_EQ(k.app.validation().errors, 0ull);
}

NXTEST(storage_buffers_between_the_steps) {
    if (!synth("add.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Compute k;
    REQUIRE(k.init());
    buffers_between_the_steps(k);
}
