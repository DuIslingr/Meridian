// SPDX-License-Identifier: GPL-3.0-or-later
// [nvn] mirror_capture with imported pools ([nvn] pool_unshared = 0: Windows, and NVIDIA on Linux). Shaders work on a copy of the pool; what a command writes
// has to be in it for the shaders after it, and what a shader writes has to reach the commands after it in the same submission.
#include "compute_cases.h"
#include "nxrt/config.h"
#include "nxrt/memory.h"
NXTEST_GROUP(gfx_nvn_import_copy)

using namespace nvnapp;

namespace {
constexpr uint64_t kPool = 48ull << 20;
constexpr size_t kWords = 4096;            // 16 KiB: 64 workgroups

struct Imported {
    Compute k;
    void* own = nullptr;
    bool no_watch = false;                 // why init failed: this system has no such memory
    NVNmemoryPool pool;
    uint64_t start = 0;
    size_t used = 1u << 20;

    bool init() {
        nxtest::clear_env("NXRT_NVN_MIRROR_CAPTURE");   // it would win
        nxrt::config_set("nvn", "mirror_capture", "1");
        nxrt::config_set("nvn", "pool_unshared", "0");
        if (!k.init()) return false;
        own = VirtualAlloc(reinterpret_cast<void*>(nxrt::mem::alias_base() + 0x10000000), kPool, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
        if (!own) { no_watch = true; return false; }
        std::memset(&pool, 0, sizeof pool);
        NVNmemoryPoolBuilder pb;
        auto& api = k.app.api;
        api.nvnMemoryPoolBuilderSetDevice(&pb, k.app.device.get());
        api.nvnMemoryPoolBuilderSetDefaults(&pb);
        api.nvnMemoryPoolBuilderSetStorage(&pb, own, kPool);
        api.nvnMemoryPoolBuilderSetFlags(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
        if (!api.nvnMemoryPoolInitialize(&pool, &pb)) return false;
        start = api.nvnMemoryPoolGetBufferAddress(&pool);
        return true;
    }
    App::Buf words(uint32_t first) {
        App::Buf b;
        b.address = start + used;
        b.ptr = static_cast<uint8_t*>(own) + used;
        b.size = kWords * 4;
        used += 0x10000;
        for (size_t i = 0; i < kWords; ++i) Compute::set(b, i, first + static_cast<uint32_t>(i));
        return b;
    }
    void add(const App::Buf& in, const App::Buf& out, uint32_t plus) { k.add(in.address, in.size, out.address, out.size, plus, static_cast<int>(kWords / 64)); }
    void barrier() { k.app.api.nvnCommandBufferBarrier(k.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_ORDER_INDIRECT_DATA_BIT | NVN_BARRIER_INVALIDATE_SHADER_BIT); }
    template <class F>
    void expect(const char* what, const App::Buf& b, F&& want) {
        size_t wrong = 0;
        for (uint32_t i = 0; i < kWords; ++i) wrong += Compute::get(b, i) != want(i);
        CHECK_EQ(wrong, size_t{0});
        if (wrong) std::printf("    %s: [0] is %u, want %u\n", what, Compute::get(b, 0), static_cast<uint32_t>(want(0)));
    }
    void done() {
        k.app.api.nvnMemoryPoolFinalize(&pool);
        k.app.shutdown();
        VirtualFree(own, 0, MEM_RELEASE);
    }
};
}  // namespace

NXTEST(commands_and_shaders_see_each_other) {
    if (!synth("add.comp")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Imported x;
    if (!x.init()) {
        CHECK_MSG(x.no_watch, "the device or the pool could not be made");
        if (x.no_watch) nxtest::skip("no write watch in the alias region here");
        return;
    }
    auto& api = x.k.app.api;
    for (const bool bound_before : {false, true}) {       // the copy holds the pages already, or not
        const App::Buf a = x.words(1000), b = x.words(0), c = x.words(0), d = x.words(0), e = x.words(0), f = x.words(0), args = x.words(0), g = x.words(0), h = x.words(0);
        if (bound_before) {
            x.k.begin();
            for (const App::Buf* one : {&a, &b, &c, &d, &e, &f, &args, &g}) x.add(*one, h, 0);
            x.k.run();
        }
        x.k.begin();
        api.nvnCommandBufferClearBuffer(x.k.c, b.address, b.size, 7);                                                   // fill, then a shader
        x.barrier();
        x.add(b, c, 1);
        api.nvnCommandBufferCopyBufferToBuffer(x.k.c, a.address, d.address, a.size, NVN_COPY_FLAGS_NONE);               // copy, then a shader
        x.barrier();
        x.add(d, e, 10);
        api.nvnCommandBufferCopyBufferToBuffer(x.k.c, e.address, f.address, e.size, NVN_COPY_FLAGS_NONE);               // a shader, then a copy
        x.barrier();
        x.k.run();
        x.expect("fill, then a shader", c, [](uint32_t) { return 8u; });
        x.expect("copy", d, [](uint32_t i) { return 1000 + i; });
        x.expect("copy, then a shader", e, [](uint32_t i) { return 1010 + i; });
        x.expect("a shader, then a copy", f, [](uint32_t i) { return 1010 + i; });
        // arguments of an indirect dispatch a shader writes: 0 + 1 ... so (1, 2, 3) groups = 6 * 64 words, but every group writes the same 64 * x
        x.k.begin();
        x.add(args, args, 1);
        x.barrier();
        const App::Buf u = x.k.app.make_buffer(256);
        const uint32_t plus = 5;
        std::memcpy(u.ptr, &plus, 4);
        api.nvnCommandBufferBindUniformBuffer(x.k.c, NVN_SHADER_STAGE_COMPUTE, 0, u.address, 256);
        api.nvnCommandBufferBindStorageBuffer(x.k.c, NVN_SHADER_STAGE_COMPUTE, 0, g.address, g.size);
        api.nvnCommandBufferBindStorageBuffer(x.k.c, NVN_SHADER_STAGE_COMPUTE, 1, a.address, a.size);
        api.nvnCommandBufferDispatchComputeIndirect(x.k.c, args.address);
        x.k.run();
        CHECK_EQ(Compute::get(args, 0), 1u);
        CHECK_EQ(Compute::get(g, 5), 1010u);
    }
    CHECK_EQ(x.k.app.validation().errors, 0ull);
    x.done();
}
