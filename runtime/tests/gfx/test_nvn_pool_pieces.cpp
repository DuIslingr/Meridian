// SPDX-License-Identifier: GPL-3.0-or-later
// Dispatches that write and read ranges of a pool on both sides of the places where the runtime cuts it into pieces, against the same steps on the CPU:
// with the pool imported, and with memory of the runtime's own in its place (a driver that takes none of the game's memory).
#include <random>

#include "compute_cases.h"
#include "nxrt/config.h"
NXTEST_GROUP(gfx_nvn_pool_pieces)

using namespace nvnapp;

namespace {

void random_steps(uint32_t seed, int steps) {
    if (!synth("add.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Compute k;
    REQUIRE(k.init());
    // 40 blocks of 16 KiB around the middle of the 64 MiB pool, which is where it is cut.
    constexpr uint32_t kBlocks = 40, kBlock = 16 << 10, kWords = kBlock / 4;
    const App::Buf big = k.app.make_buffer(48u << 20, nullptr, 1u << 20);
    const uint64_t first = (32u << 20) - kBlocks / 2 * kBlock - static_cast<uint64_t>(big.ptr - k.app.pool_main->base());
    std::vector<uint32_t> want(size_t{kBlocks} * kWords);
    for (size_t i = 0; i < want.size(); ++i) want[i] = static_cast<uint32_t>(i) * 3;
    std::memcpy(big.ptr + first, want.data(), want.size() * 4);
    std::mt19937 rng(seed);
    const auto up_to = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    std::vector<std::unique_ptr<App::CmdBuf>> running;
    k.begin();
    for (int s = 0; s < steps; ++s) {
        const int groups = up_to(3) ? 1 : 64;                         // 256 bytes or a whole block
        const uint32_t n = static_cast<uint32_t>(groups) * 64;
        const uint32_t from = up_to(kBlocks), to = (from + 1 + up_to(kBlocks - 1)) % kBlocks;
        const uint32_t a = from * kWords + (groups == 1 ? up_to(kWords / 64) * 64 : 0),
                       b = to * kWords + (groups == 1 ? up_to(kWords / 64) * 64 : 0);
        // What is bound: just that, or everything behind it, as for a buffer whose size nobody knows.
        const uint64_t in_size = up_to(3) ? n * 4ull : big.size - first - a * 4ull, out_size = up_to(4) ? n * 4ull : (1u << 20);
        k.add(big.address + first + a * 4ull, in_size, big.address + first + b * 4ull, out_size, static_cast<uint32_t>(s) + 1, groups);
        for (uint32_t i = 0; i < n; ++i) want[b + i] = want[a + i] + static_cast<uint32_t>(s) + 1;
        if (!up_to(6)) {                                              // the next submission starts while this one may still run
            k.app.end_and_submit(*k.cb);
            running.push_back(std::move(k.cb));
            k.begin();
        }
    }
    k.run();
    size_t wrong = 0, at = 0;
    for (size_t i = 0; i < want.size(); ++i)
        if (k.get(big, first / 4 + i) != want[i] && !wrong++) at = i;
    if (wrong) std::printf("    seed %u: %zu words wrong, the first in block %zu: %u, not %u\n", seed, wrong, at / kWords, k.get(big, first / 4 + at), want[at]);
    CHECK_EQ(wrong, size_t{0});
    CHECK_EQ(k.app.validation().errors, 0ull);
}

}  // namespace

NXTEST(steps_across_the_cut) {
    for (uint32_t seed = 1; seed <= 6; ++seed) random_steps(seed, 60);
}

// A shader that finds its buffers by address reads to the end of the pool, across the cut, what the dispatch before it wrote. The cut is in the first
// 256 words of the second buffer, which every dispatch reaches; the others lie before and behind it in turn.
void chain_by_address(int rounds) {
    if (!synth("add_by_address.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Compute k;
    REQUIRE(k.init());
    auto prog = k.app.make_program({synth("add_by_address.comp")});
    REQUIRE(prog != nullptr);
    auto& api = k.app.api;
    constexpr uint32_t kSteps = 6;
    std::vector<App::Buf> bufs;
    const App::Buf big = k.app.make_buffer(48u << 20, nullptr, 1u << 20);
    for (const int place : {-1, 0, 1, -2, 2, -3, 3}) {
        App::Buf b = big;
        const int64_t at = (32 << 20) - 512 + place * (16 << 10) - (big.ptr - k.app.pool_main->base());
        b.address += static_cast<uint64_t>(at), b.ptr += at, b.size = 16 << 10;
        for (uint32_t i = 0; i < 64 * 64; ++i) k.set(b, i, 1000 * static_cast<uint32_t>(bufs.size()) + i);
        bufs.push_back(b);
    }
    REQUIRE(bufs.size() == kSteps + 1);
    for (int round = 0; round < rounds; ++round) {
        for (uint32_t i = 0; i < 64 * 64; ++i) k.set(bufs[0], i, i + static_cast<uint32_t>(round));      // the CPU writes the first one anew
        k.begin();
        api.nvnCommandBufferBindProgram(k.c, prog.get(), NVN_SHADER_STAGE_COMPUTE_BIT);
        for (uint32_t s = 0; s < kSteps; ++s) {
            struct Block { uint32_t plus[4]; uint64_t out, in, pad[28]; } b{};
            b.plus[0] = s + 1, b.out = bufs[s + 1].address, b.in = bufs[s].address;
            const App::Buf u = k.app.make_buffer(256, &b);
            api.nvnCommandBufferBindUniformBuffer(k.c, NVN_SHADER_STAGE_COMPUTE, 0, u.address, 256);
            api.nvnCommandBufferDispatchCompute(k.c, s % 2 ? 4 : 64, 1, 1);
            api.nvnCommandBufferBarrier(k.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_SHADER_BIT);
        }
        k.run();
        uint32_t plus = static_cast<uint32_t>(round);
        for (uint32_t s = 0; s < kSteps; ++s) {
            plus += s + 1;
            CHECK_EQ(k.get(bufs[s + 1], 5), 5 + plus);
            CHECK_EQ(k.get(bufs[s + 1], 255), 255 + plus);
        }
    }
    CHECK_EQ(k.app.validation().errors, 0ull);
}
NXTEST(buffers_by_address_across_the_cut) { chain_by_address(3); }

namespace refused {
NXTEST_GROUP(gfx_nvn_pool_refused)

NXTEST(steps_across_the_cut_without_the_games_memory) {
    nxrt::config_set("nvn", "pool_import_max_mb", "0");
    for (uint32_t seed = 1; seed <= 12; ++seed) random_steps(seed, 60);
}
NXTEST(buffers_by_address_without_the_games_memory) {
    nxrt::config_set("nvn", "pool_import_max_mb", "0");
    chain_by_address(3);
}
}  // namespace refused
