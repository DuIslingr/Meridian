// SPDX-License-Identifier: GPL-3.0-or-later
// A texture in a CPU_UNCACHED pool on the heap, written by the CPU without a flush: its pages are protected to see the write. Where they cannot be
// (a file read in progress, pages with a second view), the storage is compared from time to time, and the write shows a few frames later.
#include <cstdio>
#include <cstring>
#include <memory>

#include "nvn_app.h"
#include "nvn_core.h"
#include "nxrt/memory.h"
#include "nxrt/write_watch.h"
#include "synth_shader.h"
NXTEST_GROUP(gfx_nvn_tex_watch)

using namespace nvnapp;
namespace mem = nxrt::mem;

NXTEST(a_write_to_a_texture_that_cannot_be_watched_shows) {
    const App::ShaderBlob *vs = synth("screen.vert"), *fs = synth("texture.frag");
    if (!vs || !fs) { nxtest::skip("a shader cache of this machine is configured"); return; }
    constexpr uint64_t kHeap = 64ull << 20;
    if (!mem::heap_exists()) REQUIRE(mem::heap_create(kHeap));
    REQUIRE(mem::heap_commit(0, 4ull << 20));
    App app;
    nxrt::config_set("nvn", "tex_ww_async", "0");         // armed on another thread the answer below would depend on when that runs
    REQUIRE(app.init());
    auto& api = app.api;
    const auto prog = app.make_program({vs, fs});
    REQUIRE(prog != nullptr);
    const int smp = app.make_nearest_sampler();

    Pool pool;
    pool.obj = std::make_unique<NVNmemoryPool>();
    std::memset(pool.obj.get(), 0, sizeof(NVNmemoryPool));
    pool.mem.view = reinterpret_cast<uint8_t*>(mem::kHeapBase);     // not released by the test
    pool.mem.size = 4u << 20;
    NVNmemoryPoolBuilder pb;
    api.nvnMemoryPoolBuilderSetDevice(&pb, app.device.get());
    api.nvnMemoryPoolBuilderSetDefaults(&pb);
    api.nvnMemoryPoolBuilderSetStorage(&pb, pool.mem.view, pool.mem.size);
    api.nvnMemoryPoolBuilderSetFlags(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
    REQUIRE(api.nvnMemoryPoolInitialize(pool.obj.get(), &pb));

    // Draws the texture and presents; the texel that arrived.
    const auto shown = [&](Tex& tex) {
        auto t = app.make_texture_2d(NVN_FORMAT_RGBA32F, 32, 16);
        const App::Buf out = app.make_buffer(32 * 16 * 16);
        const int idx = app.acquire();
        auto cb = app.make_cmdbuf();
        NVNcommandBuffer* c = cb->obj.get();
        api.nvnCommandBufferBeginRecording(c);
        api.nvnCommandBufferSetTexturePool(c, app.tex_pool.get());
        api.nvnCommandBufferSetSamplerPool(c, app.smp_pool.get());
        default_states(app, c);
        api.nvnCommandBufferBindProgram(c, prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
        set_target(app, c, t->obj.get(), nullptr, 32, 16);
        api.nvnCommandBufferBindTexture(c, NVN_SHADER_STAGE_FRAGMENT, 0, app.texture_handle(tex.id, smp));
        api.nvnCommandBufferDrawArrays(c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
        const NVNcopyRegion all{0, 0, 0, 32, 16, 1};
        api.nvnCommandBufferCopyTextureToBuffer(c, t->obj.get(), nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
        app.end_and_submit(*cb);
        std::vector<uint8_t> px;
        app.present_and_capture(idx, &px);
        app.finish();
        float v = 0;
        std::memcpy(&v, out.ptr, 4);
        api.nvnTextureFinalize(t->obj.get());
        return static_cast<int>(v * 255.0f + 0.5f);
    };
    // Frames until the texture shows `want`, up to 20.
    const auto frames_until = [&](Tex& tex, int want) {
        for (int n = 1; n <= 20; ++n)
            if (shown(tex) == want) return n;
        return 99;
    };
    for (const int how : {0, 1, 2}) {     // watched; a file read while it is first used; pages that can never be protected
        auto tex = app.make_texture_2d(NVN_FORMAT_RGBA8, 64, 64, 0, 1, true, &pool);
        REQUIRE(tex != nullptr);
        nxrt::nvn::be::Texture* bt = nxrt::nvn::be::host_of<nxrt::nvn::be::Texture>(tex->obj.get());
        std::memset(tex->memory(), 10, tex->size);
        if (how == 2) mem::ww::forget(reinterpret_cast<uint64_t>(tex->memory()), tex->size, true);
        {
            std::unique_ptr<mem::ww::OsWriteScope> reading;
            if (how == 1) reading = std::make_unique<mem::ww::OsWriteScope>(tex->memory(), tex->size);
            CHECK_EQ(shown(*tex), 10);
            CHECK_EQ(bt->unwatched.load(), how != 0);
            if (how == 1) std::memset(tex->memory(), 20, tex->size);
        }
        if (how == 1) CHECK(frames_until(*tex, 20) <= 4);
        for (int i = 0; i < 12; ++i) shown(*tex);                    // the gap between two looks grows
        CHECK_EQ(bt->unwatched.load(), how == 2);                    // the read is over: watched after all
        for (int v = 30; v <= 60; v += 10) {
            std::memset(tex->memory(), v, tex->size);
            const int n = frames_until(*tex, v);
            std::printf("    case %d, value %d: shown after %d frames\n", how, v, n);
            CHECK(n <= (how == 2 ? 10 : 2));
        }
        api.nvnTextureFinalize(tex->obj.get());
    }
    pool.mem.view = nullptr;
    const auto v = app.validation();
    CHECK_EQ(v.errors, 0ull);
    if (!v.first_error.empty()) std::printf("    first error: %s\n", v.first_error.c_str());
}
