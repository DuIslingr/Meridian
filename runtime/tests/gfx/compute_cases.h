// SPDX-License-Identifier: GPL-3.0-or-later
// Dispatches of add.comp (storage buffer 0 [i] = storage buffer 1 [i] + a number, 64 words a workgroup), for the groups that run them with
// different settings.
#pragma once
#include <cstring>
#include <memory>
#include <vector>

#include "nvn_app.h"
#include "nxrt/gauge.h"
#include "synth_shader.h"

namespace nxrt::nvn::be::gpu { void test_storage_step(uint32_t bytes); }
namespace nvnapp {

struct Compute {
    App app;
    std::unique_ptr<NVNprogram> prog;
    std::unique_ptr<App::CmdBuf> cb;
    NVNcommandBuffer* c = nullptr;

    bool init() {
        const App::ShaderBlob* cs = synth("add.comp");
        if (!cs || !app.init()) return false;
        prog = app.make_program({cs});
        return prog != nullptr;
    }
    void begin() {
        cb = app.make_cmdbuf();
        c = cb->obj.get();
        app.api.nvnCommandBufferBeginRecording(c);
        app.api.nvnCommandBufferBindProgram(c, prog.get(), NVN_SHADER_STAGE_COMPUTE_BIT);
    }
    // out[i] = in[i] + plus for 64 * groups words
    void add(uint64_t in, uint64_t in_size, uint64_t out, uint64_t out_size, uint32_t plus, int groups) {
        const App::Buf u = app.make_buffer(256);
        std::memcpy(u.ptr, &plus, 4);
        app.api.nvnCommandBufferBindUniformBuffer(c, NVN_SHADER_STAGE_COMPUTE, 0, u.address, 256);
        app.api.nvnCommandBufferBindStorageBuffer(c, NVN_SHADER_STAGE_COMPUTE, 0, out, out_size);
        app.api.nvnCommandBufferBindStorageBuffer(c, NVN_SHADER_STAGE_COMPUTE, 1, in, in_size);
        app.api.nvnCommandBufferDispatchCompute(c, groups, 1, 1);
        app.api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_SHADER_BIT);
    }
    void run() {
        app.end_and_submit(*cb);
        app.finish();
    }
    App::Buf words(size_t n, uint32_t first = 0) {
        const App::Buf b = app.make_buffer(n * 4);
        for (size_t i = 0; i < n; ++i) set(b, i, first + static_cast<uint32_t>(i));
        return b;
    }
    static void set(const App::Buf& b, size_t i, uint32_t v) { std::memcpy(b.ptr + i * 4, &v, 4); }
    static uint32_t get(const App::Buf& b, size_t i) {
        uint32_t v;
        std::memcpy(&v, b.ptr + i * 4, 4);
        return v;
    }
};

inline int64_t full_barriers() {
    for (const auto& [name, v] : nxrt::gauge_read_all()) if (name == "nvn.cnt.barriers_mem") return v;
    return -1;
}

// Small and large dispatches take turns on the same buffers, then a small one works on overlapping ranges.
inline void compute_chain(Compute& k) {
    constexpr size_t kLarge = 64 * 64;       // words of 64 workgroups: 16 KiB
    const App::Buf a = k.words(2 * kLarge), b = k.words(2 * kLarge), c = k.words(2 * kLarge), d = k.words(2 * kLarge);
    for (uint32_t round = 0; round < 3; ++round) {
        for (size_t i = 0; i < 2 * kLarge; ++i) k.set(a, i, static_cast<uint32_t>(i) + round);      // the CPU writes the input anew
        k.begin();
        k.add(a.address, a.size, b.address, b.size, 1, 64);              // large: b = a + 1
        k.add(b.address, 256, c.address, 256, 10, 1);                    // small, reads the large one's result: c[0, 64) = a + 11
        k.add(c.address, c.size, d.address, d.size, 100, 64);            // large, reads the small one's result
        k.add(d.address, 512, d.address + 256, 512, 1000, 1);            // small, overlapping ranges: d[64, 128) = d[0, 64) + 1000
        k.run();
        size_t wrong = 0;
        for (uint32_t i = 0; i < kLarge; ++i) {
            const uint32_t want_c = i < 64 ? i + round + 11 : i;
            const uint32_t want_d = i >= 64 && i < 128 ? (i - 64) + round + 1111 : want_c + 100;
            wrong += k.get(b, i) != i + round + 1 || k.get(c, i) != want_c || k.get(d, i) != want_d;
        }
        CHECK_EQ(wrong, size_t{0});
    }
    CHECK_EQ(k.app.validation().errors, 0ull);
}

// A counter the GPU counts up, clears and counts up again: the held result of the first count is not what the second one starts from.
inline void counts_after_a_clear(Compute& k) {
    constexpr size_t kLarge = 64 * 64;
    for (const size_t words : {size_t{64}, kLarge}) {
        const App::Buf a = k.words(kLarge), zero = k.words(kLarge), counted = k.words(kLarge);
        const int groups = static_cast<int>(words / 64);
        k.begin();
        k.add(a.address, words * 4, a.address, words * 4, 100, groups);
        k.run();                                                                    // a = i + 100, held in the copy
        k.begin();
        k.app.api.nvnCommandBufferClearBuffer(k.c, a.address, words * 4, 7);
        k.app.api.nvnCommandBufferBarrier(k.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT);
        k.add(a.address, words * 4, a.address, words * 4, 1, groups);
        k.app.api.nvnCommandBufferCopyBufferToBuffer(k.c, a.address, counted.address, words * 4, NVN_COPY_FLAGS_NONE);
        k.app.api.nvnCommandBufferBarrier(k.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT);
        k.app.api.nvnCommandBufferCopyBufferToBuffer(k.c, zero.address, a.address, 256, NVN_COPY_FLAGS_NONE);       // a[0, 64) = i
        k.app.api.nvnCommandBufferBarrier(k.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT);
        k.add(a.address, words * 4, a.address, words * 4, 1000, groups);
        k.run();
        size_t wrong = 0;
        for (uint32_t i = 0; i < words; ++i) wrong += k.get(a, i) != (i < 64 ? i + 1000 : 1008u) || k.get(counted, i) != 8;
        CHECK_EQ(wrong, size_t{0});
        if (wrong) std::printf("    %zu words: [0] %u, [last] %u\n", words, k.get(a, 0), k.get(a, words - 1));
    }
    CHECK_EQ(k.app.validation().errors, 0ull);
}

// Storage buffers at offsets that a card with a step of 256 bytes cannot bind: results land where they belong, and nothing around them changes.
inline void buffers_between_the_steps(Compute& k) {
    const App::Buf in = k.words(1024, 1000), out = k.words(1024, 5000);
    nxrt::nvn::be::gpu::test_storage_step(256);
    for (const uint32_t at : {1u, 2u, 7u}) {           // words
        k.begin();
        k.add(in.address + at * 4, 64 * 4, out.address + (at + 3) * 4, 64 * 4, 10, 1);
        k.add(out.address + (at + 3) * 4, 64 * 4, out.address + 2048 + at * 4, 64 * 4, 100, 1);       // reads what the first one wrote
        k.run();
        CHECK_EQ(k.get(out, at + 3), 1010 + at);
        CHECK_EQ(k.get(out, at + 3 + 63), 1010 + at + 63);
        CHECK_EQ(k.get(out, 512 + at), 1110 + at);
        CHECK_EQ(k.get(out, 512 + at + 63), 1110 + at + 63);
        CHECK_EQ(k.get(out, 512 + at + 64 + 6), 5000u + 512 + at + 64 + 6);
        CHECK_EQ(k.get(out, 0), 5000u);
        k.begin();                                      // one range bound twice in a dispatch, and again in the next
        for (int i = 0; i < 2; ++i) k.add(out.address + 2048 + at * 4, 64 * 4, out.address + 2048 + at * 4, 64 * 4, 7, 1);
        k.run();
        CHECK_EQ(k.get(out, 512 + at), 1124 + at);
        CHECK_EQ(k.get(out, 512 + at + 63), 1124 + at + 63);
    }
    nxrt::nvn::be::gpu::test_storage_step(0);
    CHECK_EQ(k.app.validation().errors, 0ull);
}

// Full barriers per dispatch of one workgroup whose input the CPU has just written.
inline int64_t barriers_per_small_dispatch(Compute& k) {
    constexpr int kCount = 32;
    std::vector<App::Buf> in, out;
    for (uint32_t i = 0; i < kCount; ++i) in.push_back(k.words(16384, i)), out.push_back(k.words(16384));
    k.begin();
    for (int i = 0; i < kCount; ++i) k.add(in[i].address, 256, out[i].address, 256, 5, 1);
    const int64_t before = full_barriers();
    CHECK(before >= 0);   // -1: the gauge is gone, and the difference of two of those says nothing
    k.run();
    const int64_t n = full_barriers() - before;
    for (uint32_t i = 0; i < kCount; ++i) CHECK_EQ(k.get(out[i], 63), i + 63 + 5);
    CHECK_EQ(k.app.validation().errors, 0ull);
    std::printf("    %lld full barriers for %d dispatches\n", static_cast<long long>(n), kCount);
    return n / kCount;
}

}  // namespace nvnapp
