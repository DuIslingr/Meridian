// SPDX-License-Identifier: GPL-3.0-or-later
// Render targets of one pass whose images have different scales. A target that is kept at the game's size for good (a compute shader wrote
// it) and a depth buffer that is drawn smaller than the game's size ([upscale] render_quality at a 1440p output: 3840x2160 at 2/3) once
// left the pass drawing at 2/3 into the full-size image: Xenoblade 3's menus came out small, in the corner, beside their own glow.
#include <cmath>
#include <cstdlib>

#include "nvn_app.h"
#include "nxrt/memory.h"

#include <nxrt/config.h>

#include "nvn_core.h"
#include "nvn_gpu_internal.h"
#include "synth_shader.h"
NXTEST_GROUP(gfx_nvn_target_scale)

using namespace nvnapp;
namespace gpu = nxrt::nvn::be::gpu;

namespace {
constexpr int kW = 120, kH = 90;

nxrt::nvn::be::Texture* impl(Tex& t) { return nxrt::nvn::be::host_of<nxrt::nvn::be::Texture>(t.obj.get()); }

void set_targets(App& app, NVNcommandBuffer* c, Tex& color, Tex* depth) {
    NVNtexture* targets[] = {color.obj.get()};
    app.api.nvnCommandBufferSetRenderTargets(c, 1, targets, nullptr, depth ? depth->obj.get() : nullptr, nullptr);
    app.api.nvnCommandBufferSetViewport(c, 0, 0, kW, kH);
    app.api.nvnCommandBufferSetScissor(c, 0, 0, kW, kH);
}

// The image's own pixels (kW x kH when it is not scaled), straight from the GPU.
std::vector<uint8_t> pixels(App& app, Tex& t) {
    const VkExtent3D e = gpu::tex_image_extent(impl(t));
    std::vector<uint8_t> px(size_t{4} * e.width * e.height);
    nxrt::gfx::Buffer rb;
    gpu::finish();
    gpu::run_frame_sync([&](gpu::Frame& f) {
        if (app.dev->create_buffer(px.size(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::Readback, &rb, "test readback") != VK_SUCCESS) return;
        gpu::tex_transition(impl(t), f, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy c = {};
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.imageExtent = e;
        vkCmdCopyImageToBuffer(f.cb, gpu::tex_image(impl(t)), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buffer, 1, &c);
    });
    if (rb.mapped) std::memcpy(px.data(), rb.mapped, px.size());
    app.dev->destroy_buffer(rb);
    return px;
}
}  // namespace

// The samples-passed counter counts at the game's own size, whatever the size of the image is.
static void counts_at_scale(const char* scale, uint8_t* watched = nullptr) {
    if (!synth("screen.vert")) {
        nxtest::skip("a shader cache of this machine is configured");
        return;
    }
    nxrt::config_set("gfx", "output_min_width", "100");
    nxrt::config_set("gfx", "output_scale", scale);
    App app;
    App::Opts o;
    o.width = 64;
    o.height = 48;
    REQUIRE(app.init(o));
    auto prog = app.make_program({synth("screen.vert"), synth("flat_color.frag")});
    auto big = app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH), small = app.make_texture_2d(NVN_FORMAT_RGBA8, 60, 44);
    REQUIRE(prog && big && small);
    App::Buf rep = app.make_buffer(16 * 8);
    const App::Buf color = app.make_buffer(256);
    std::unique_ptr<NVNmemoryPool> pool;
    if (watched) {                      // a pool of which [nvn] mirror_capture keeps a copy: the reports go there
        pool = std::make_unique<NVNmemoryPool>();
        std::memset(pool.get(), 0, sizeof(NVNmemoryPool));
        NVNmemoryPoolBuilder b;
        app.api.nvnMemoryPoolBuilderSetDevice(&b, app.device.get());
        app.api.nvnMemoryPoolBuilderSetDefaults(&b);
        app.api.nvnMemoryPoolBuilderSetStorage(&b, watched, 1 << 20);
        app.api.nvnMemoryPoolBuilderSetFlags(&b, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
        REQUIRE(app.api.nvnMemoryPoolInitialize(pool.get(), &b));
        rep.ptr = watched;
        rep.address = app.api.nvnMemoryPoolGetBufferAddress(pool.get());
    }
    std::memset(rep.ptr, 0xee, rep.size);
    std::memset(color.ptr, 0, color.size);
    auto cb = app.make_cmdbuf();
    NVNcommandBuffer* c = cb->obj.get();
    auto& api = app.api;
    api.nvnCommandBufferBeginRecording(c);
    api.nvnCommandBufferSetTexturePool(c, app.tex_pool.get());
    api.nvnCommandBufferSetSamplerPool(c, app.smp_pool.get());
    default_states(app, c);
    api.nvnCommandBufferBindProgram(c, prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
    api.nvnCommandBufferBindUniformBuffer(c, NVN_SHADER_STAGE_FRAGMENT, 0, color.address, 256);
    const auto draw = [&](Tex& t, int w, int h) {
        NVNtexture* targets[] = {t.obj.get()};
        api.nvnCommandBufferSetRenderTargets(c, 1, targets, nullptr, nullptr, nullptr);
        api.nvnCommandBufferSetViewport(c, 0, 0, w, h);
        api.nvnCommandBufferSetScissor(c, 0, 0, w, h);
        api.nvnCommandBufferDrawArrays(c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    };
    const auto report = [&](int i) { api.nvnCommandBufferReportCounter(c, NVN_COUNTER_TYPE_SAMPLES_PASSED, rep.address + 16ull * static_cast<uint64_t>(i)); };
    const auto reset = [&] { api.nvnCommandBufferResetCounter(c, NVN_COUNTER_TYPE_SAMPLES_PASSED); };
    reset(); draw(*big, kW, kH); report(0);
    reset(); draw(*big, 30, 15); report(1);
    report(2);
    reset(); draw(*big, kW, kH); draw(*small, 60, 44); report(3);      // the small one keeps its size: two scales in one count
    reset(); report(4);
    app.end_and_submit(*cb);
    app.finish();
    const uint64_t want[5] = {kW * kH, 450, 450, kW * kH + 60 * 44, 0};
    for (int i = 0; i < 5; ++i) {
        uint64_t v = 0;
        std::memcpy(&v, rep.ptr + 16 * i, 8);
        CHECK_EQ(v, want[i]);
    }
    CHECK(std::fabs(gpu::tex_scale(impl(*big)) - std::strtof(scale, nullptr)) < 0.02f);
    CHECK_EQ(gpu::tex_scale(impl(*small)), 1.0f);
    std::printf("    output_scale %s: the target is drawn at %.2f, the small one at %.2f\n", scale, gpu::tex_scale(impl(*big)), gpu::tex_scale(impl(*small)));
    const auto v = app.validation();
    CHECK_EQ(v.errors, 0ull);
    if (!v.first_error.empty()) std::printf("    first error: %s\n", v.first_error.c_str());
}
NXTEST(sample_counts_at_a_smaller_scale) { counts_at_scale("0.6667"); }

NXTEST(a_target_kept_at_full_size_is_drawn_at_full_size) {
    nxrt::config_set("gfx", "output_scale", "0.6667");
    nxrt::config_set("gfx", "output_min_width", "100");
    App app;
    App::Opts o;
    o.width = 64;
    o.height = 48;
    REQUIRE(app.init(o));
    auto color = app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH, NVN_TEXTURE_FLAGS_IMAGE);
    auto depth = app.make_texture_2d(NVN_FORMAT_DEPTH32F, kW, kH);
    REQUIRE(color && depth);
    const float black[4] = {0, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
    auto cb = app.make_cmdbuf();
    REQUIRE(cb != nullptr);
    NVNcommandBuffer* c = cb->obj.get();

    app.api.nvnCommandBufferBeginRecording(c);
    set_targets(app, c, *color, depth.get());
    app.api.nvnCommandBufferClearColor(c, 0, black, NVN_CLEAR_COLOR_MASK_RGBA);
    app.end_and_submit(*cb);
    app.finish();
    std::printf("    first pass: colour at %.3f, depth at %.3f\n", gpu::tex_scale(impl(*color)), gpu::tex_scale(impl(*depth)));
    CHECK(gpu::tex_scale(impl(*color)) < 0.7f);
    CHECK(gpu::tex_scale(impl(*depth)) < 0.7f);

    // what binding it as a storage image of a compute shader does
    gpu::finish();
    gpu::run_frame_sync([&](gpu::Frame& f) { gpu::tex_rescale(impl(*color), f, 1.0f, "bound as a storage image", true); });
    CHECK(gpu::tex_scale(impl(*color)) == 1.0f);

    for (int pass = 0; pass < 2; ++pass) {   // the second one: nothing is remade once it settled
        app.api.nvnCommandBufferBeginRecording(c);
        set_targets(app, c, *color, depth.get());
        app.api.nvnCommandBufferClearColor(c, 0, black, NVN_CLEAR_COLOR_MASK_RGBA);
        app.api.nvnCommandBufferSetScissor(c, kW / 2, kH / 2, kW / 2, kH / 2);   // one quarter of the picture
        app.api.nvnCommandBufferClearColor(c, 0, blue, NVN_CLEAR_COLOR_MASK_RGBA);
        app.end_and_submit(*cb);
        app.finish();
        REQUIRE(gpu::tex_scale(impl(*color)) == 1.0f);
        const std::vector<uint8_t> px = pixels(app, *color);
        int wrong = 0, blue_seen = 0;
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x) {
                const uint8_t* p = px.data() + (y * kW + x) * 4;
                const bool in = x >= kW / 2 && y >= kH / 2;
                wrong += (p[2] > 127) != in;
                blue_seen += p[2] > 127;
            }
        std::printf("    pass %d: colour at %.3f, depth at %.3f, %d of %d pixels wrong, %d blue\n", pass, gpu::tex_scale(impl(*color)), gpu::tex_scale(impl(*depth)), wrong, kW * kH, blue_seen);
        CHECK_EQ(wrong, 0);
        CHECK(gpu::tex_scale(impl(*depth)) == 1.0f);
    }
    const auto v = app.validation();
    CHECK_EQ(v.errors, 0ull);
}

namespace scale_up {     // its own process: the scale is read once
NXTEST_GROUP(gfx_nvn_target_scale_up)

NXTEST(sample_counts_at_a_larger_scale) { counts_at_scale("2"); }
}  // namespace scale_up

// With [nvn] mirror_capture the reports take another way: through a copy of the pool.
namespace capture {
NXTEST_GROUP(gfx_nvn_target_scale_capture)
NXTEST(sample_counts_at_a_larger_scale_with_a_copy_of_the_pool) {
    nxrt::config_set("nvn", "mirror_capture", "1");
    auto* mem = reinterpret_cast<uint8_t*>(nxrt::mem::alias_base() + 0x40000000ull);
    for (uint64_t o = 0; o < 1 << 20; o += 0x10000) {       // as MapPhysicalMemory does it
        REQUIRE(VirtualAlloc(mem + o, 0x10000, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE) == mem + o);
        REQUIRE(VirtualAlloc(mem + o, 0x10000, MEM_COMMIT, PAGE_READWRITE) != nullptr);
    }
    counts_at_scale("2", mem);
    counts_at_scale("2");             // and a pool without one
}
}  // namespace capture
