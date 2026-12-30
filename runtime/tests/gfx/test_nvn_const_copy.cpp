// SPDX-License-Identifier: GPL-3.0-or-later
// UpdateUniformBuffer with [nvn] mirror_capture on imported pools ([nvn] pool_unshared = 0): the draws read a copy of the pool in video memory, and
// what the GPU writes has to be in it, also on pages the copy did not hold yet and across the border of two of its parts.
#include <cstdio>
#include <cstring>
#include <vector>

#include "nvn_app.h"
#include "nxrt/config.h"
#include "nxrt/gauge.h"
#include "nxrt/memory.h"
#include "synth_shader.h"
NXTEST_GROUP(gfx_nvn_const_copy)

using namespace nvnapp;

NXTEST(updated_constants_reach_the_copy) {
    if (!synth("screen.vert")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    nxrt::config_set("nvn", "mirror_capture", "1");
    nxrt::config_set("nvn", "pool_unshared", "0");
    nxrt::config_set("nvn", "pool_mirror_mb", "256");      // GPUs without memory of their own keep no copies unless asked to
    constexpr int kW = 32, kH = 16, kCell = 4;
    App app;
    REQUIRE(app.init(AppOpts()));
    auto prog = app.make_program({synth("screen.vert"), synth("flat_color.frag")});
    REQUIRE(prog != nullptr);
    auto& api = app.api;
    auto t = app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    // A pool the game maps itself (MapPhysicalMemory): the kind that gets a tracked copy on every system.
    constexpr uint64_t kPool = 48ull << 20, kPart = 32ull << 20;
    void* own = VirtualAlloc(reinterpret_cast<void*>(nxrt::mem::alias_base() + 0x10000000), kPool, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
    if (!own) { nxtest::skip("no write watch in the alias region here"); return; }
    NVNmemoryPool pool;
    std::memset(&pool, 0, sizeof pool);
    NVNmemoryPoolBuilder pb;
    api.nvnMemoryPoolBuilderSetDevice(&pb, app.device.get());
    api.nvnMemoryPoolBuilderSetDefaults(&pb);
    api.nvnMemoryPoolBuilderSetStorage(&pb, own, kPool);
    api.nvnMemoryPoolBuilderSetFlags(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
    REQUIRE(api.nvnMemoryPoolInitialize(&pool, &pb));
    uint8_t* mem = static_cast<uint8_t*>(own) + (1 << 20);
    const uint64_t start = api.nvnMemoryPoolGetBufferAddress(&pool), at = start + (1 << 20);
    auto cb = app.make_cmdbuf();
    NVNcommandBuffer* c = cb->obj.get();
    api.nvnCommandBufferBeginRecording(c);
    default_states(app, c);
    api.nvnCommandBufferBindProgram(c, prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
    set_target(app, c, t->obj.get(), nullptr, kW, kH);
    const auto draw = [&](uint64_t ub, int cell) {
        api.nvnCommandBufferBindUniformBuffer(c, NVN_SHADER_STAGE_FRAGMENT, 0, ub, 256);
        api.nvnCommandBufferSetScissor(c, cell * kCell, 0, kCell, kH);
        api.nvnCommandBufferDrawArrays(c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    };
    const float green[4] = {0, 1, 0, 1}, blue[4] = {0, 0, 1, 1};
    // cell 0: a page the copy does not hold, written and read in one submission
    api.nvnCommandBufferUpdateUniformBuffer(c, at, 256, 0, 16, green);
    draw(at, 0);
    // cells 1 and 2: one write over the border of a page that is in the copy (cell 0's) and one that is not
    std::vector<float> two(2048 / 4);
    for (size_t i = 0; i + 4 <= two.size(); i += 4) std::memcpy(&two[i], blue, 16);
    api.nvnCommandBufferUpdateUniformBuffer(c, at + 0x1000 - 1024, 2048, 0, 2048, two.data());
    draw(at + 0x1000 - 1024, 1);
    draw(at + 0x1000, 2);
    // cells 3 and 4: over the border of two parts of the copy, both there already
    draw(start + kPart - 1024, 3);
    draw(start + kPart, 4);
    api.nvnCommandBufferUpdateUniformBuffer(c, start + kPart - 1024, 2048, 0, 2048, two.data());
    draw(start + kPart - 1024, 3);
    draw(start + kPart, 4);
    const App::Buf out = app.make_buffer(kW * kH * 4);
    api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
    const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
    api.nvnCommandBufferCopyTextureToBuffer(c, t->obj.get(), nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
    app.end_and_submit(*cb);
    app.finish();
    const uint32_t want[5] = {0xff00ff00u, 0xffff0000u, 0xffff0000u, 0xffff0000u, 0xffff0000u};
    for (int i = 0; i < 5; ++i) {
        uint32_t v;
        std::memcpy(&v, out.ptr + (kH / 2 * kW + i * kCell + 1) * 4, 4);
        CHECK_EQ(v, want[i]);
    }
    CHECK_EQ(std::memcmp(mem, green, 16), 0);                // and the game's memory has it too
    CHECK_EQ(std::memcmp(mem + 0x1000, blue, 16), 0);
    bool copied = false;
    for (const auto& [name, v] : nxrt::gauge_read_all()) copied |= name == "nvn.mirror.bytes" && v > 0;
    CHECK_MSG(copied, "the pool had no copy: nothing was tested");
    CHECK_EQ(app.validation().errors, 0ull);
    api.nvnMemoryPoolFinalize(&pool);
    app.shutdown();
    VirtualFree(own, 0, MEM_RELEASE);
}
