// SPDX-License-Identifier: GPL-3.0-or-later
// Draws through the NVN entry points with small authored shaders (synth_shader.h), read back with CopyTextureToBuffer. Validation must report nothing.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <thread>
#include <tuple>
#include <vector>

#include "nvn_app.h"
#include "nvn_gpu_internal.h"
#include "nvn_spirv_patch.h"
#include "nxrt/gauge.h"
#include "synth_shader.h"
#include "vk_fault.h"
NXTEST_GROUP(gfx_nvn_draws)

using namespace nvnapp;

namespace {

constexpr int kW = 32, kH = 16;

struct Scene {
    App app;
    std::unique_ptr<NVNprogram> prog;
    std::unique_ptr<App::CmdBuf> cb;
    NVNcommandBuffer* c = nullptr;

    bool init(const char* vs, const char* fs, const AppOpts& o = AppOpts()) {
        const App::ShaderBlob *v = synth(vs), *f = synth(fs);
        if (!v || !f || !app.init(o)) return false;
        prog = app.make_program({v, f});
        return prog != nullptr;
    }
    void begin() {
        cb = app.make_cmdbuf();
        c = cb->obj.get();
        app.api.nvnCommandBufferBeginRecording(c);
        app.api.nvnCommandBufferSetTexturePool(c, app.tex_pool.get());
        app.api.nvnCommandBufferSetSamplerPool(c, app.smp_pool.get());
        default_states(app, c);
        app.api.nvnCommandBufferBindProgram(c, prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
    }
    void color(float r, float g, float b, float a) {
        const float v[4] = {r, g, b, a};
        const App::Buf u = app.make_buffer(256, nullptr);
        std::memcpy(u.ptr, v, sizeof v);
        app.api.nvnCommandBufferBindUniformBuffer(c, NVN_SHADER_STAGE_FRAGMENT, 0, u.address, 256);
    }
    // Ends the commands, runs them and returns level 0 of `t` (`bytes` per texel).
    std::vector<uint8_t> read(NVNtexture* t, size_t bytes = 4, int w = kW, int h = kH) {
        const App::Buf out = app.make_buffer(static_cast<size_t>(w) * h * bytes);
        app.api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
        const NVNcopyRegion all{0, 0, 0, w, h, 1};
        app.api.nvnCommandBufferCopyTextureToBuffer(c, t, nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
        app.end_and_submit(*cb);
        app.finish();
        return std::vector<uint8_t>(out.ptr, out.ptr + out.size);
    }
    void check_valid() {
        const auto v = app.validation();
        CHECK_EQ(v.errors, 0ull);
        if (!v.first_error.empty()) std::printf("    first error: %s\n", v.first_error.c_str());
    }
};

uint32_t texel(const std::vector<uint8_t>& px, int x, int y, int w = kW) {
    uint32_t v;
    std::memcpy(&v, &px[(static_cast<size_t>(y) * w + x) * 4], 4);
    return v;
}
size_t count_other(const std::vector<uint8_t>& px, uint32_t want) {
    size_t n = 0;
    for (size_t i = 0; i + 4 <= px.size(); i += 4) {
        uint32_t v;
        std::memcpy(&v, &px[i], 4);
        if (v != want && !n++) std::printf("    texel %zu: %08x, want %08x\n", i / 4, v, want);
    }
    return n;
}

#define NEED_SYNTH()                                                             \
    if (!synth("screen.vert")) {                                                 \
        nxtest::skip("a shader cache of this machine is configured");            \
        return;                                                                  \
    }

const float kBlack[4] = {0, 0, 0, 0};

}  // namespace

// The dynamic vertex strides are gone after the back end's own pipeline: a draw without vertex buffers sets them again.
NXTEST(draw_without_vertices_after_a_masked_clear) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    s.begin();
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    s.color(0, 1, 0, 1);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    const float red[4] = {1, 0, 0, 0};
    api.nvnCommandBufferClearColor(s.c, 0, red, 0x1);
    s.color(0, 0, 1, 1);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    CHECK_EQ(count_other(s.read(t->obj.get()), 0xffff0000u), size_t(0));
    s.check_valid();
}

// A target format without alpha blends as if its alpha were 1, whatever the image's fourth component holds.
NXTEST(blending_with_the_alpha_of_an_rgbx_target) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    for (const bool has_alpha : {false, true}) {
        auto t = s.app.make_texture_2d(has_alpha ? NVN_FORMAT_RGBA8 : NVN_FORMAT_RGBX8, kW, kH);
        REQUIRE(t != nullptr);
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);      // alpha 0
        NVNcolorState cs;
        api.nvnColorStateSetDefaults(&cs);
        api.nvnColorStateSetBlendEnable(&cs, 0, true);
        api.nvnCommandBufferBindColorState(s.c, &cs);
        NVNblendState bs;
        api.nvnBlendStateSetDefaults(&bs);
        api.nvnBlendStateSetBlendFunc(&bs, NVN_BLEND_FUNC_DST_ALPHA, NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA, NVN_BLEND_FUNC_ZERO, NVN_BLEND_FUNC_ONE);
        api.nvnCommandBufferBindBlendState(s.c, &bs);
        s.color(1, 1, 1, 1);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        const auto px = s.read(t->obj.get());
        CHECK_EQ(texel(px, kW / 2, kH / 2) & 0xffffffu, has_alpha ? 0u : 0xffffffu);
    }
    s.check_valid();
}

// Eight instances side by side, each in the colour of its record: with divisor n, n neighbours share one.
NXTEST(vertex_stream_divisor) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("column.vert", "varying.frag"));
    if (!s.app.dev->features().vertex_attribute_divisor) { nxtest::skip("no vertex attribute divisors on this GPU"); return; }
    auto& api = s.app.api;
    uint32_t colors[8];
    for (uint32_t i = 0; i < 8; ++i) colors[i] = 0xff000000u | (i + 1) * 0x10u;
    const App::Buf vb = s.app.make_buffer(sizeof colors, colors);
    for (const int divisor : {1, 2, 3}) {
        auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        NVNvertexAttribState a[2];
        for (auto& x : a) {
            api.nvnVertexAttribStateSetDefaults(&x);
            api.nvnVertexAttribStateSetFormat(&x, NVN_FORMAT_RGBA8, 0);
        }
        NVNvertexStreamState st;
        api.nvnVertexStreamStateSetDefaults(&st);
        api.nvnVertexStreamStateSetStride(&st, 4);
        api.nvnVertexStreamStateSetDivisor(&st, divisor);
        api.nvnCommandBufferBindVertexAttribState(s.c, 2, a);
        api.nvnCommandBufferBindVertexStreamState(s.c, 1, &st);
        api.nvnCommandBufferBindVertexBuffer(s.c, 0, vb.address, vb.size);
        api.nvnCommandBufferDrawArraysInstanced(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 6, 0, 8);
        const auto px = s.read(t->obj.get());
        for (int i = 0; i < 8; ++i) CHECK_EQ(texel(px, i * kW / 8 + 1, kH / 2), colors[i / divisor]);
    }
    s.check_valid();
}

// A vertex shader fills a buffer, a long draw takes its colours from it, and another vertex shader fills it again, with no barrier in between:
// the long draw has the colours of the first (XCX's plants). Whether the picture shows a missing wait depends on the GPU, the number of passes
// does not: one ends for each wait, and none for a second shader that writes elsewhere in the buffer (a skinned mesh beside another).
NXTEST(vertex_shader_writes_over_what_a_draw_reads) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("attr.vert", "varying.frag"));
    auto& api = s.app.api;
    auto store = s.app.make_program({synth("store.vert"), synth("varying.frag")});
    REQUIRE(store != nullptr);
    const float pos[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
    const uint32_t green[4] = {0xff00ff00u}, red[4] = {0xff0000ffu};
    const App::Buf p = s.app.make_buffer(sizeof pos, pos), shared = s.app.make_buffer(4096);
    const App::Buf first = s.app.make_buffer(256), second = s.app.make_buffer(256);
    std::memcpy(first.ptr, green, sizeof green);
    std::memcpy(second.ptr, red, sizeof red);
    for (const bool over : {true, false}) {
        auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        NVNvertexAttribState a[2];
        NVNvertexStreamState st[2];
        for (int i = 0; i < 2; ++i) {
            api.nvnVertexAttribStateSetDefaults(&a[i]);
            api.nvnVertexAttribStateSetFormat(&a[i], i ? NVN_FORMAT_RGBA8 : NVN_FORMAT_RG32F, 0);
            api.nvnVertexAttribStateSetStreamIndex(&a[i], i);
            api.nvnVertexStreamStateSetDefaults(&st[i]);
            api.nvnVertexStreamStateSetStride(&st[i], i ? 4 : 8);
        }
        api.nvnCommandBufferBindVertexAttribState(s.c, 2, a);
        api.nvnCommandBufferBindVertexStreamState(s.c, 2, st);
        api.nvnCommandBufferBindVertexBuffer(s.c, 0, p.address, sizeof pos);
        api.nvnCommandBufferBindVertexBuffer(s.c, 1, shared.address, 12);
        api.nvnCommandBufferBindStorageBuffer(s.c, NVN_SHADER_STAGE_VERTEX, 0, shared.address, 12);
        const auto fill = [&](const App::Buf& value) {
            api.nvnCommandBufferBindProgram(s.c, store.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
            api.nvnCommandBufferBindUniformBuffer(s.c, NVN_SHADER_STAGE_VERTEX, 0, value.address, 256);
            api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_POINTS, 0, 3);
        };
        fill(first);
        api.nvnCommandBufferBindProgram(s.c, s.prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
        api.nvnCommandBufferDrawArraysInstanced(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3, 0, 60000);
        if (!over) api.nvnCommandBufferBindStorageBuffer(s.c, NVN_SHADER_STAGE_VERTEX, 0, shared.address + 1024, 12);
        fill(second);
        const uint64_t before = nxrt::nvn::backend_stats().passes;
        CHECK_EQ(count_other(s.read(t->obj.get()), 0xff00ff00u), size_t{0});
        CHECK_EQ(nxrt::nvn::backend_stats().passes - before, over ? 3ull : 2ull);
    }
    s.check_valid();
}

namespace nxrt::nvn::be::gpu { void test_storage_step(uint32_t bytes); }
// Draws store to places a card with a step of 256 bytes cannot bind, each over the end of the one before: in their order, and nothing beside them.
NXTEST(vertex_shaders_store_between_the_steps) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("store.vert", "varying.frag"));
    auto& api = s.app.api;
    const App::Buf out = s.app.make_buffer(1024);
    std::memset(out.ptr, 0x11, out.size);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    nxrt::nvn::be::gpu::test_storage_step(256);
    s.begin();
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    for (uint32_t i = 0; i < 3; ++i) {                // words 1 to 3, 3 to 5, 5 to 7
        const App::Buf value = s.app.make_buffer(256);
        const uint32_t v = 100 + i;
        std::memcpy(value.ptr, &v, 4);
        api.nvnCommandBufferBindUniformBuffer(s.c, NVN_SHADER_STAGE_VERTEX, 0, value.address, 256);
        api.nvnCommandBufferBindStorageBuffer(s.c, NVN_SHADER_STAGE_VERTEX, 0, out.address + 4 + i * 8, 12);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_POINTS, 0, 3);
        api.nvnCommandBufferBarrier(s.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_SHADER_BIT);      // without it no order is promised
    }
    s.app.end_and_submit(*s.cb);
    s.app.finish();
    nxrt::nvn::be::gpu::test_storage_step(0);
    const uint32_t want[9] = {0x11111111u, 100, 100, 101, 101, 102, 102, 102, 0x11111111u};
    uint32_t got[9];
    std::memcpy(got, out.ptr, sizeof got);
    for (int i = 0; i < 9; ++i) CHECK_EQ(got[i], want[i]);
    if (s.app.dev->properties().limits.minStorageBufferOffsetAlignment <= 4) s.check_valid();      // what a draw writes is bound as it is
}

// Colours of three 16-bit floats and of three bytes, packed tightly, with the driver's format and in two parts: the same picture, alpha 1 and the
// last vertex right to its last byte.
namespace nxrt::nvn::be::gpu { void test_three_part_mode(int mode); }
NXTEST(three_small_components_whatever_the_driver_has) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("attr.vert", "varying.frag"));
    auto& api = s.app.api;
    const float pos[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
    const App::Buf p = s.app.make_buffer(sizeof pos, pos);
    uint16_t half[9];
    uint8_t bytes[9];
    for (int i = 0; i < 9; ++i) { half[i] = i % 3 == 0 ? 0x3c00 : i % 3 == 1 ? 0 : 0x3800; bytes[i] = i % 3 == 0 ? 255 : i % 3 == 1 ? 0 : 128; }      // 1, 0, 0.5
    for (const int mode : {1, 0, 1}) {
        for (const bool floats : {true, false}) {
            if (!mode) {                                  // the driver's own format, if it has one
                VkFormatProperties fp = {};
                vkGetPhysicalDeviceFormatProperties(s.app.dev->physical(), floats ? VK_FORMAT_R16G16B16_SFLOAT : VK_FORMAT_R8G8B8_UNORM, &fp);
                if (!(fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)) continue;
            }
            nxrt::nvn::be::gpu::test_three_part_mode(mode);
            const App::Buf c = floats ? s.app.make_buffer(sizeof half, half) : s.app.make_buffer(sizeof bytes, bytes);
            auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
            s.begin();
            set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
            api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
            NVNvertexAttribState a[2];
            NVNvertexStreamState st[2];
            for (int i = 0; i < 2; ++i) {
                api.nvnVertexAttribStateSetDefaults(&a[i]);
                api.nvnVertexAttribStateSetFormat(&a[i], !i ? NVN_FORMAT_RG32F : floats ? NVN_FORMAT_RGB16F : NVN_FORMAT_RGB8, 0);
                api.nvnVertexAttribStateSetStreamIndex(&a[i], i);
                api.nvnVertexStreamStateSetDefaults(&st[i]);
                api.nvnVertexStreamStateSetStride(&st[i], !i ? 8 : floats ? 6 : 3);
            }
            api.nvnCommandBufferBindVertexAttribState(s.c, 2, a);
            api.nvnCommandBufferBindVertexStreamState(s.c, 2, st);
            api.nvnCommandBufferBindVertexBuffer(s.c, 0, p.address, sizeof pos);
            api.nvnCommandBufferBindVertexBuffer(s.c, 1, c.address, floats ? sizeof half : sizeof bytes);
            api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            const auto px = s.read(t->obj.get());
            nxrt::nvn::be::gpu::test_three_part_mode(-1);
            CHECK_EQ(count_other(px, 0xff8000ffu), size_t{0});
        }
    }
    s.check_valid();
}

// A submission whose commands are thrown away for want of memory: what it uploaded is uploaded by the next one, and no image is left in a layout
// it never got.
NXTEST(a_dropped_submission_leaves_nothing_behind) {
    using nxrt::gfx::Fault;
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "texture.frag"));
    auto& api = s.app.api;
    const int smp = s.app.make_sampler([](NVNsamplerBuilder&) {});
    for (const int size : {16, 512}) {                    // the second is large enough for the upload on the GPU
        auto src = s.app.make_texture_2d(NVN_FORMAT_RGBA8, size, size);
        const std::vector<uint32_t> texels(static_cast<size_t>(size) * size, 0xff20c040u);
        const NVNcopyRegion all{0, 0, 0, size, size, 1};
        api.nvnTextureWriteTexels(src->obj.get(), nullptr, &all, texels.data());
        auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
        for (const bool fail : {true, false}) {
            s.begin();
            set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
            api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
            api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(src->id, smp));
            api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            if (fail) nxrt::gfx::fault_arm(Fault::EndCommands, 1, 1);
            const auto px = s.read(t->obj.get());
            CHECK_EQ(nxrt::gfx::g_faults_armed.load(), 0u);
            nxrt::gfx::fault_disarm_all();
            if (!fail) CHECK_EQ(count_other(px, 0xff20c040u), size_t{0});
        }
    }
    CHECK(!s.app.dev->device_lost());
    s.check_valid();
}

// Six vertices, their colours from a stream that ends after three: the last three are zero, whatever lies behind the stream.
NXTEST(vertices_past_the_end_of_a_stream_are_zero) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("attr.vert", "varying.frag"));
    if (s.app.dev->features().ubo_robustness < 2) { nxtest::skip("no robustBufferAccess2 per pipeline on this GPU"); return; }
    auto& api = s.app.api;
    const float pos[6][2] = {{-1, -1}, {0, -1}, {-1, 3}, {0, -1}, {1, -1}, {0, 3}};      // a triangle in each half
    uint32_t colors[64];
    for (uint32_t& c : colors) c = 0xffffffffu;
    const App::Buf p = s.app.make_buffer(sizeof pos, pos), c = s.app.make_buffer(sizeof colors, colors);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    s.begin();
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    const float red[4] = {1, 0, 0, 1};
    api.nvnCommandBufferClearColor(s.c, 0, red, NVN_CLEAR_COLOR_MASK_RGBA);
    NVNvertexAttribState a[2];
    NVNvertexStreamState st[2];
    for (int i = 0; i < 2; ++i) {
        api.nvnVertexAttribStateSetDefaults(&a[i]);
        api.nvnVertexAttribStateSetFormat(&a[i], i ? NVN_FORMAT_RGBA8 : NVN_FORMAT_RG32F, 0);
        api.nvnVertexAttribStateSetStreamIndex(&a[i], i);
        api.nvnVertexStreamStateSetDefaults(&st[i]);
        api.nvnVertexStreamStateSetStride(&st[i], i ? 4 : 8);
    }
    api.nvnCommandBufferBindVertexAttribState(s.c, 2, a);
    api.nvnCommandBufferBindVertexStreamState(s.c, 2, st);
    api.nvnCommandBufferBindVertexBuffer(s.c, 0, p.address, sizeof pos);
    api.nvnCommandBufferBindVertexBuffer(s.c, 1, c.address, 3 * 4);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 6);
    const auto px = s.read(t->obj.get());
    for (const int y : {1, kH - 2}) std::printf("    row %d: %08x %08x\n", y, texel(px, 1, y), texel(px, kW / 2 + 1, y));
    CHECK_EQ(texel(px, 1, kH - 2), 0xffffffffu);
    CHECK_EQ(texel(px, kW / 2 + 1, kH - 2) & 0xffffffu, 0u);
    s.check_valid();
}

// A Switch 2 game may bind more than 16 attributes.
NXTEST(more_than_16_vertex_attributes) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("attr17.vert", "varying.frag"));
    auto& api = s.app.api;
    struct V { float pos[2]; uint8_t mid[15][4]; uint8_t color[4]; } v[3] = {};
    const float pos[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
    for (int i = 0; i < 3; ++i) {
        std::memcpy(v[i].pos, pos[i], 8);
        std::memset(v[i].mid, 0xff, sizeof v[i].mid);
        v[i].color[1] = 0xff;
        v[i].color[2] = 0x80;
    }
    const App::Buf vb = s.app.make_buffer(sizeof v, v);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    s.begin();
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    NVNvertexAttribState a[17];
    for (int i = 0; i < 17; ++i) {
        api.nvnVertexAttribStateSetDefaults(&a[i]);
        api.nvnVertexAttribStateSetFormat(&a[i], i ? NVN_FORMAT_RGBA8 : NVN_FORMAT_RG32F, i ? 4 + 4 * i : 0);
        api.nvnVertexAttribStateSetStreamIndex(&a[i], 0);
    }
    NVNvertexStreamState st;
    api.nvnVertexStreamStateSetDefaults(&st);
    api.nvnVertexStreamStateSetStride(&st, sizeof(V));
    api.nvnCommandBufferBindVertexAttribState(s.c, 17, a);
    api.nvnCommandBufferBindVertexStreamState(s.c, 1, &st);
    api.nvnCommandBufferBindVertexBuffer(s.c, 0, vb.address, vb.size);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    CHECK_EQ(count_other(s.read(t->obj.get()), 0xff80ff00u), size_t{0});
    s.check_valid();
}

// What texture.frag reads from a texture of one colour, through a sampler set up by `setup`.
static std::vector<uint8_t> sample(Scene& s, int format, const void* value, size_t bytes, const std::function<void(NVNsamplerBuilder&)>& setup) {
    auto src = s.app.make_texture_2d(format, 16, 16);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA32F, kW, kH);
    const int smp = s.app.make_sampler(setup);
    const App::Buf data = s.app.make_buffer(16 * 16 * bytes);
    for (size_t i = 0; i < 16 * 16; ++i) std::memcpy(data.ptr + i * bytes, value, bytes);
    auto& api = s.app.api;
    s.begin();
    const NVNcopyRegion all{0, 0, 0, 16, 16, 1};
    api.nvnCommandBufferCopyBufferToTexture(s.c, data.address, src->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
    api.nvnCommandBufferBarrier(s.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(src->id, smp));
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    return s.read(t->obj.get(), 16);
}

// A texture and a sampler bound apart, slot 1 of each; slot 0 holds others. Past the edge the repeating sampler gives the left texel.
NXTEST(texture_and_sampler_bound_apart) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "separate.frag"));
    auto& api = s.app.api;
    decltype(s.app.make_texture_2d(NVN_FORMAT_RGBA8, 2, 2)) tex[2] = {s.app.make_texture_2d(NVN_FORMAT_RGBA8, 2, 2), s.app.make_texture_2d(NVN_FORMAT_RGBA8, 2, 2)};
    NVNseparateTextureHandle th[2];
    NVNseparateSamplerHandle sh[2];
    for (int i = 0; i < 2; ++i) {
        const uint32_t texels[4] = {0xff000040u + i, 0xff008000u + i, 0xff000040u + i, 0xff008000u + i};
        const NVNcopyRegion all{0, 0, 0, 2, 2, 1};
        api.nvnTextureWriteTexels(tex[i]->obj.get(), nullptr, &all, texels);
        const int id = s.app.make_sampler([&](NVNsamplerBuilder& b) {
            api.nvnSamplerBuilderSetMinMagFilter(&b, NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST);
            const NVNwrapMode w = i ? NVN_WRAP_MODE_REPEAT : NVN_WRAP_MODE_CLAMP_TO_EDGE;
            api.nvnSamplerBuilderSetWrapMode(&b, w, w, w);
        });
        th[i] = api.nvnDeviceGetSeparateTextureHandle(s.app.device.get(), tex[i]->id);
        sh[i] = api.nvnDeviceGetSeparateSamplerHandle(s.app.device.get(), id);
        CHECK_EQ(th[i].value, 1ull << 32 | static_cast<uint32_t>(tex[i]->id));
        CHECK_EQ(sh[i].value, static_cast<uint64_t>(id) << 20);
    }
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    for (int way = 0; way < 2; ++way) {
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        if (way) {
            api.nvnCommandBufferBindSeparateTextures(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, 2, th);
            api.nvnCommandBufferBindSeparateSamplers(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, 2, sh);
        } else {
            api.nvnCommandBufferBindSeparateTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 1, th[1]);
            api.nvnCommandBufferBindSeparateSampler(s.c, NVN_SHADER_STAGE_FRAGMENT, 1, sh[1]);
        }
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        CHECK_EQ(count_other(s.read(t->obj.get()), 0xff000041u), size_t{0});
    }
    s.check_valid();
}

// The game loads a picture and draws a part over it before anything samples it: the rest of the picture stays, in every level.
NXTEST(a_first_pass_keeps_what_the_game_loaded) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW * 2, kH * 2, 0, 2);
    NVNtextureView one;
    api.nvnTextureViewSetDefaults(&one);
    api.nvnTextureViewSetLevels(&one, 1, 1);
    const std::vector<uint32_t> big(kW * kH * 4, 0xff102030u), small(kW * kH, 0xff405060u);
    const NVNcopyRegion b{0, 0, 0, kW * 2, kH * 2, 1}, sm{0, 0, 0, kW, kH, 1};
    api.nvnTextureWriteTexels(t->obj.get(), nullptr, &b, big.data());
    api.nvnTextureWriteTexels(t->obj.get(), &one, &sm, small.data());
    s.begin();
    NVNtexture* target = t->obj.get();
    const NVNtextureView* view = &one;
    api.nvnCommandBufferSetRenderTargets(s.c, 1, &target, &view, nullptr, nullptr);
    api.nvnCommandBufferSetViewport(s.c, 0, 0, kW, kH);
    api.nvnCommandBufferSetScissor(s.c, 0, 0, 8, kH);
    s.color(1, 1, 1, 1);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    const App::Buf out = s.app.make_buffer(kW * kH * 4);
    api.nvnCommandBufferBarrier(s.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
    api.nvnCommandBufferCopyTextureToBuffer(s.c, t->obj.get(), &one, &sm, out.address, NVN_COPY_FLAGS_NONE);
    CHECK_EQ(count_other(s.read(t->obj.get(), 4, kW * 2, kH * 2), 0xff102030u), size_t{0});
    const std::vector<uint8_t> px(out.ptr, out.ptr + out.size);
    CHECK_EQ(texel(px, 2, 2), 0xffffffffu);
    CHECK_EQ(texel(px, 12, 2), 0xff405060u);
    s.check_valid();
}

// Depth the game wrote into the storage of a texture nothing has drawn: the shadow lookup sees it.
NXTEST(depth_the_game_wrote_is_sampled) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "shadow_ref.frag"));
    auto& api = s.app.api;
    const int smp = s.app.make_sampler([&](NVNsamplerBuilder& b) { api.nvnSamplerBuilderSetCompare(&b, NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE, NVN_COMPARE_FUNC_LEQUAL); });
    const float half = 0.5f;
    uint32_t half_bits = 0;
    std::memcpy(&half_bits, &half, 4);
    for (const auto format : {NVN_FORMAT_DEPTH24, NVN_FORMAT_DEPTH32F, NVN_FORMAT_DEPTH24_STENCIL8, NVN_FORMAT_DEPTH16}) {
        auto d = s.app.make_texture_2d(format, 64, 64);
        auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
        REQUIRE(d != nullptr && t != nullptr);
        for (size_t i = 0; i + 4 <= d->size; i += 4) {
            const uint32_t v = format == NVN_FORMAT_DEPTH32F ? half_bits : format == NVN_FORMAT_DEPTH16 ? 0x80008000u : format == NVN_FORMAT_DEPTH24 ? 0x00800000u : 0x80000000u;
            std::memcpy(d->memory() + i, &v, 4);
        }
        for (const float ref : {0.4f, 0.6f}) {
            s.begin();
            set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
            s.color(ref, 0, 0, 0);
            api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(d->id, smp));
            api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            const uint32_t got = texel(s.read(t->obj.get()), 5, 5), want = ref < 0.5f ? 0xffffffffu : 0xff000000u;
            CHECK_EQ(got, want);
            if (got != want) std::printf("    format %d, reference %g\n", static_cast<int>(format), ref);
        }
    }
    s.check_valid();
}

// The commands that loaded such a depth texture are lost: the next ones load it again.
NXTEST(depth_the_game_wrote_after_lost_commands) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "shadow_ref.frag"));
    auto& api = s.app.api;
    const int smp = s.app.make_sampler([&](NVNsamplerBuilder& b) { api.nvnSamplerBuilderSetCompare(&b, NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE, NVN_COMPARE_FUNC_LEQUAL); });
    auto d = s.app.make_texture_2d(NVN_FORMAT_DEPTH32F, 64, 64);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    REQUIRE(d != nullptr && t != nullptr);
    const float half = 0.5f;
    for (size_t i = 0; i + 4 <= d->size; i += 4) std::memcpy(d->memory() + i, &half, 4);
    for (const bool lost : {true, false})
        for (const float ref : {0.4f, 0.6f}) {
            if (lost) nxrt::gfx::fault_arm(nxrt::gfx::Fault::EndCommands, 1, 1);
            const uint64_t loads = nxrt::nvn::be::gpu::counters().texture_uploads.load();
            s.begin();
            set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
            s.color(ref, 0, 0, 0);
            api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(d->id, smp));
            api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            const auto px = s.read(t->obj.get());
            nxrt::gfx::fault_disarm_all();
            if (!lost) CHECK_EQ(texel(px, 5, 5), ref < 0.5f ? 0xffffffffu : 0xff000000u);
            CHECK_EQ(nxrt::nvn::be::gpu::counters().texture_uploads.load() - loads, lost || ref < 0.5f ? 1ull : 0ull);
        }
    s.check_valid();
}

// A draw samples the depth it tests and writes: it sees the depth from before, and its own depth is kept.
NXTEST(depth_sampled_and_written_by_one_draw) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "shadow_ref.frag"));
    auto& api = s.app.api;
    const int smp = s.app.make_sampler([&](NVNsamplerBuilder& b) { api.nvnSamplerBuilderSetCompare(&b, NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE, NVN_COMPARE_FUNC_LEQUAL); });
    for (const bool stencil : {false, true}) {
        auto d = s.app.make_texture_2d(stencil ? NVN_FORMAT_DEPTH24_STENCIL8 : NVN_FORMAT_DEPTH32F, kW, kH);
        auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
        s.begin();
        set_target(s.app, s.c, t->obj.get(), d->obj.get(), kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        api.nvnCommandBufferClearDepthStencil(s.c, 0.5f, 1, 0, 0xff);
        NVNdepthStencilState ds;
        api.nvnDepthStencilStateSetDefaults(&ds);
        api.nvnDepthStencilStateSetDepthTestEnable(&ds, true);
        api.nvnDepthStencilStateSetDepthWriteEnable(&ds, true);
        api.nvnDepthStencilStateSetDepthFunc(&ds, NVN_DEPTH_FUNC_ALWAYS);
        if (stencil) {
            api.nvnDepthStencilStateSetStencilTestEnable(&ds, true);
            api.nvnDepthStencilStateSetStencilOp(&ds, NVN_FACE_FRONT_AND_BACK, NVN_STENCIL_OP_REPLACE, NVN_STENCIL_OP_REPLACE, NVN_STENCIL_OP_REPLACE);
        }
        api.nvnCommandBufferBindDepthStencilState(s.c, &ds);
        api.nvnCommandBufferSetDepthRange(s.c, 0.25f, 0.25f);
        s.color(0.4f, 0, 0, 0);                       // against 0.5: lit; against the new 0.25 it would not be
        api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(d->id, smp));
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        const App::Buf depth = s.app.make_buffer(kW * kH * 4);
        const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
        api.nvnCommandBufferBarrier(s.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
        api.nvnCommandBufferCopyTextureToBuffer(s.c, d->obj.get(), nullptr, &all, depth.address, NVN_COPY_FLAGS_NONE);
        CHECK_EQ(texel(s.read(t->obj.get()), 5, 5), 0xffffffffu);
        uint32_t z = 0;
        std::memcpy(&z, depth.ptr + (5 * kW + 5) * 4, 4);
        float zf = 0;
        std::memcpy(&zf, &z, 4);
        if (stencil) zf = static_cast<float>(z >> 8) / 16777215.0f;
        CHECK(std::fabs(zf - 0.25f) < 1e-4f);
        if (std::fabs(zf - 0.25f) >= 1e-4f) std::printf("    stencil %d, depth %g\n", stencil ? 1 : 0, zf);
    }
    s.check_valid();
}

// Copies between depth and colour textures carry the bytes, both ways.
NXTEST(copies_between_depth_and_colour) {
    App app;
    REQUIRE(app.init());
    auto& api = app.api;
    const struct { NVNformat depth, color; uint32_t value; } cases[] = {
        {NVN_FORMAT_DEPTH24_STENCIL8, NVN_FORMAT_RGBA8, 0x8040205au}, {NVN_FORMAT_DEPTH32F, NVN_FORMAT_R32F, 0x3f000000u}, {NVN_FORMAT_DEPTH16, NVN_FORMAT_R16, 0x40004000u}};
    for (const auto& k : cases) {
        const int bytes = k.depth == NVN_FORMAT_DEPTH16 ? 2 : 4;
        auto a = app.make_texture_2d(k.color, kW, kH), d = app.make_texture_2d(k.depth, kW, kH), b = app.make_texture_2d(k.color, kW, kH);
        REQUIRE(a && b && d);
        for (size_t i = 0; i + 4 <= a->size; i += 4) std::memcpy(a->memory() + i, &k.value, 4);
        const App::Buf out = app.make_buffer(kW * kH * 4);
        auto cb = app.make_cmdbuf();
        NVNcommandBuffer* c = cb->obj.get();
        api.nvnCommandBufferBeginRecording(c);
        const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
        api.nvnCommandBufferCopyTextureToTexture(c, a->obj.get(), nullptr, &all, d->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
        api.nvnCommandBufferCopyTextureToTexture(c, d->obj.get(), nullptr, &all, b->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
        api.nvnCommandBufferCopyTextureToBuffer(c, b->obj.get(), nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
        app.end_and_submit(*cb);
        app.finish();
        const std::vector<uint8_t> px(out.ptr, out.ptr + kW * kH * bytes);
        CHECK_EQ(count_other(px, k.value), size_t{0});
    }
    const auto v = app.validation();
    CHECK_EQ(v.errors, 0ull);
    if (!v.first_error.empty()) std::printf("    first error: %s\n", v.first_error.c_str());
}

// What is drawn into a picture the CPU can read stands in the game's memory once the GPU is done, block-linear and in rows, from a pass and a copy.
NXTEST(drawn_pictures_reach_the_games_memory) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    for (const int flags : {0, static_cast<int>(NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)}) {
        NVNtextureBuilder b;
        api.nvnTextureBuilderSetDevice(&b, s.app.device.get());
        api.nvnTextureBuilderSetDefaults(&b);
        api.nvnTextureBuilderSetFlags(&b, flags);
        api.nvnTextureBuilderSetTarget(&b, NVN_TEXTURE_TARGET_2D);
        api.nvnTextureBuilderSetSize2D(&b, 64, 32);
        api.nvnTextureBuilderSetFormat(&b, NVN_FORMAT_RGBA8);
        if (flags) api.nvnTextureBuilderSetStride(&b, 256);
        const size_t size = api.nvnTextureBuilderGetStorageSize(&b), align = api.nvnTextureBuilderGetStorageAlignment(&b);
        const size_t at = s.app.pool_main->take(size, std::max<size_t>(align, 4096));
        api.nvnTextureBuilderSetStorage(&b, s.app.pool_main->obj.get(), static_cast<ptrdiff_t>(at));
        NVNtexture t;
        std::memset(&t, 0, sizeof t);
        REQUIRE(api.nvnTextureInitialize(&t, &b));
        const uint8_t* mem = s.app.pool_main->base() + at;
        for (const float c : {1.0f, 0.0f}) {
            s.begin();
            set_target(s.app, s.c, &t, nullptr, 64, 32);
            s.color(c, 1, 0, 1);
            api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            s.app.end_and_submit(*s.cb);
            s.app.finish();
            const std::vector<uint8_t> px(mem, mem + 64 * 32 * 4);
            CHECK_EQ(count_other(px, c > 0 ? 0xff00ffffu : 0xff00ff00u), size_t{0});
        }
        api.nvnTextureFinalize(&t);
    }
    s.check_valid();
}

// A picture drawn in every submission stops going back to the game's memory, and does again once it was left alone for a while.
NXTEST(a_picture_drawn_all_the_time_stops_going_back) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH), other = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    const auto* mem = reinterpret_cast<const uint8_t*>(api.nvnTextureGetTextureAddress(t->obj.get()));
    const auto frame = [&](Tex& into, float red) {
        s.begin();
        set_target(s.app, s.c, into.obj.get(), nullptr, kW, kH);
        s.color(red, 1, 0, 1);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        s.app.end_and_submit(*s.cb);
        s.app.finish();
        uint32_t px;
        std::memcpy(&px, mem, 4);
        return px;
    };
    for (int i = 0; i < 4; ++i) CHECK_EQ(frame(*t, i & 1 ? 1.0f : 0.0f), i & 1 ? 0xff00ffffu : 0xff00ff00u);
    for (int i = 0; i < 20; ++i) frame(*t, 0.0f);
    CHECK_EQ(frame(*t, 1.0f), 0xff00ff00u);                 // not every time any more
    for (int i = 0; i < 70; ++i) frame(*other, 0.0f);
    CHECK_EQ(frame(*t, 1.0f), 0xff00ffffu);
    s.check_valid();
}

// DrawTexture: a part of a texture into a part of the target, with the scissor, the channel mask, blending and a mirrored source.
NXTEST(draw_texture) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, 8, 8);
    std::vector<uint32_t> src(64);
    for (uint32_t i = 0; i < 64; ++i) src[i] = 0xff000000u | (i % 8 * 16) | (i / 8 * 16) << 8 | 0x400000u;
    const NVNcopyRegion all{0, 0, 0, 8, 8, 1};
    api.nvnTextureWriteTexels(t->obj.get(), nullptr, &all, src.data());
    const uint64_t h = s.app.texture_handle(t->id, s.app.make_nearest_sampler());
    auto target = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    s.begin();
    set_target(s.app, s.c, target->obj.get(), nullptr, kW, kH);
    api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
    // the regions are four floats: x0, y0, x1, y1
    const auto draw = [&](const float (&dst)[4], const float (&from)[4]) {
        api.nvnCommandBufferDrawTexture(s.c, h, reinterpret_cast<const NVNdrawTextureRegion*>(dst), reinterpret_cast<const NVNdrawTextureRegion*>(from));
    };
    const float whole[4] = {0, 0, 8, 8}, mirrored[4] = {8, 0, 0, 8}, one[4] = {0, 0, 8, 8}, two[4] = {8, 0, 16, 8}, big[4] = {16, 0, 32, 16}, below[4] = {0, 8, 8, 16},
                none[4] = {4, 4, 4, 8};
    draw(one, whole);
    draw(two, mirrored);
    draw(none, whole);
    api.nvnCommandBufferSetScissor(s.c, 0, 0, 24, kH);
    draw(big, whole);
    api.nvnCommandBufferSetScissor(s.c, 0, 0, kW, kH);
    NVNchannelMaskState m;
    api.nvnChannelMaskStateSetDefaults(&m);
    api.nvnChannelMaskStateSetChannelMask(&m, 0, false, true, false, false);
    api.nvnCommandBufferBindChannelMaskState(s.c, &m);
    draw(below, whole);
    api.nvnChannelMaskStateSetDefaults(&m);
    api.nvnCommandBufferBindChannelMaskState(s.c, &m);
    s.color(1, 1, 1, 1);                                              // the game's next draw finds its own pipeline again
    api.nvnCommandBufferSetScissor(s.c, 31, 15, 1, 1);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    const auto px = s.read(target->obj.get());
    size_t wrong = 0;
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            uint32_t want = 0;
            if (x == 31 && y == 15) want = 0xffffffffu;
            else if (x < 8 && y < 8) want = src[static_cast<size_t>(y * 8 + x)];
            else if (x < 16 && y < 8) want = src[static_cast<size_t>(y * 8 + 15 - x)];
            else if (x < 8) want = src[static_cast<size_t>((y - 8) * 8 + x)] & 0xff00u;
            else if (x >= 16 && x < 24) want = src[static_cast<size_t>(y / 2 * 8 + (x - 16) / 2)];
            if (texel(px, x, y) != want && !wrong++) std::printf("    %d,%d: %08x, want %08x\n", x, y, texel(px, x, y), want);
        }
    CHECK_EQ(wrong, size_t{0});
    s.check_valid();
}

// Other shaders set on a program that recorded commands bind: those commands draw with the shaders it had.
NXTEST(set_shaders_leaves_recorded_commands_alone) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    auto other = s.app.make_program({synth("screen.vert"), synth("frag_depth.frag")});
    REQUIRE(other != nullptr);
    s.begin();
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    s.color(0, 1, 0, 1);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    const nxrt::nvn::be::Program* before = nxrt::nvn::be::host_of<nxrt::nvn::be::Program>(s.prog.get());
    REQUIRE(before != nullptr);
    const nxrt::nvn::be::ShaderInfo* fs = before->stage[1];
    api.nvnProgramSetShaders(s.prog.get(), 0, nullptr);
    CHECK(before->stage[1] == fs);
    CHECK(nxrt::nvn::be::host_of<nxrt::nvn::be::Program>(s.prog.get()) != before);
    CHECK_EQ(count_other(s.read(t->obj.get()), 0xff00ff00u), size_t{0});
    s.check_valid();
}

// Blending with a second colour that the shader does not write takes it as (0, 0, 0, 1).
NXTEST(blending_with_a_second_colour_nobody_writes) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    const struct { NVNblendFunc src, dst; uint32_t want; } cases[] = {
        {NVN_BLEND_FUNC_SRC1_ALPHA, NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA, 0xffffffu}, {NVN_BLEND_FUNC_SRC1_COLOR, NVN_BLEND_FUNC_ZERO, 0u},
        {NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR, NVN_BLEND_FUNC_ZERO, 0xffffffu}};
    for (const auto& k : cases) {
        auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        NVNcolorState cs;
        api.nvnColorStateSetDefaults(&cs);
        api.nvnColorStateSetBlendEnable(&cs, 0, true);
        api.nvnCommandBufferBindColorState(s.c, &cs);
        NVNblendState bs;
        api.nvnBlendStateSetDefaults(&bs);
        api.nvnBlendStateSetBlendFunc(&bs, k.src, k.dst, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO);
        api.nvnCommandBufferBindBlendState(s.c, &bs);
        s.color(1, 1, 1, 1);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        CHECK_EQ(texel(s.read(t->obj.get()), 5, 5) & 0xffffffu, k.want);
    }
    s.check_valid();
}

// A picture loaded with copies on the GPU repeats as one the processor wrote. One that was drawn into is held at its edge (rt_sampler_clamp).
NXTEST(loaded_textures_repeat) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "separate.frag"));
    auto& api = s.app.api;
    const int id = s.app.make_sampler([&](NVNsamplerBuilder& b) {
        api.nvnSamplerBuilderSetMinMagFilter(&b, NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST);
        api.nvnSamplerBuilderSetWrapMode(&b, NVN_WRAP_MODE_REPEAT, NVN_WRAP_MODE_REPEAT, NVN_WRAP_MODE_REPEAT);
    });
    const uint32_t texels[4] = {0xff000041u, 0xff008001u, 0xff000041u, 0xff008001u};     // past the right edge: the left texel, or the right one
    const App::Buf data = s.app.make_buffer(sizeof texels);
    std::memcpy(data.ptr, texels, sizeof texels);
    const NVNcopyRegion all{0, 0, 0, 2, 2, 1};
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    enum { Processor, Buffer, Texture, Drawn, DrawnThenCopied, Ways };
    for (int way = 0; way < Ways; ++way) {
        auto tex = s.app.make_texture_2d(NVN_FORMAT_RGBA8, 2, 2), first = s.app.make_texture_2d(NVN_FORMAT_RGBA8, 2, 2);
        const bool copied = way == Texture || way == DrawnThenCopied;
        auto& filled = copied ? first : tex;
        if (way == Processor) api.nvnTextureWriteTexels(tex->obj.get(), nullptr, &all, texels);
        s.begin();
        if (way == Drawn || way == DrawnThenCopied) {
            set_target(s.app, s.c, filled->obj.get(), nullptr, 2, 2);
            api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        }
        if (way != Processor) api.nvnCommandBufferCopyBufferToTexture(s.c, data.address, filled->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
        if (copied) api.nvnCommandBufferCopyTextureToTexture(s.c, first->obj.get(), nullptr, &all, tex->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
        api.nvnCommandBufferBarrier(s.c, NVN_BARRIER_ORDER_FRAGMENTS_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        api.nvnCommandBufferBindSeparateTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 1, api.nvnDeviceGetSeparateTextureHandle(s.app.device.get(), tex->id));
        api.nvnCommandBufferBindSeparateSampler(s.c, NVN_SHADER_STAGE_FRAGMENT, 1, api.nvnDeviceGetSeparateSamplerHandle(s.app.device.get(), id));
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        const size_t other = count_other(s.read(t->obj.get()), way < Drawn ? 0xff000041u : 0xff008001u);
        if (other) std::printf("    way %d\n", way);
        CHECK_EQ(other, size_t{0});
    }
    s.check_valid();
}

// Commands behind an event wait until the processor signals it. A signal that never comes costs the time limit, not the game.
NXTEST(commands_wait_for_an_event) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    const App::Buf mem = s.app.make_buffer(256);
    NVNeventBuilder eb;
    std::memset(&eb, 0, sizeof eb);
    api.nvnEventBuilderSetDefaults(&eb);
    api.nvnEventBuilderSetStorage(&eb, s.app.pool_main->obj.get(), mem.ptr - s.app.pool_main->base());
    alignas(8) NVNevent ev;
    alignas(8) NVNsync sync;
    REQUIRE(api.nvnEventInitialize(&ev, &eb));
    REQUIRE(api.nvnSyncInitialize(&sync, s.app.device.get()));
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    for (const bool wrap : {false, true}) {
        api.nvnEventSignal(&ev, NVN_EVENT_SIGNAL_MODE_WRITE, 7);
        s.begin();
        api.nvnCommandBufferWaitEvent(s.c, &ev, wrap ? NVN_EVENT_WAIT_MODE_GEQUAL_WRAP : NVN_EVENT_WAIT_MODE_EQUAL, 9);
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        s.app.end_and_submit(*s.cb);
        api.nvnQueueFenceSync(s.app.queue.get(), &sync, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
        api.nvnQueueFlush(s.app.queue.get());
        CHECK_EQ(static_cast<int>(api.nvnSyncWait(&sync, 50000000ull)), static_cast<int>(NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED));
        api.nvnEventSignal(&ev, NVN_EVENT_SIGNAL_MODE_WRITE, wrap ? 12 : 9);
        const int r = api.nvnSyncWait(&sync, 300000000ull);      // well before the limit
        CHECK(r == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED || r == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED);
    }
    // the GPU's own signal, earlier in the same commands; then one that never comes
    s.begin();
    api.nvnCommandBufferSignalEvent(s.c, &ev, NVN_EVENT_SIGNAL_MODE_ADD, NVN_EVENT_SIGNAL_LOCATION_BOTTOM, 0, 3);
    api.nvnCommandBufferWaitEvent(s.c, &ev, NVN_EVENT_WAIT_MODE_EQUAL, 15);
    s.app.end_and_submit(*s.cb);
    s.app.finish();
    CHECK_EQ(nxrt::nvn::be::host_of<nxrt::nvn::be::Event>(&ev)->waits_missed, 0);      // no wait ended by its time limit
    CHECK_EQ(api.nvnEventGetValue(&ev), 15u);
    s.begin();
    api.nvnCommandBufferWaitEvent(s.c, &ev, NVN_EVENT_WAIT_MODE_EQUAL, 99);
    s.app.end_and_submit(*s.cb);
    s.app.finish();
    CHECK_EQ(nxrt::nvn::be::host_of<nxrt::nvn::be::Event>(&ev)->waits_missed, 1);
    api.nvnSyncFinalize(&sync);
    api.nvnEventFinalize(&ev);
    s.check_valid();
}

// A sampler with a comparison, used by a shader that only samples: the console returns the texel.
NXTEST(plain_sample_through_a_comparing_sampler) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "texture.frag"));
    const float half = 0.25f;
    const auto px = sample(s, NVN_FORMAT_R32F, &half, 4, [&](NVNsamplerBuilder& b) {
        s.app.api.nvnSamplerBuilderSetMinMagFilter(&b, NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST);
        s.app.api.nvnSamplerBuilderSetCompare(&b, NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE, NVN_COMPARE_FUNC_GREATER);
    });
    float got;
    std::memcpy(&got, px.data(), 4);
    CHECK_EQ(got, 0.25f);
    s.check_valid();
}

// And the other way round: a shader that compares, through a sampler without a comparison.
NXTEST(comparing_sample_through_a_plain_sampler) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "shadow_ref.frag"));
    auto& api = s.app.api;
    const int smp = s.app.make_sampler([&](NVNsamplerBuilder& b) { api.nvnSamplerBuilderSetCompare(&b, NVN_COMPARE_MODE_NONE, NVN_COMPARE_FUNC_LEQUAL); });
    auto d = s.app.make_texture_2d(NVN_FORMAT_DEPTH32F, 16, 16);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    for (const float ref : {0.25f, 0.75f}) {
        s.begin();
        set_target(s.app, s.c, nullptr, d->obj.get(), 16, 16);
        api.nvnCommandBufferClearDepthStencil(s.c, 0.5f, 1, 0, 0);
        api.nvnCommandBufferBarrier(s.c, NVN_BARRIER_ORDER_FRAGMENTS_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        s.color(ref, 0, 0, 0);
        api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(d->id, smp));
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        CHECK_EQ(texel(s.read(t->obj.get()), 5, 5), ref < 0.5f ? 0xffffffffu : 0xff000000u);
    }
    s.check_valid();
}

// Where red is in the 16-bit formats, and the alpha of formats that have none: 1, whatever their unused bits hold.
NXTEST(channels_of_packed_formats) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "texture.frag"));
    struct Case { const char* what; int format; uint32_t value; int bytes; float want[4]; };
    const Case cases[] = {
        {"RGB565, low", NVN_FORMAT_RGB565, 0x001f, 2, {1, 0, 0, 1}},
        {"BGR565, low", NVN_FORMAT_BGR565, 0x001f, 2, {0, 0, 1, 1}},
        {"RGB5, low", NVN_FORMAT_RGB5, 0x001f, 2, {1, 0, 0, 1}},
        {"RGB5A1, low", NVN_FORMAT_RGB5A1, 0x001f, 2, {1, 0, 0, 0}},
        {"RGB5A1, top", NVN_FORMAT_RGB5A1, 0x8000, 2, {0, 0, 0, 1}},
        {"BGR5, low", NVN_FORMAT_BGR5, 0x001f, 2, {0, 0, 1, 1}},
        {"BGR5A1, low", NVN_FORMAT_BGR5A1, 0x001f, 2, {0, 0, 1, 0}},
        {"BGR5A1, top", NVN_FORMAT_BGR5A1, 0x8000, 2, {0, 0, 0, 1}},
        {"A1BGR5, low", NVN_FORMAT_A1BGR5, 0x0001, 2, {0, 0, 0, 1}},
        {"A1BGR5, top", NVN_FORMAT_A1BGR5, 0xf800, 2, {1, 0, 0, 0}},
        {"RGBA4, low", NVN_FORMAT_RGBA4, 0x000f, 2, {1, 0, 0, 0}},
        {"RGBX8", NVN_FORMAT_RGBX8, 0x000000ff, 4, {1, 0, 0, 1}},
        {"BGRX8", NVN_FORMAT_BGRX8, 0x000000ff, 4, {0, 0, 1, 1}},
        {"RGBA8", NVN_FORMAT_RGBA8, 0x000000ff, 4, {1, 0, 0, 0}},
    };
    for (const Case& k : cases) {
        const auto px = sample(s, k.format, &k.value, static_cast<size_t>(k.bytes), [&](NVNsamplerBuilder& b) {
            s.app.api.nvnSamplerBuilderSetMinMagFilter(&b, NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST);
        });
        float got[4];
        std::memcpy(got, px.data(), sizeof got);
        const bool same = !std::memcmp(got, k.want, sizeof got);
        CHECK(same);
        if (!same) std::printf("    %s: %g %g %g %g\n", k.what, got[0], got[1], got[2], got[3]);
    }
    s.check_valid();
}

// Red drawn, cleared (in a pass, with a mask, and outside one) or blended into the 16-bit formats is where the console has it, and is red when sampled.
NXTEST(drawing_into_packed_formats) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto show = s.app.make_program({synth("screen.vert"), synth("texture.frag")});
    REQUIRE(show != nullptr);
    const int smp = s.app.make_sampler([](NVNsamplerBuilder&) {});
    struct Case { const char* name; NVNformat format, view; uint16_t red, blue, unused; };
    const Case cases[] = {
        {"RGB565", NVN_FORMAT_RGB565, NVN_FORMAT_NONE, 0x001f, 0xf800, 0},
        {"BGR565", NVN_FORMAT_BGR565, NVN_FORMAT_NONE, 0xf800, 0x001f, 0},
        {"RGB5A1", NVN_FORMAT_RGB5A1, NVN_FORMAT_NONE, 0x801f, 0xfc00, 0},
        {"BGR5A1", NVN_FORMAT_BGR5A1, NVN_FORMAT_NONE, 0xfc00, 0x801f, 0},
        {"RGB5", NVN_FORMAT_RGB5, NVN_FORMAT_NONE, 0x001f, 0x7c00, 0x8000},
        {"BGR5", NVN_FORMAT_BGR5, NVN_FORMAT_NONE, 0x7c00, 0x001f, 0x8000},
        {"BGR565 as RGB565", NVN_FORMAT_BGR565, NVN_FORMAT_RGB565, 0x001f, 0xf800, 0},
        {"RGB565 as BGR565", NVN_FORMAT_RGB565, NVN_FORMAT_BGR565, 0xf800, 0x001f, 0},
    };
    enum Way { kDraw, kBlend, kClear, kMaskedClear, kClearTexture, kWays };
    const float red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
    for (const Case& k : cases)
        for (int way = 0; way < kWays; ++way) {
            if (k.view != NVN_FORMAT_NONE && way == kClearTexture) continue;
            auto t = s.app.make_texture_2d(k.format, kW, kH), seen = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
            REQUIRE(t != nullptr && seen != nullptr);
            s.begin();
            NVNtextureView v;
            api.nvnTextureViewSetDefaults(&v);
            if (k.view != NVN_FORMAT_NONE) api.nvnTextureViewSetFormat(&v, k.view);
            set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
            const NVNtexture* target = t->obj.get();
            const NVNtextureView* view = &v;
            if (k.view != NVN_FORMAT_NONE) api.nvnCommandBufferSetRenderTargets(s.c, 1, &target, &view, nullptr, nullptr);
            if (way != kClearTexture) api.nvnCommandBufferClearColor(s.c, 0, way == kClear ? red : blue, NVN_CLEAR_COLOR_MASK_RGBA);
            if (way == kBlend) {                             // what is there times 0 and the red times 1
                NVNcolorState cs;
                api.nvnColorStateSetDefaults(&cs);
                api.nvnColorStateSetBlendEnable(&cs, 0, true);
                api.nvnCommandBufferBindColorState(s.c, &cs);
                NVNblendState bs;
                api.nvnBlendStateSetDefaults(&bs);
                api.nvnBlendStateSetBlendFunc(&bs, NVN_BLEND_FUNC_DST_COLOR, NVN_BLEND_FUNC_ONE_MINUS_DST_COLOR, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO);
                api.nvnCommandBufferBindBlendState(s.c, &bs);
            }
            if (way == kDraw || way == kBlend) {
                s.color(1, 0, way == kDraw ? 0.0f : 1.0f, 1);
                api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            }
            if (way == kMaskedClear) {
                api.nvnCommandBufferClearColor(s.c, 0, red, 0x1);
                api.nvnCommandBufferClearColor(s.c, 0, kBlack, 0x4);
            }
            if (way == kClearTexture) api.nvnCommandBufferClearTexture(s.c, t->obj.get(), nullptr, nullptr, red, NVN_CLEAR_COLOR_MASK_RGBA);
            const bool is_red = way != kBlend;
            const auto px = s.read(t->obj.get(), 2);
            uint16_t bits;
            std::memcpy(&bits, &px[(5 * kW + 5) * 2], 2);
            CHECK_EQ(bits & ~k.unused, is_red ? k.red : k.blue);
            if ((bits & ~k.unused) != (is_red ? k.red : k.blue)) std::printf("    %s, way %d\n", k.name, way);
            if (k.view != NVN_FORMAT_NONE) continue;
            s.begin();
            api.nvnCommandBufferBindProgram(s.c, show.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
            set_target(s.app, s.c, seen->obj.get(), nullptr, kW, kH);
            api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(t->id, smp));
            api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            CHECK_EQ(texel(s.read(seen->obj.get()), 5, 5), is_red ? 0xff0000ffu : 0xffff0000u);
        }
    s.check_valid();
}

// Copies between a 16-bit colour format and RGBA8, of one size and scaled, mirrored and not: red stays red whichever end the format has it at.
NXTEST(packed_formats_keep_their_colours_in_scaled_copies) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    struct Case { const char* name; NVNformat format; uint16_t red, blue, unused; };
    const Case cases[] = {
        {"RGB565", NVN_FORMAT_RGB565, 0x001f, 0xf800, 0},
        {"BGR565", NVN_FORMAT_BGR565, 0xf800, 0x001f, 0},
        {"RGB5A1", NVN_FORMAT_RGB5A1, 0x801f, 0xfc00, 0},
        {"BGR5A1", NVN_FORMAT_BGR5A1, 0xfc00, 0x801f, 0},
    };
    const float red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
    const NVNcopyRegion all = {0, 0, 0, kW, kH, 1}, right = {kW / 2, 0, 0, kW / 2, kH, 1};
    for (const Case& k : cases)
        for (const int flags : {0, static_cast<int>(NVN_COPY_FLAGS_LINEAR_FILTER_BIT), static_cast<int>(NVN_COPY_FLAGS_MIRROR_X_BIT)})
            for (const bool scaled : {false, true}) {
                auto wide = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH), packed = s.app.make_texture_2d(k.format, kW, kH);
                auto back = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
                REQUIRE(wide != nullptr && packed != nullptr && back != nullptr);
                s.begin();                                   // left half blue, right half red
                set_target(s.app, s.c, wide->obj.get(), nullptr, kW, kH);
                api.nvnCommandBufferClearColor(s.c, 0, blue, NVN_CLEAR_COLOR_MASK_RGBA);
                api.nvnCommandBufferSetScissor(s.c, kW / 2, 0, kW / 2, kH);
                api.nvnCommandBufferClearColor(s.c, 0, red, NVN_CLEAR_COLOR_MASK_RGBA);
                api.nvnCommandBufferSetScissor(s.c, 0, 0, kW, kH);
                const NVNcopyRegion& from = scaled ? right : all;      // scaled: the red half over everything
                api.nvnCommandBufferCopyTextureToTexture(s.c, wide->obj.get(), nullptr, &from, packed->obj.get(), nullptr, &all, flags);
                const auto px = s.read(packed->obj.get(), 2);
                s.begin();
                api.nvnCommandBufferCopyTextureToTexture(s.c, packed->obj.get(), nullptr, &from, back->obj.get(), nullptr, &all, flags);
                const auto rgba = s.read(back->obj.get());
                const bool mirrored = (flags & NVN_COPY_FLAGS_MIRROR_X_BIT) != 0;
                for (const int x : {3, kW - 4}) {
                    const bool right_side = x > kW / 2;
                    const uint16_t want = scaled || right_side != mirrored ? k.red : k.blue;
                    uint16_t bits;
                    std::memcpy(&bits, &px[static_cast<size_t>(5 * kW + x) * 2], 2);
                    const uint32_t want32 = scaled || right_side ? 0xff0000ffu : 0xffff0000u;     // mirrored twice: as it was
                    CHECK_EQ(bits, want);
                    CHECK_EQ(texel(rgba, x, 5), want32);
                    if (bits != want || texel(rgba, x, 5) != want32) std::printf("    %s, flags %d, scaled %d, x %d\n", k.name, flags, scaled, x);
                }
            }
    s.check_valid();
}

// A reference depth outside 0..1 in a shadow lookup: limited for a 24-bit depth texture, also where the driver keeps that as floats, and not for real floats.
NXTEST(shadow_references_past_the_far_plane) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "shadow_ref.frag"));
    auto& api = s.app.api;
    for (const auto func : {NVN_COMPARE_FUNC_LEQUAL, NVN_COMPARE_FUNC_GEQUAL}) {
        const bool less = func == NVN_COMPARE_FUNC_LEQUAL;
        const int smp = s.app.make_sampler([&](NVNsamplerBuilder& b) { api.nvnSamplerBuilderSetCompare(&b, NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE, func); });
        for (const auto format : {NVN_FORMAT_DEPTH24, NVN_FORMAT_DEPTH32F, NVN_FORMAT_DEPTH24_STENCIL8, NVN_FORMAT_DEPTH16}) {
            auto d = s.app.make_texture_2d(format, 16, 16);
            auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
            REQUIRE(d != nullptr && t != nullptr);
            for (const float ref : {less ? 1.5f : -0.5f, less ? -0.5f : 1.5f}) {        // past the cleared depth, and well before it
                s.begin();
                set_target(s.app, s.c, nullptr, d->obj.get(), 16, 16);
                api.nvnCommandBufferClearDepthStencil(s.c, less ? 1.0f : 0.0f, 1, 0, 0);
                api.nvnCommandBufferBarrier(s.c, NVN_BARRIER_ORDER_FRAGMENTS_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
                set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
                s.color(ref, 0, 0, 0);
                api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(d->id, smp));
                api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
                const bool lit = format != NVN_FORMAT_DEPTH32F || (ref < 0) == less;
                const uint32_t got = texel(s.read(t->obj.get()), 5, 5);
                CHECK_EQ(got, lit ? 0xffffffffu : 0xff000000u);
                if (got != (lit ? 0xffffffffu : 0xff000000u)) std::printf("    format %d, reference %g\n", static_cast<int>(format), ref);
            }
        }
    }
    s.check_valid();
}

// An integer texture read by a float shader: the bits arrive unchanged, as on the console.
NXTEST(integer_texture_through_a_float_sampler) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "texture.frag"));
    for (const int format : {NVN_FORMAT_R32UI, NVN_FORMAT_R32I}) {
        const float v = 0.75f;
        const auto px = sample(s, format, &v, 4, [&](NVNsamplerBuilder& b) { s.app.api.nvnSamplerBuilderSetMinMagFilter(&b, NVN_MIN_FILTER_LINEAR, NVN_MAG_FILTER_LINEAR); });
        float got;
        std::memcpy(&got, px.data(), 4);
        CHECK_EQ(got, 0.75f);
    }
    s.check_valid();
}

// Without a descriptor set a draw is left out; the next one, with memory again, is drawn.
NXTEST(draw_without_a_descriptor_set_is_left_out) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "texture.frag"));
    auto& api = s.app.api;
    const int smp = s.app.make_sampler([](NVNsamplerBuilder&) {});
    const uint32_t white = 0xffffffffu;
    const App::Buf data = s.app.make_buffer(16 * 16 * 4);
    for (size_t i = 0; i < 16 * 16; ++i) std::memcpy(data.ptr + i * 4, &white, 4);
    for (const bool fail : {true, false}) {
        auto src = s.app.make_texture_2d(NVN_FORMAT_RGBA8, 16, 16);      // a texture of its own: its set is in no cache
        auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
        const uint64_t before = s.app.dev ? nxrt::nvn::be::gpu::counters().draws_skipped.load() : 0;
        s.begin();
        const NVNcopyRegion all{0, 0, 0, 16, 16, 1};
        api.nvnCommandBufferCopyBufferToTexture(s.c, data.address, src->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
        api.nvnCommandBufferBarrier(s.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(src->id, smp));
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        if (fail) nxrt::gfx::fault_arm(nxrt::gfx::Fault::DescriptorSet, 1, 1000);
        const auto px = s.read(t->obj.get());
        nxrt::gfx::fault_disarm_all();
        CHECK_EQ(texel(px, kW / 2, kH / 2) & 0xffffffu, fail ? 0u : 0xffffffu);
        CHECK_EQ(nxrt::nvn::be::gpu::counters().draws_skipped.load() - before, fail ? 1ull : 0ull);
    }
    s.check_valid();
}

// A game that waits for the timestamp of a samples-passed report finds the counter there already.
NXTEST(sample_count_arrives_before_its_timestamp) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    constexpr int kReports = 64;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const App::Buf rep = s.app.make_buffer(kReports * 16);
    std::memset(rep.ptr, 0, rep.size);
    s.begin();
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    s.color(1, 1, 1, 1);
    for (int i = 0; i < kReports; ++i) {
        api.nvnCommandBufferResetCounter(s.c, NVN_COUNTER_TYPE_SAMPLES_PASSED);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        api.nvnCommandBufferReportCounter(s.c, NVN_COUNTER_TYPE_SAMPLES_PASSED, rep.address + static_cast<uint64_t>(i) * 16);
    }
    std::atomic<bool> stop{false}, polling{false};
    int early = 0, seen = 0;
    std::thread poll([&] {
        auto* w = reinterpret_cast<std::atomic<uint64_t>*>(rep.ptr);
        polling = true;
        for (int i = 0; i < kReports; ++i) {
            while (!w[i * 2 + 1].load(std::memory_order_acquire))
                if (stop.load() && !w[i * 2 + 1].load(std::memory_order_acquire)) return;
            ++seen;
            if (w[i * 2].load(std::memory_order_acquire) != kW * kH) ++early;
        }
    });
    while (!polling) std::this_thread::yield();
    s.read(t->obj.get());
    stop = true;
    poll.join();
    CHECK_EQ(seen, kReports);
    CHECK_EQ(early, 0);
    for (int i = 0; i < kReports; ++i) {
        uint64_t v[2];
        std::memcpy(v, rep.ptr + i * 16, 16);
        CHECK_EQ(v[0], static_cast<uint64_t>(kW * kH));
        CHECK(v[1] != 0);
    }
    s.check_valid();
}

NXTEST(viewport_limits) {
    VkPhysicalDeviceLimits l = {};
    l.maxViewportDimensions[0] = l.maxViewportDimensions[1] = 16384;
    l.viewportBoundsRange[0] = -32768;
    l.viewportBoundsRange[1] = 32767;
    using nxrt::nvn::be::gpu::viewport_in_limits;
    CHECK(viewport_in_limits({0, 0, 1920, 1080, 0, 1}, l));
    CHECK(viewport_in_limits({0, 1080, 1920, -1080, 0, 1}, l));
    CHECK(viewport_in_limits({-32768, 0, 16384, 16384, 0, 1}, l));
    CHECK(!viewport_in_limits({0, 0, 16385, 1080, 0, 1}, l));
    CHECK(!viewport_in_limits({0, 0, 1920, -16385, 0, 1}, l));
    CHECK(!viewport_in_limits({-32769, 0, 100, 100, 0, 1}, l));
    CHECK(!viewport_in_limits({32700, 0, 100, 100, 0, 1}, l));
    CHECK(!viewport_in_limits({0, -32760, 100, -100, 0, 1}, l));
    CHECK(!viewport_in_limits({0, 0, 0, 100, 0, 1}, l));
}

NXTEST(fault_lists) {
    using namespace nxrt::gfx;
    CHECK(fault_arm_text("present_submit@2, device_memory@1x2"));
    CHECK(!fault_hit(Fault::PresentSubmit));
    CHECK(fault_hit(Fault::PresentSubmit));
    CHECK(!fault_hit(Fault::PresentSubmit));
    CHECK(fault_hit(Fault::DeviceMemory));
    CHECK(fault_hit(Fault::DeviceMemory));
    CHECK(!fault_hit(Fault::DeviceMemory));
    CHECK(!fault_arm_text("swapchain@0"));
    CHECK(!fault_arm_text("no_such_fault@1"));
    CHECK(!fault_arm_text("swapchain@1y"));
    CHECK_EQ(g_faults_armed.load(), 0u);
    fault_disarm_all();
}

// A submission whose commands cannot be recorded, or that the driver refuses a few times: the wait for it returns and the next frame is drawn.
NXTEST(submissions_survive_a_short_of_memory_driver) {
    using nxrt::gfx::Fault;
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    struct Step { Fault f; uint32_t count; bool drawn; } const steps[] = {
        {Fault::BeginCommands, 1, true}, {Fault::BeginCommands, 2, false}, {Fault::EndCommands, 1, false}, {Fault::GuestSubmit, 3, true}};
    int shade = 1;
    for (const Step& st : steps) {
        for (const bool fail : {true, false}) {
            const float v = static_cast<float>(16 * shade++) / 255.0f;
            s.begin();
            set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
            s.color(v, v, v, 1);
            s.app.api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            if (fail) nxrt::gfx::fault_arm(st.f, 1, st.count);
            const auto px = s.read(t->obj.get());
            CHECK_EQ(nxrt::gfx::g_faults_armed.load(), 0u);
            nxrt::gfx::fault_disarm_all();
            if (!fail || st.drawn) CHECK_EQ(texel(px, 3, 3) & 0xffu, static_cast<uint32_t>(16 * (shade - 1)));
        }
    }
    CHECK(!s.app.dev->device_lost());
    s.check_valid();
}

// Two draws in one pass: only a barrier that orders something ends it.
NXTEST(barriers_with_nothing_to_do_keep_the_pass) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const auto passes = [&](int bits) {
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        s.color(0, 1, 0, 1);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        api.nvnCommandBufferBarrier(s.c, bits);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        const uint64_t before = nxrt::nvn::be::gpu::counters().passes.load();
        s.read(t->obj.get());
        return nxrt::nvn::be::gpu::counters().passes.load() - before;
    };
    CHECK_EQ(passes(NVN_BARRIER_INVALIDATE_TEXTURE_DESCRIPTOR_BIT), 1ull);
    CHECK_EQ(passes(NVN_BARRIER_INVALIDATE_ZCULL_BIT), 1ull);
    CHECK_EQ(passes(NVN_BARRIER_INVALIDATE_TEXTURE_DESCRIPTOR_BIT | NVN_BARRIER_INVALIDATE_ZCULL_BIT), 1ull);
    CHECK_EQ(passes(NVN_BARRIER_ORDER_PRIMITIVES_BIT), 2ull);
    CHECK_EQ(passes(NVN_BARRIER_ORDER_FRAGMENTS_BIT | NVN_BARRIER_INVALIDATE_ZCULL_BIT), 2ull);
    s.check_valid();
}

int64_t full_barriers() {
    for (const auto& [name, v] : nxrt::gauge_read_all()) if (name == "nvn.cnt.barriers_mem") return v;
    return -1;
}

// Passes that only read a storage image need no full barrier between them; the storage write after them does.
NXTEST(reading_a_storage_image_is_no_write) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "image_load.frag"));
    auto& api = s.app.api;
    auto store = s.app.make_program({synth("screen.vert"), synth("image_store.frag")});
    REQUIRE(store != nullptr);
    auto img = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH, NVN_TEXTURE_FLAGS_IMAGE, 1, false);
    api.nvnTexturePoolRegisterImage(s.app.tex_pool.get(), 300, img->obj.get(), nullptr);
    const NVNimageHandle h = api.nvnDeviceGetImageHandle(s.app.device.get(), 300);
    std::vector<std::unique_ptr<Tex>> t;
    // compressible: such pictures do not go back to the game's memory, which has barriers of its own
    for (int i = 0; i < 9; ++i) t.push_back(s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH, NVN_TEXTURE_FLAGS_COMPRESSIBLE));
    const auto draw = [&](NVNprogram* p, int target) {
        api.nvnCommandBufferBindProgram(s.c, p, NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
        api.nvnCommandBufferBindImage(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, h);
        set_target(s.app, s.c, t[target]->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    };
    // green into the image, `readers` passes that read it, then red into it and one more reader
    const auto run = [&](int readers) {
        s.begin();
        s.color(0, 1, 0, 1);
        draw(store.get(), 0);
        for (int i = 1; i <= readers; ++i) draw(s.prog.get(), i);
        s.color(1, 0, 0, 1);
        draw(store.get(), 0);
        draw(s.prog.get(), 8);
        const int64_t before = full_barriers();
        CHECK_EQ(count_other(s.read(t[8]->obj.get()), 0xff0000ffu), size_t{0});
        return full_barriers() - before;
    };
    run(6);                                                      // the images get their layouts
    const int64_t two = run(2), six = run(6);
    std::printf("    full barriers with 2 and 6 readers: %lld %lld\n", static_cast<long long>(two), static_cast<long long>(six));
    CHECK_EQ(two, six);
    s.begin();
    CHECK_EQ(count_other(s.read(t[6]->obj.get()), 0xff00ff00u), size_t{0});
    s.check_valid();
}

// The handle of the image a shader writes stands in a uniform block of the game's, no nvnCommandBufferBindImage.
NXTEST(an_image_by_a_handle_in_a_uniform_block) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "image_by_handle.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    std::unique_ptr<Tex> img[2];
    for (int i = 0; i < 2; ++i) {
        img[i] = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH, NVN_TEXTURE_FLAGS_IMAGE, 1, false);
        api.nvnTexturePoolRegisterImage(s.app.tex_pool.get(), 300 + i, img[i]->obj.get(), nullptr);
    }
    s.begin();
    api.nvnCommandBufferBindProgram(s.c, s.prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    for (int i = 0; i < 2; ++i) {                 // green into the first, red into the second: only the block changes between the draws
        struct { float color[4]; uint64_t pad[2], image, rest[27]; } block{};
        block.color[i ? 0 : 1] = 1, block.color[3] = 1;
        block.image = api.nvnDeviceGetImageHandle(s.app.device.get(), 300 + i);
        const App::Buf u = s.app.make_buffer(256);
        std::memcpy(u.ptr, &block, sizeof block);
        api.nvnCommandBufferBindUniformBuffer(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, u.address, 256);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    }
    CHECK_EQ(count_other(s.read(img[0]->obj.get()), 0xff00ff00u), size_t{0});
    s.begin();
    CHECK_EQ(count_other(s.read(img[1]->obj.get()), 0xff0000ffu), size_t{0});
    s.check_valid();
}

// The driver has no memory for a pipeline: the draw is missing, and comes back some frames later.
NXTEST(a_pipeline_without_memory_is_tried_again) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const auto draw = [&] {
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        s.color(0, 1, 0, 1);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        return count_other(s.read(t->obj.get()), 0xff00ff00u) == 0;
    };
    nxrt::gfx::fault_arm(nxrt::gfx::Fault::PipelineMemory, 1, 1000);
    CHECK(!draw());
    nxrt::gfx::fault_disarm_all();
    CHECK(!draw());                              // not at every draw: a failed attempt takes time
    nxrt::nvn::be::gpu::counters().presents.fetch_add(60);
    CHECK(draw());
    nxrt::gfx::fault_arm(nxrt::gfx::Fault::PipelineMemory, 1, 2);     // twice, then there is room again: nothing is missing
    auto other = s.app.make_program({synth("screen.vert"), synth("two_colors.frag")});
    s.prog = std::move(other);
    CHECK(draw());
    nxrt::gfx::fault_disarm_all();
    s.check_valid();
}

// Two draws of one feedback section with different pipelines: the second one's vertices stand behind the first one's.
NXTEST(transform_feedback_goes_on_with_another_pipeline) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("attr.vert", "varying.frag"));
    if (!s.app.dev->features().transform_feedback) { nxtest::skip("no transform feedback on this GPU"); return; }
    auto& api = s.app.api;
    std::vector<float> v;                        // position, then a colour with the number of the vertex in it
    constexpr int kDraws = 8;
    for (int k = 0; k < 3 * kDraws; ++k) v.insert(v.end(), {k % 3 == 1 ? 3.f : -1.f, k % 3 == 2 ? 3.f : -1.f, static_cast<float>(k), 0.f, 0.f, 1.f});
    const App::Buf vb = s.app.make_buffer(v.size() * 4, v.data());
    const std::vector<float> zero(1024, 0.0f);
    const App::Buf out = s.app.make_buffer(4096, zero.data()), control = s.app.make_buffer(256);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    s.begin();
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    NVNvertexAttribState a[2];
    for (int i = 0; i < 2; ++i) {
        api.nvnVertexAttribStateSetDefaults(&a[i]);
        api.nvnVertexAttribStateSetFormat(&a[i], i ? NVN_FORMAT_RGBA32F : NVN_FORMAT_RG32F, i ? 8 : 0);
    }
    NVNvertexStreamState st;
    api.nvnVertexStreamStateSetDefaults(&st);
    api.nvnVertexStreamStateSetStride(&st, 24);
    api.nvnCommandBufferBindVertexAttribState(s.c, 2, a);
    api.nvnCommandBufferBindVertexStreamState(s.c, 1, &st);
    api.nvnCommandBufferBindVertexBuffer(s.c, 0, vb.address, vb.size);
    api.nvnCommandBufferBindTransformFeedbackBuffer(s.c, 0, out.address, out.size);
    api.nvnCommandBufferBeginTransformFeedback(s.c, control.address);
    for (int k = 0; k < kDraws; ++k) {
        api.nvnCommandBufferSetDepthClamp(s.c, k & 1);       // part of the pipeline
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 3 * k, 3);
    }
    api.nvnCommandBufferEndTransformFeedback(s.c, control.address);
    s.read(t->obj.get());
    const float* f = reinterpret_cast<const float*>(out.ptr);
    size_t wrong = 0;
    for (int k = 0; k < 3 * kDraws; ++k) wrong += f[k * 4] != static_cast<float>(k) || f[k * 4 + 3] != 1.f;      // the one output, a vec4
    CHECK_EQ(wrong, size_t{0});
    s.check_valid();
}

// A flat input has the value of the primitive's last vertex, a polygon's that of its first; a Switch 2 game can choose the first for all.
NXTEST(flat_inputs_come_from_the_last_vertex) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("flat.vert", "flat.frag"));
    if (!s.app.dev->features().provoking_vertex_last) { nxtest::skip("no choice of the provoking vertex on this GPU"); return; }
    auto& api = s.app.api;
    nxrt::nvn::abi::Caller<void(NVNcommandBuffer*, int)> mode(nxrt::nvn::proc_address("nvnCommandBufferSetProvokingVertexMode"));
    const float around[5][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}, {-1, 0}}, zigzag[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    const uint32_t colors[5] = {0xff000001u, 0xff000002u, 0xff000003u, 0xff000004u, 0xff000005u};
    const App::Buf pa = s.app.make_buffer(sizeof around, around), pz = s.app.make_buffer(sizeof zigzag, zigzag), c = s.app.make_buffer(sizeof colors, colors);
    struct Case { const char* what; NVNdrawPrimitive prim; int count; bool strip; int x, y; uint32_t last, first; };      // the pixel looked at, y from the row of vertex 0
    const Case cases[] = {
        {"triangle", NVN_DRAW_PRIMITIVE_TRIANGLES, 3, false, kW - 2, kH / 4, 3, 1},
        {"strip, first", NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 4, true, 1, 1, 3, 1},
        {"strip, second", NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 4, true, kW - 2, kH - 2, 4, 2},
        {"fan", NVN_DRAW_PRIMITIVE_TRIANGLE_FAN, 4, false, 1, kH / 2, 4, 2 + 1},
        {"quad", NVN_DRAW_PRIMITIVE_QUADS, 4, false, 1, kH / 2, 4, 1},
        {"quad, other half", NVN_DRAW_PRIMITIVE_QUADS, 4, false, kW - 2, kH / 2, 4, 1},
        {"quad, near corner 2", NVN_DRAW_PRIMITIVE_QUADS, 4, false, kW - 2, 1, 4, 1},
        {"quad strip", NVN_DRAW_PRIMITIVE_QUAD_STRIP, 4, true, 1, 1, 4, 1},
        {"quad strip, other half", NVN_DRAW_PRIMITIVE_QUAD_STRIP, 4, true, kW - 2, kH - 2, 4, 1},
        {"quad strip, near corner 2", NVN_DRAW_PRIMITIVE_QUAD_STRIP, 4, true, kW - 2, 1, 4, 1},
        {"quad strip, near corner 3", NVN_DRAW_PRIMITIVE_QUAD_STRIP, 4, true, 1, kH - 2, 4, 1},
        {"polygon", NVN_DRAW_PRIMITIVE_POLYGON, 5, false, 1, kH - 3, 1, 1},
    };
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    for (const bool first : {false, true}) {
        if (first && !s.app.dev->features().provoking_vertex_per_pipeline) break;
        for (const Case& k : cases) {
            s.begin();
            set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
            api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
            NVNpolygonState ps;
            api.nvnPolygonStateSetDefaults(&ps);
            api.nvnPolygonStateSetCullFace(&ps, NVN_FACE_NONE);
            api.nvnCommandBufferBindPolygonState(s.c, &ps);
            NVNvertexAttribState a[2];
            NVNvertexStreamState st[2];
            for (int i = 0; i < 2; ++i) {
                api.nvnVertexAttribStateSetDefaults(&a[i]);
                api.nvnVertexAttribStateSetFormat(&a[i], i ? NVN_FORMAT_RGBA8 : NVN_FORMAT_RG32F, 0);
                api.nvnVertexAttribStateSetStreamIndex(&a[i], i);
                api.nvnVertexStreamStateSetDefaults(&st[i]);
                api.nvnVertexStreamStateSetStride(&st[i], i ? 4 : 8);
            }
            api.nvnCommandBufferBindVertexAttribState(s.c, 2, a);
            api.nvnCommandBufferBindVertexStreamState(s.c, 2, st);
            const App::Buf& p = k.strip ? pz : pa;
            api.nvnCommandBufferBindVertexBuffer(s.c, 0, p.address, p.size);
            api.nvnCommandBufferBindVertexBuffer(s.c, 1, c.address, c.size);
            mode(s.c, first ? 0 : 1);
            api.nvnCommandBufferDrawArrays(s.c, k.prim, 0, k.count);
            mode(s.c, 1);
            const auto px = s.read(t->obj.get());
            const uint32_t want = first ? k.first : k.last, up = texel(px, k.x, k.y) & 0xff, down = texel(px, k.x, kH - 1 - k.y) & 0xff;
            CHECK_EQ(down, want);
            if (down != want) std::printf("    %s, %s vertex: %u (other way up %u)\n", k.what, first ? "first" : "last", down, up);
        }
    }
    s.check_valid();
}

// A sampler that uses no mips still shrinks with its minification filter.
NXTEST(shrinking_without_mips_takes_the_min_filter) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "shrink.frag"));
    auto& api = s.app.api;
    auto tex = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW * 2, kH * 2);
    std::vector<uint32_t> stripes(static_cast<size_t>(kW) * 2 * kH * 2);
    for (size_t i = 0; i < stripes.size(); ++i) stripes[i] = i & 1 ? 0xffffffffu : 0xff000000u;
    const NVNcopyRegion all{0, 0, 0, kW * 2, kH * 2, 1};
    api.nvnTextureWriteTexels(tex->obj.get(), nullptr, &all, stripes.data());
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    for (const bool smooth : {true, false}) {
        const int smp = s.app.make_sampler([&](NVNsamplerBuilder& b) {
            api.nvnSamplerBuilderSetMinMagFilter(&b, smooth ? NVN_MIN_FILTER_LINEAR : NVN_MIN_FILTER_NEAREST, smooth ? NVN_MAG_FILTER_NEAREST : NVN_MAG_FILTER_LINEAR);
        });
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(tex->id, smp));
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        const uint32_t got = texel(s.read(t->obj.get()), 5, 5) & 0xff;
        std::printf("    min filter %s: %u\n", smooth ? "linear" : "nearest", got);
        CHECK((got > 100 && got < 156) == smooth);
    }
    s.check_valid();
}

// Counter-clockwise as the game sees it (y up) is the front of a CCW polygon state, whichever corner the window origin is in.
NXTEST(front_faces_with_both_window_origins) {
    NEED_SYNTH();
    for (const bool upper_left : {true, false}) {
        AppOpts o;
        o.upper_left = upper_left;
        Scene s;
        REQUIRE(s.init("screen.vert", "flat_color.frag", o));
        auto& api = s.app.api;
        auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
        // screen.vert goes (-1,-1), (3,-1), (-1,3): counter-clockwise with y up
        for (const auto& [front, cull, drawn] : {std::tuple{NVN_FRONT_FACE_CCW, NVN_FACE_BACK, true}, std::tuple{NVN_FRONT_FACE_CCW, NVN_FACE_FRONT, false},
                                                 std::tuple{NVN_FRONT_FACE_CW, NVN_FACE_BACK, false}, std::tuple{NVN_FRONT_FACE_CW, NVN_FACE_FRONT, true}}) {
            s.begin();
            set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
            api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
            NVNpolygonState ps;
            api.nvnPolygonStateSetDefaults(&ps);
            api.nvnPolygonStateSetFrontFace(&ps, front);
            api.nvnPolygonStateSetCullFace(&ps, cull);
            api.nvnCommandBufferBindPolygonState(s.c, &ps);
            s.color(1, 1, 1, 1);
            api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            CHECK_EQ(count_other(s.read(t->obj.get()), drawn ? 0xffffffffu : 0u), size_t(0));
        }
        s.check_valid();
    }
}

// The colour outside a texture comes out as the sampler has it, whatever the texture's swizzle.
NXTEST(border_colours_are_not_swizzled) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "shrink.frag"));
    if (!s.app.dev->features().custom_border_color) { nxtest::skip("no custom border colours on this GPU"); return; }
    auto& api = s.app.api;
    auto tex = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    REQUIRE(tex != nullptr);
    NVNtextureView v;
    api.nvnTextureViewSetDefaults(&v);
    api.nvnTextureViewSetSwizzle(&v, NVN_TEXTURE_SWIZZLE_B, NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_G, NVN_TEXTURE_SWIZZLE_A);
    api.nvnTexturePoolRegisterTexture(s.app.tex_pool.get(), tex->id, tex->obj.get(), &v);
    const std::vector<uint32_t> fill(static_cast<size_t>(kW) * kH, 0xff030201u);
    const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
    api.nvnTextureWriteTexels(tex->obj.get(), nullptr, &all, fill.data());
    const int smp = s.app.make_sampler([&](NVNsamplerBuilder& b) {
        const float color[4] = {1.0f, 0.0f, 0.2f, 0.4f};
        api.nvnSamplerBuilderSetMinMagFilter(&b, NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST);
        api.nvnSamplerBuilderSetWrapMode(&b, NVN_WRAP_MODE_CLAMP_TO_BORDER, NVN_WRAP_MODE_CLAMP_TO_BORDER, NVN_WRAP_MODE_CLAMP_TO_BORDER);
        api.nvnSamplerBuilderSetBorderColor(&b, color);
    });
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    s.begin();
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(tex->id, smp));
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    const auto px = s.read(t->obj.get());
    CHECK_EQ(texel(px, 2, 2), 0xff020103u);                 // inside: swizzled
    CHECK_EQ(texel(px, kW - 2, kH - 2), 0x663300ffu);       // outside: 1, 0, 0.2, 0.4
    s.check_valid();
}

// One image in both colour slots, one of them masked: the other one's colour arrives, also when the masks change places, and a clear is not masked.
NXTEST(one_image_in_two_colour_slots) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "two_colors.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const auto mask = [&](int off) {
        NVNchannelMaskState m;
        api.nvnChannelMaskStateSetDefaults(&m);
        api.nvnChannelMaskStateSetChannelMask(&m, off, 0, 0, 0, 0);
        api.nvnCommandBufferBindChannelMaskState(s.c, &m);
    };
    NVNtexture* both[2] = {t->obj.get(), t->obj.get()};
    for (int step = 0; step < 3; ++step) {
        s.begin();
        api.nvnCommandBufferSetRenderTargets(s.c, 2, both, nullptr, nullptr, nullptr);
        api.nvnCommandBufferSetViewport(s.c, 0, 0, kW, kH);
        api.nvnCommandBufferSetScissor(s.c, 0, 0, kW, kH);
        s.color(1, 0, 0, 1);
        mask(0);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);            // green, from the second output
        if (step == 1) {
            mask(1);
            api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);        // red, from the first
        }
        const float blue[4] = {0, 0, 1, 1};
        if (step == 2) api.nvnCommandBufferClearColor(s.c, 0, blue, NVN_CLEAR_COLOR_MASK_RGBA);
        const uint32_t want[3] = {0xff00ff00u, 0xff0000ffu, 0xffff0000u};
        CHECK_EQ(count_other(s.read(t->obj.get()), want[step]), size_t{0});
    }
    s.check_valid();
}

// Depth bounds outside 0..1 let everything pass.
NXTEST(depth_bounds_outside_the_range) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    auto d = s.app.make_texture_2d(NVN_FORMAT_DEPTH32F, kW, kH);
    s.begin();
    set_target(s.app, s.c, t->obj.get(), d->obj.get(), kW, kH);
    api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
    api.nvnCommandBufferClearDepthStencil(s.c, 1.0f, 1, 0, 0);
    api.nvnCommandBufferSetDepthBounds(s.c, 1, -1.0f, 2.0f);
    s.color(0, 1, 0, 1);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    api.nvnCommandBufferSetDepthBounds(s.c, 0, 0.0f, 1.0f);
    CHECK_EQ(count_other(s.read(t->obj.get()), 0xff00ff00u), size_t{0});
    s.check_valid();
}

// An image is drawn in its own format and sampled through the others it may be viewed in: every such view is in the list the image was made with.
NXTEST(views_of_other_formats_are_in_the_list) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "texture.frag"));
    auto& api = s.app.api;
    auto to = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    static const NVNformat formats[][2] = {{NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA8}, {NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA8_SRGB}, {NVN_FORMAT_RGBA8_SRGB, NVN_FORMAT_RGBA8},
                                           {NVN_FORMAT_R32F, NVN_FORMAT_R32F}, {NVN_FORMAT_RG32F, NVN_FORMAT_RG32F}, {NVN_FORMAT_R32UI, NVN_FORMAT_R32F}};
    const int smp = s.app.make_sampler([](NVNsamplerBuilder&) {});
    int id = 300;
    for (const auto& f : formats) {
        const bool ints = f[0] == NVN_FORMAT_R32UI;
        auto from = s.app.make_texture_2d(f[0], kW, kH);
        NVNtextureView v;
        api.nvnTextureViewSetDefaults(&v);
        api.nvnTextureViewSetFormat(&v, f[1]);
        api.nvnTexturePoolRegisterTexture(s.app.tex_pool.get(), ++id, from->obj.get(), &v);
        s.begin();
        const float yellow[4] = {1, 1, 0, 1};
        const uint32_t one[4] = {0x3f800000u, 0, 0, 0};
        set_target(s.app, s.c, from->obj.get(), nullptr, kW, kH);
        if (ints) api.nvnCommandBufferClearColorui(s.c, 0, one, NVN_CLEAR_COLOR_MASK_RGBA);
        else api.nvnCommandBufferClearColor(s.c, 0, yellow, NVN_CLEAR_COLOR_MASK_RGBA);
        api.nvnCommandBufferBarrier(s.c, NVN_BARRIER_ORDER_FRAGMENTS_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
        set_target(s.app, s.c, to->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0,
                                        s.app.texture_handle(id, smp));
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        const auto px = s.read(to->obj.get());
        const bool red = ints || f[0] == NVN_FORMAT_R32F;
        CHECK_EQ(count_other(px, red ? 0xff0000ffu : 0xff00ffffu), size_t{0});
    }
    s.check_valid();
}

// The samples-passed counter goes on after a report, across submissions too, until it is reset; and it runs before the first reset.
NXTEST(sample_count_goes_on_after_a_report) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const App::Buf rep = s.app.make_buffer(16 * 16);
    std::memset(rep.ptr, 0xee, rep.size);
    constexpr uint64_t kAll = kW * kH;
    int n = 0;
    const auto begin = [&] {
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        s.color(1, 1, 1, 1);
    };
    const auto draw = [&] { api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3); };
    const auto report = [&] { api.nvnCommandBufferReportCounter(s.c, NVN_COUNTER_TYPE_SAMPLES_PASSED, rep.address + 16ull * n++); };
    const auto reset = [&] { api.nvnCommandBufferResetCounter(s.c, NVN_COUNTER_TYPE_SAMPLES_PASSED); };
    const auto value = [&](int i) {
        uint64_t v;
        std::memcpy(&v, rep.ptr + 16 * i, 8);
        return v;
    };
    begin();
    reset(); draw(); report();                            // 0: the usual pair
    draw(); report();                                     // 1: goes on
    report();                                             // 2: nothing drawn since
    draw(); draw(); report();                             // 3
    reset(); report();                                    // 4: from zero
    draw(); report();                                     // 5
    draw();
    s.read(t->obj.get());
    begin();
    draw(); report();                                     // 6: with the draw of the submission before
    reset(); draw();
    s.read(t->obj.get());
    begin();
    report();                                             // 7: the reset and the draw were in the one before
    s.read(t->obj.get());
    const uint64_t want[8] = {1, 2, 2, 4, 0, 1, 3, 1};
    for (int i = 0; i < 8; ++i) CHECK_EQ(value(i), want[i] * kAll);
    s.check_valid();
}

// A game that never resets the counter and compares two reports around a draw.
NXTEST(sample_count_without_any_reset) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const App::Buf rep = s.app.make_buffer(32);
    for (int frame = 0; frame < 70; ++frame) {            // more submissions than one sum takes queries
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        s.color(1, 1, 1, 1);
        if (frame == 0 || frame == 69) api.nvnCommandBufferReportCounter(s.c, NVN_COUNTER_TYPE_SAMPLES_PASSED, rep.address + (frame ? 16 : 0));
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        s.read(t->obj.get());
    }
    uint64_t v[4];
    std::memcpy(v, rep.ptr, sizeof v);
    CHECK_EQ(v[2] - v[0], uint64_t{69} * kW * kH);
    s.check_valid();
}

// Clears are never counted, also those that have to be draws here.
NXTEST(masked_clears_are_not_counted) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH), d = s.app.make_texture_2d(NVN_FORMAT_DEPTH24_STENCIL8, kW, kH);
    const App::Buf rep = s.app.make_buffer(64);
    std::memset(rep.ptr, 0xee, rep.size);
    const float red[4] = {1, 0, 0, 0};
    const auto clears = [&] {
        api.nvnCommandBufferClearColor(s.c, 0, red, 0x1);
        api.nvnCommandBufferClearDepthStencil(s.c, 1.0f, 1, 5, 0x0f);
    };
    s.begin();
    set_target(s.app, s.c, t->obj.get(), d->obj.get(), kW, kH);
    api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
    api.nvnCommandBufferClearDepthStencil(s.c, 1.0f, 1, 0, 0xffff);        // more bits than the plane has: all of it
    s.color(0, 1, 0, 1);
    api.nvnCommandBufferResetCounter(s.c, NVN_COUNTER_TYPE_SAMPLES_PASSED);
    clears();
    api.nvnCommandBufferReportCounter(s.c, NVN_COUNTER_TYPE_SAMPLES_PASSED, rep.address);
    api.nvnCommandBufferResetCounter(s.c, NVN_COUNTER_TYPE_SAMPLES_PASSED);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    clears();
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    clears();
    api.nvnCommandBufferReportCounter(s.c, NVN_COUNTER_TYPE_SAMPLES_PASSED, rep.address + 16);
    CHECK_EQ(count_other(s.read(t->obj.get()), 0xff00ffffu), size_t{0});
    uint64_t v[4];
    std::memcpy(v, rep.ptr, sizeof v);
    CHECK_EQ(v[0], 0ull);
    CHECK_EQ(v[2], 2ull * kW * kH);
    s.check_valid();
}

// Restart markers: any number can be one, in every primitive and index size. One draw with a marker gives the picture of its pieces drawn apart.
NXTEST(restart_markers_of_every_kind) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("attr.vert", "varying.frag"));
    auto& api = s.app.api;
    const float at[8][2] = {{-0.9f, -0.9f}, {-0.1f, -0.9f}, {-0.1f, 0.3f}, {-0.9f, 0.3f}, {0.1f, -0.3f}, {0.9f, -0.3f}, {0.9f, 0.9f}, {0.1f, 0.9f}};
    uint32_t colors[8];
    for (uint32_t i = 0; i < 8; ++i) colors[i] = 0xff000040u | i * 0x1800u;
    const App::Buf pos = s.app.make_buffer(sizeof at, at), col = s.app.make_buffer(sizeof colors, colors);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    constexpr uint32_t R = 0xabcdef01u;                  // stands for the marker
    using List = std::vector<uint32_t>;
    struct Shape { const char* what; NVNdrawPrimitive prim; List with; std::vector<List> pieces; bool list; };
    const Shape shapes[] = {
        {"strip", NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, {0, 1, 3, 2, R, 4, 5, 7}, {{0, 1, 3, 2}, {4, 5, 7}}, false},
        {"fan", NVN_DRAW_PRIMITIVE_TRIANGLE_FAN, {0, 1, 2, 3, R, R, 4, 5, 6}, {{0, 1, 2, 3}, {4, 5, 6}}, false},
        {"line loop", NVN_DRAW_PRIMITIVE_LINE_LOOP, {0, 1, 2, 3, R, 4, 5, 6, 7, R}, {{0, 1, 2, 3}, {4, 5, 6, 7}}, false},
        {"quads", NVN_DRAW_PRIMITIVE_QUADS, {0, 1, R, 4, 5, 6, 7}, {{4, 5, 6, 7}}, true},
        {"quad strip", NVN_DRAW_PRIMITIVE_QUAD_STRIP, {0, 1, 3, 2, R, 4, 5, 7, 6}, {{0, 1, 3, 2}, {4, 5, 7, 6}}, true},
        {"polygon", NVN_DRAW_PRIMITIVE_POLYGON, {0, 1, 2, 3, R, 4, 5, 6, 7}, {{0, 1, 2, 3}, {4, 5, 6, 7}}, true},
        {"triangles", NVN_DRAW_PRIMITIVE_TRIANGLES, {0, 1, R, 4, 5, 6}, {{4, 5, 6}}, true},
    };
    struct Kind { NVNindexType type; int bytes; uint32_t marker; };
    const Kind kinds[] = {{NVN_INDEX_TYPE_UNSIGNED_BYTE, 1, 0xff}, {NVN_INDEX_TYPE_UNSIGNED_BYTE, 1, 0x40}, {NVN_INDEX_TYPE_UNSIGNED_SHORT, 2, 0xffff},
                          {NVN_INDEX_TYPE_UNSIGNED_SHORT, 2, 0x1234}, {NVN_INDEX_TYPE_UNSIGNED_INT, 4, 0xffffffffu}, {NVN_INDEX_TYPE_UNSIGNED_INT, 4, 0x12345}};
    const auto picture = [&](NVNdrawPrimitive prim, const std::vector<List>& lists, const Kind& k, bool restart, bool indirect) {
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        NVNpolygonState ps;
        api.nvnPolygonStateSetDefaults(&ps);
        api.nvnPolygonStateSetCullFace(&ps, NVN_FACE_NONE);
        api.nvnCommandBufferBindPolygonState(s.c, &ps);
        NVNvertexAttribState a[2];
        NVNvertexStreamState st[2];
        for (int i = 0; i < 2; ++i) {
            api.nvnVertexAttribStateSetDefaults(&a[i]);
            api.nvnVertexAttribStateSetFormat(&a[i], i ? NVN_FORMAT_RGBA8 : NVN_FORMAT_RG32F, 0);
            api.nvnVertexAttribStateSetStreamIndex(&a[i], i);
            api.nvnVertexStreamStateSetDefaults(&st[i]);
            api.nvnVertexStreamStateSetStride(&st[i], i ? 4 : 8);
        }
        api.nvnCommandBufferBindVertexAttribState(s.c, 2, a);
        api.nvnCommandBufferBindVertexStreamState(s.c, 2, st);
        api.nvnCommandBufferBindVertexBuffer(s.c, 0, pos.address, pos.size);
        api.nvnCommandBufferBindVertexBuffer(s.c, 1, col.address, col.size);
        api.nvnCommandBufferSetPrimitiveRestart(s.c, restart, static_cast<int>(k.marker));
        for (const List& l : lists) {
            const App::Buf idx = s.app.make_buffer(64), args = s.app.make_buffer(32);
            for (size_t i = 0; i < l.size(); ++i) {
                const uint32_t v = l[i] == R ? k.marker : l[i];
                std::memcpy(idx.ptr + i * k.bytes, &v, k.bytes);         // little endian
            }
            const uint32_t w[5] = {static_cast<uint32_t>(l.size()), 1, 0, 0, 0};
            std::memcpy(args.ptr, w, sizeof w);
            if (indirect) api.nvnCommandBufferDrawElementsIndirect(s.c, prim, k.type, idx.address, args.address);
            else api.nvnCommandBufferDrawElements(s.c, prim, k.type, static_cast<int>(l.size()), idx.address);
        }
        api.nvnCommandBufferSetPrimitiveRestart(s.c, false, 0);
        return s.read(t->obj.get());
    };
    for (const Shape& sh : shapes)
        for (const Kind& k : kinds) {
            const auto want = picture(sh.prim, sh.pieces, kinds[4], false, false);
            CHECK(std::any_of(want.begin(), want.end(), [](uint8_t b) { return b != 0; }));
            for (const bool indirect : {false, true}) {
                const bool native = k.marker == 0xffffffffu >> (32 - 8 * k.bytes);
                if (sh.prim == NVN_DRAW_PRIMITIVE_TRIANGLES && native && !s.app.dev->features().topology_list_restart) continue;
                const bool same = picture(sh.prim, {sh.with}, k, true, indirect) == want;
                CHECK(same);
                if (!same) std::printf("    %s, %d-byte indices, marker %x%s\n", sh.what, k.bytes, k.marker, indirect ? ", indirect" : "");
            }
        }
    s.check_valid();
}

// A point where four pixels meet is in the one right of and below it.
NXTEST(points_on_pixel_borders) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("point.vert", "varying.frag"));
    auto& api = s.app.api;
    const float at[2] = {4 / (kW / 2.0f) - 1, 1 - 4 / (kH / 2.0f)};
    const uint32_t color = 0xff4080c0u;
    const App::Buf pos = s.app.make_buffer(sizeof at, at), col = s.app.make_buffer(sizeof color, &color);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    s.begin();
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
    NVNvertexAttribState a[2];
    NVNvertexStreamState st[2];
    for (int i = 0; i < 2; ++i) {
        api.nvnVertexAttribStateSetDefaults(&a[i]);
        api.nvnVertexAttribStateSetFormat(&a[i], i ? NVN_FORMAT_RGBA8 : NVN_FORMAT_RG32F, 0);
        api.nvnVertexAttribStateSetStreamIndex(&a[i], i);
        api.nvnVertexStreamStateSetDefaults(&st[i]);
        api.nvnVertexStreamStateSetStride(&st[i], i ? 4 : 8);
    }
    api.nvnCommandBufferBindVertexAttribState(s.c, 2, a);
    api.nvnCommandBufferBindVertexStreamState(s.c, 2, st);
    api.nvnCommandBufferBindVertexBuffer(s.c, 0, pos.address, pos.size);
    api.nvnCommandBufferBindVertexBuffer(s.c, 1, col.address, col.size);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_POINTS, 0, 1);
    const auto px = s.read(t->obj.get());
    int n = 0;
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x)
            if (texel(px, x, y)) {
                ++n;
                CHECK(x == 4 && y == 4);
                if (x != 4 || y != 4) std::printf("    a point in %d, %d\n", x, y);
            }
    CHECK_EQ(n, 1);
    s.check_valid();
}

// A picture that only gets more and more blended into it: a draw left out of it would be missing for good.
NXTEST(pictures_that_add_up_are_known) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    nxrt::nvn::be::Texture* tex = nxrt::nvn::be::host_of<nxrt::nvn::be::Texture>(t->obj.get());
    const auto frame = [&](bool clear, bool blend) {
        nxrt::nvn::be::gpu::counters().presents.fetch_add(1);
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        if (clear) api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        NVNcolorState cs;
        api.nvnColorStateSetDefaults(&cs);
        api.nvnColorStateSetBlendEnable(&cs, 0, blend);
        api.nvnCommandBufferBindColorState(s.c, &cs);
        s.color(1, 1, 1, 1);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        s.app.end_and_submit(*s.cb);
        s.app.finish();
        return nxrt::nvn::be::gpu::tex_kept_adding(tex);
    };
    for (int i = 0; i < 12; ++i) CHECK(!frame(true, true));
    bool kept = false;
    for (int i = 0; i < 12; ++i) kept = frame(false, true);
    CHECK(kept);
    CHECK(!frame(false, false));
    s.check_valid();
}

// ReadTexels gives what the card drew, and not over what the game wrote into the storage since (without a flush, or after one).
NXTEST(read_texels_after_a_write_to_the_storage) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "texture.frag"));
    auto& api = s.app.api;
    auto src = s.app.make_texture_2d(NVN_FORMAT_RGBA8, 16, 16), t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const int smp = s.app.make_sampler([&](NVNsamplerBuilder& b) { api.nvnSamplerBuilderSetMinMagFilter(&b, NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST); });
    std::vector<uint32_t> px(16 * 16, 0xff112233u), back(16 * 16);
    const NVNcopyRegion all{0, 0, 0, 16, 16, 1};
    api.nvnTextureWriteTexels(src->obj.get(), nullptr, &all, px.data());
    s.begin();
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(src->id, smp));
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    CHECK_EQ(count_other(s.read(t->obj.get()), 0xff112233u), size_t{0});
    nxrt::nvn::be::Texture* tex = nxrt::nvn::be::host_of<nxrt::nvn::be::Texture>(src->obj.get());
    const uint32_t mine = 0xff998877u;
    std::memcpy(tex->mem, &mine, 4);                      // the first texel is the first word of the storage
    api.nvnTextureReadTexels(src->obj.get(), nullptr, &all, back.data());
    CHECK_EQ(back[0], mine);
    CHECK_EQ(back[1], 0xff112233u);
    s.check_valid();
}

// The console's driver rounds a uniform buffer's size up to 256 bytes, and a size of 0 unbinds the slot: shaders read zeros there.
NXTEST(uniform_buffer_sizes_are_the_drivers) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "block_tail.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const App::Buf u = s.app.make_buffer(4096);
    for (int i = 0; i < 1024; ++i) reinterpret_cast<float*>(u.ptr)[i] = 1.0f;
    const std::pair<size_t, uint32_t> cases[] = {{0xa0, 0xffff00ffu}, {0x100, 0xffff00ffu}, {0x101, 0xffffffffu}, {0, 0xff000000u}, {0x10, 0xffff00ffu}};
    for (const auto& [size, want] : cases) {
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferBindUniformBuffer(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, u.address, size);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        CHECK_EQ(count_other(s.read(t->obj.get()), want), size_t{0});
    }
    s.check_valid();
}

// Every compare function against a reference below, at and above the alpha the shader writes, with and without a colour target's depth.
NXTEST(alpha_test_discards_what_fails) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    const float alpha = 0.5f, refs[3] = {0.25f, 0.5f, 0.75f};
    const auto passes = [&](int func, float ref) {
        switch (func) {
            case NVN_ALPHA_FUNC_LESS: return alpha < ref;
            case NVN_ALPHA_FUNC_EQUAL: return alpha == ref;
            case NVN_ALPHA_FUNC_LEQUAL: return alpha <= ref;
            case NVN_ALPHA_FUNC_GREATER: return alpha > ref;
            case NVN_ALPHA_FUNC_NOTEQUAL: return alpha != ref;
            case NVN_ALPHA_FUNC_GEQUAL: return alpha >= ref;
            case NVN_ALPHA_FUNC_ALWAYS: return true;
            default: return false;
        }
    };
    // Eight functions side by side; the reference changes between draws that share everything else.
    constexpr int kCell = kW / 8;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    for (const bool reuse : {false, true}) {          // the second round takes the pipelines of the first
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        s.color(1, 0, 0, alpha);
        for (int func = 1; func <= 8; ++func) {
            NVNcolorState cs;
            api.nvnColorStateSetDefaults(&cs);
            api.nvnColorStateSetAlphaTest(&cs, static_cast<NVNalphaFunc>(func));
            api.nvnCommandBufferBindColorState(s.c, &cs);
            for (int r = 0; r < 3; ++r) {
                api.nvnCommandBufferSetAlphaRef(s.c, refs[r]);
                api.nvnCommandBufferSetScissor(s.c, (func - 1) * kCell, r * 5, kCell, 5);
                api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            }
        }
        const auto px = s.read(t->obj.get());
        int wrong = 0;
        for (int func = 1; func <= 8; ++func)
            for (int r = 0; r < 3; ++r) {
                const bool drawn = texel(px, (func - 1) * kCell + 1, r * 5 + 2) != 0;
                if (drawn != passes(func, refs[r]) && ++wrong < 9) std::printf("    round %d: function %d, reference %.2f: %s\n", reuse ? 2 : 1, func, refs[r], drawn ? "drawn" : "discarded");
            }
        CHECK_EQ(wrong, 0);
    }
    s.check_valid();
}

// A depth outside the viewport's range: with the depth clamp off the console clamps it to 0..1, with it on to the viewport's range.
NXTEST(depth_outside_the_range) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "frag_depth.frag"));
    if (!s.app.dev->features().depth_clamp_zero_one) { nxtest::skip("no VK_KHR_depth_clamp_zero_one on this GPU"); return; }
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_DEPTH32F, kW, kH);
    REQUIRE(t != nullptr);
    struct { bool clamp; float n, f, depth, want; } cases[] = {
        {false, 0.0f, 1.0f, 2.0f, 1.0f},     {false, 0.0f, 1.0f, -1.0f, 0.0f},    {false, 0.25f, 0.75f, 0.875f, 0.875f},
        {false, 0.25f, 0.75f, 0.5f, 0.5f},   {true, 0.25f, 0.75f, 0.875f, 0.75f}, {true, 0.25f, 0.75f, 0.125f, 0.25f},
        {true, 0.25f, 0.75f, 0.5f, 0.5f},    {false, -1.0f, 1.0f, 2.0f, 1.0f},    {false, -1.0f, 1.0f, -0.5f, 0.0f},
        {true, -1.0f, 2.0f, 1.5f, 1.0f},     {true, -1.0f, 2.0f, -0.5f, 0.0f},    {true, 0.5f, 2.0f, 0.25f, 0.5f},
        {false, 0.0f, 1.0f, 2.0f, 1.0f},     {true, 0.25f, 0.75f, 0.875f, 0.75f},
    };
    for (const auto& k : cases) {
        if ((k.n < 0.0f || k.f > 1.0f) && !s.app.dev->features().depth_range_unrestricted) continue;
        s.begin();
        set_target(s.app, s.c, nullptr, t->obj.get(), kW, kH);
        api.nvnCommandBufferClearDepthStencil(s.c, 0.375f, 1, 0, 0);
        NVNdepthStencilState ds;
        api.nvnDepthStencilStateSetDefaults(&ds);
        api.nvnDepthStencilStateSetDepthTestEnable(&ds, 1);
        api.nvnDepthStencilStateSetDepthWriteEnable(&ds, 1);
        api.nvnDepthStencilStateSetDepthFunc(&ds, NVN_DEPTH_FUNC_ALWAYS);
        api.nvnCommandBufferBindDepthStencilState(s.c, &ds);
        api.nvnCommandBufferSetDepthRange(s.c, k.n, k.f);
        api.nvnCommandBufferSetDepthClamp(s.c, k.clamp);
        s.color(k.depth, 0, 0, 0);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        const auto px = s.read(t->obj.get());
        float got;
        std::memcpy(&got, &px[4 * (kW * 5 + 7)], 4);
        std::printf("    clamp %d range %g..%g: %g becomes %g\n", k.clamp, k.n, k.f, k.depth, got);
        CHECK_EQ(got, k.want);
    }
    s.check_valid();
}

// A sync fenced by a command buffer (or by one that buffer calls) can be waited for as soon as the submit returns, and the wait covers the work.
NXTEST(command_buffer_fences_are_armed_by_the_submit) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const App::Buf out = s.app.make_buffer(kW * kH * 4);
    NVNsync sync{};
    REQUIRE(api.nvnSyncInitialize(&sync, s.app.device.get()));
    int failed = 0, early = 0;
    for (int i = 0; i < 40; ++i) {
        std::memset(out.ptr, 0, out.size);
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        s.color(1, 1, 1, 1);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
        api.nvnCommandBufferCopyTextureToBuffer(s.c, t->obj.get(), nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
        api.nvnCommandBufferFenceSync(s.c, &sync, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
        if (i & 1) {
            const NVNcommandHandle inner = api.nvnCommandBufferEndRecording(s.c);
            auto outer = s.app.make_cmdbuf();
            api.nvnCommandBufferBeginRecording(outer->obj.get());
            api.nvnCommandBufferCallCommands(outer->obj.get(), 1, &inner);
            s.app.end_and_submit(*outer);
        } else {
            s.app.end_and_submit(*s.cb);
        }
        const NVNsyncWaitResult w = api.nvnSyncWait(&sync, 5000000000ull);
        failed += w != NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED && w != NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
        uint32_t px;
        std::memcpy(&px, out.ptr + out.size - 4, 4);
        early += px != 0xffffffffu;
        s.app.finish();
    }
    CHECK_EQ(failed, 0);
    CHECK_EQ(early, 0);
    api.nvnSyncFinalize(&sync);
    s.check_valid();
}

// A shadow pass has no colour target: the test cuts holes into the depth all the same.
NXTEST(alpha_test_without_a_colour_target) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_DEPTH32F, kW, kH);
    REQUIRE(t != nullptr);
    s.begin();
    set_target(s.app, s.c, nullptr, t->obj.get(), kW, kH);
    api.nvnCommandBufferClearDepthStencil(s.c, 1.0f, 1, 0, 0);
    NVNdepthStencilState ds;
    api.nvnDepthStencilStateSetDefaults(&ds);
    api.nvnDepthStencilStateSetDepthTestEnable(&ds, 1);
    api.nvnDepthStencilStateSetDepthWriteEnable(&ds, 1);
    api.nvnCommandBufferBindDepthStencilState(s.c, &ds);
    NVNcolorState cs;
    api.nvnColorStateSetDefaults(&cs);
    api.nvnColorStateSetAlphaTest(&cs, NVN_ALPHA_FUNC_GEQUAL);
    api.nvnCommandBufferBindColorState(s.c, &cs);
    api.nvnCommandBufferSetAlphaRef(s.c, 0.5f);
    s.color(0, 0, 0, 0.75f);
    api.nvnCommandBufferSetScissor(s.c, 0, 0, kW / 2, kH);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    s.color(0, 0, 0, 0.25f);
    api.nvnCommandBufferSetScissor(s.c, kW / 2, 0, kW / 2, kH);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    const auto px = s.read(t->obj.get());
    float kept, cut;
    std::memcpy(&kept, &px[4 * 2], 4);
    std::memcpy(&cut, &px[4 * (kW - 2)], 4);
    CHECK(kept < 1.0f);
    CHECK_EQ(cut, 1.0f);
    s.check_valid();
}

// ---- fixes of the 29 Dec 2026 comparison ------------------------------------------------------------------------------------------------------

namespace {
std::unique_ptr<Tex> make_multisampled(App& app, int samples) {
    auto ms = std::make_unique<Tex>();
    ms->obj = std::make_unique<NVNtexture>();
    std::memset(ms->obj.get(), 0, sizeof(NVNtexture));
    NVNtextureBuilder b;
    app.api.nvnTextureBuilderSetDevice(&b, app.device.get());
    app.api.nvnTextureBuilderSetDefaults(&b);
    app.api.nvnTextureBuilderSetFlags(&b, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    app.api.nvnTextureBuilderSetTarget(&b, NVN_TEXTURE_TARGET_2D_MULTISAMPLE);
    app.api.nvnTextureBuilderSetSize2D(&b, kW, kH);
    app.api.nvnTextureBuilderSetFormat(&b, NVN_FORMAT_RGBA8);
    app.api.nvnTextureBuilderSetSamples(&b, samples);
    ms->pool = app.pool_main.get();
    ms->offset = ms->pool->take(app.api.nvnTextureBuilderGetStorageSize(&b), std::max<size_t>(app.api.nvnTextureBuilderGetStorageAlignment(&b), 256));
    app.api.nvnTextureBuilderSetStorage(&b, ms->pool->obj.get(), static_cast<ptrdiff_t>(ms->offset));
    return app.api.nvnTextureInitialize(ms->obj.get(), &b) ? std::move(ms) : nullptr;
}
}  // namespace

// The console's driver never switches the vertex stage off: a program without one, or none, leaves the bound shader.
NXTEST(unbinding_the_vertex_stage_keeps_it) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    auto fs_only = s.app.make_program({synth("flat_color.frag")});
    REQUIRE(fs_only != nullptr);
    for (NVNprogram* other : {static_cast<NVNprogram*>(nullptr), fs_only.get()}) {
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        s.color(0, 1, 0, 1);
        api.nvnCommandBufferBindProgram(s.c, other, NVN_SHADER_STAGE_VERTEX_BIT);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        CHECK_EQ(count_other(s.read(t->obj.get()), 0xff00ff00u), size_t{0});
    }
    s.check_valid();
}

// What is drawn between Pause and Resume is on the screen and not in the feedback buffer, and the capture goes on where it stopped.
NXTEST(transform_feedback_pauses) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("attr.vert", "varying.frag"));
    if (!s.app.dev->features().transform_feedback) { nxtest::skip("no transform feedback on this GPU"); return; }
    auto& api = s.app.api;
    struct V { float x, y, r, g, b, a; };
    std::vector<V> v;
    for (int k = 0; k < 3; ++k)
        for (const auto& p : {std::make_pair(-1.f, -1.f), std::make_pair(3.f, -1.f), std::make_pair(-1.f, 3.f)})
            v.push_back({p.first, p.second, k == 0 ? 1.f : 0.f, k == 1 ? 1.f : 0.f, k == 2 ? 1.f : 0.f, 1.f});
    const App::Buf vb = s.app.make_buffer(v.size() * sizeof(V), v.data());
    for (const bool other_place : {false, true}) {       // Pause and Resume name the section's own control block, or another one
        const std::vector<float> zero(1024, 0.0f);
        const App::Buf out = s.app.make_buffer(4096, zero.data()), control = s.app.make_buffer(256);
        const uint64_t at = control.address + (other_place ? 64 : 0);
        auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        NVNvertexAttribState a[2];
        for (int i = 0; i < 2; ++i) {
            api.nvnVertexAttribStateSetDefaults(&a[i]);
            api.nvnVertexAttribStateSetFormat(&a[i], i ? NVN_FORMAT_RGBA32F : NVN_FORMAT_RG32F, i ? 8 : 0);
        }
        NVNvertexStreamState st;
        api.nvnVertexStreamStateSetDefaults(&st);
        api.nvnVertexStreamStateSetStride(&st, sizeof(V));
        api.nvnCommandBufferBindVertexAttribState(s.c, 2, a);
        api.nvnCommandBufferBindVertexStreamState(s.c, 1, &st);
        api.nvnCommandBufferBindVertexBuffer(s.c, 0, vb.address, vb.size);
        api.nvnCommandBufferBindTransformFeedbackBuffer(s.c, 0, out.address, out.size);
        api.nvnCommandBufferBeginTransformFeedback(s.c, control.address);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        api.nvnCommandBufferPauseTransformFeedback(s.c, at);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 3, 3);
        api.nvnCommandBufferResumeTransformFeedback(s.c, at);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 6, 3);
        api.nvnCommandBufferEndTransformFeedback(s.c, control.address);
        CHECK_EQ(count_other(s.read(t->obj.get()), 0xff00ff00u), size_t{0});      // only the middle one is on the screen
        int found[3] = {};
        for (size_t i = 0; i + 4 <= 1024; i += 4) {         // the one output, a vec4
            float f[4];
            std::memcpy(f, out.ptr + i * 4, sizeof f);
            for (int k = 0; k < 3; ++k) found[k] += f[3] == 1.f && f[0] == (k == 0 ? 1.f : 0.f) && f[1] == (k == 1 ? 1.f : 0.f) && f[2] == (k == 2 ? 1.f : 0.f);
        }
        CHECK_EQ(found[0], 3);
        CHECK_EQ(found[1], 0);
        CHECK_EQ(found[2], 3);
    }
    s.check_valid();
}

// SetSampleMask: only the named samples of a multisampled target are written.
NXTEST(sample_mask_limits_what_is_written) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto ms = make_multisampled(s.app, 4);
    REQUIRE(ms != nullptr);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    for (const auto& [mask, want] : {std::make_pair(0x5, 0x80), std::make_pair(0x1, 0x40), std::make_pair(~0, 0xff), std::make_pair(0, 0)}) {
        s.begin();
        set_target(s.app, s.c, ms->obj.get(), nullptr, kW, kH);
        NVNmultisampleState m;
        api.nvnMultisampleStateSetDefaults(&m);
        api.nvnMultisampleStateSetMultisampleEnable(&m, 1);
        api.nvnMultisampleStateSetSamples(&m, 4);
        api.nvnCommandBufferBindMultisampleState(s.c, &m);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        api.nvnCommandBufferSetSampleMask(s.c, mask);
        s.color(1, 1, 1, 1);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        api.nvnCommandBufferSetSampleMask(s.c, ~0);
        api.nvnCommandBufferDownsample(s.c, ms->obj.get(), t->obj.get());
        const int red = static_cast<int>(texel(s.read(t->obj.get()), kW / 2, kH / 2) & 0xff);
        CHECK_MSG(std::abs(red - want) <= 1, "mask " + std::to_string(mask) + ": " + std::to_string(red) + ", want " + std::to_string(want));
    }
    s.check_valid();
}

// Vulkan has no copy between a buffer and a multisampled image: left out, not sent on to the driver.
NXTEST(copies_of_multisampled_textures_are_checked) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto a = make_multisampled(s.app, 4), b = make_multisampled(s.app, 4);
    REQUIRE(a && b);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const App::Buf buf = s.app.make_buffer(kW * kH * 16);
    s.begin();
    set_target(s.app, s.c, a->obj.get(), nullptr, kW, kH);
    const float green[4] = {0, 1, 0, 1};
    api.nvnCommandBufferClearColor(s.c, 0, green, NVN_CLEAR_COLOR_MASK_RGBA);
    const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
    api.nvnCommandBufferCopyTextureToBuffer(s.c, a->obj.get(), nullptr, &all, buf.address, NVN_COPY_FLAGS_NONE);
    api.nvnCommandBufferCopyBufferToTexture(s.c, buf.address, b->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
    api.nvnCommandBufferCopyTextureToTexture(s.c, a->obj.get(), nullptr, &all, t->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
    api.nvnCommandBufferCopyTextureToTexture(s.c, a->obj.get(), nullptr, &all, b->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);      // this one is fine
    api.nvnCommandBufferDownsample(s.c, b->obj.get(), t->obj.get());
    CHECK_EQ(count_other(s.read(t->obj.get()), 0xff00ff00u), size_t{0});
    s.check_valid();
}

// gl_NumWorkGroups of a Switch 1 shader comes from the driver's constant buffer.
// A pixel shader that picks a storage buffer at run time; the pick, then only the buffer changes between draws.
NXTEST(a_draw_picks_its_storage_buffer_at_run_time) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "choose.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const float red[64] = {1, 0}, green[64] = {0, 1}, both[64] = {1, 1};
    const App::Buf a = s.app.make_buffer(256, red), b = s.app.make_buffer(256, green), c = s.app.make_buffer(256, both);
    float on[64] = {1};
    const App::Buf pick = s.app.make_buffer(256, on), none = s.app.make_buffer(256);
    std::memset(none.ptr, 0, none.size);
    for (const int step : {0, 1, 2}) {
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        const auto draw = [&](const App::Buf& p, const App::Buf& second, size_t size) {
            api.nvnCommandBufferBindUniformBuffer(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, p.address, 256);
            api.nvnCommandBufferBindStorageBuffer(s.c, NVN_SHADER_STAGE_FRAGMENT, 1, second.address, size);
            api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        };
        api.nvnCommandBufferBindStorageBuffer(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, a.address, 128);
        draw(none, b, 64);
        if (step > 0) draw(pick, b, 64);
        if (step > 1) draw(pick, c, 32);
        CHECK_EQ(count_other(s.read(t->obj.get()), step == 0 ? 0xff8000ffu : step == 1 ? 0xff40ff00u : 0xff20ffffu), size_t{0});
    }
    s.check_valid();
}

NXTEST(compute_shaders_see_their_work_group_counts) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto prog = s.app.make_program({synth("counts.comp")});
    REQUIRE(prog != nullptr);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const App::Buf out = s.app.make_buffer(256);
    std::memset(out.ptr, 0, out.size);
    s.begin();
    api.nvnCommandBufferBindProgram(s.c, prog.get(), NVN_SHADER_STAGE_COMPUTE_BIT);
    api.nvnCommandBufferBindStorageBuffer(s.c, NVN_SHADER_STAGE_COMPUTE, 0, out.address, 256);
    api.nvnCommandBufferDispatchCompute(s.c, 3, 4, 5);
    s.app.end_and_submit(*s.cb);
    s.app.finish();
    uint32_t n[3];
    std::memcpy(n, out.ptr, sizeof n);
    CHECK_EQ(n[0], 3u);
    CHECK_EQ(n[1], 4u);
    CHECK_EQ(n[2], 5u);
    s.check_valid();
}

// ... and the counts of a dispatch whose arguments the card holds.
NXTEST(compute_shaders_see_indirect_work_group_counts) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto prog = s.app.make_program({synth("counts.comp")});
    REQUIRE(prog != nullptr);
    const uint32_t groups[3] = {3, 4, 5};
    const App::Buf out = s.app.make_buffer(256), from = s.app.make_buffer(sizeof groups, groups), args = s.app.make_buffer(256);
    std::memset(out.ptr, 0, out.size);
    std::memset(args.ptr, 0, args.size);
    s.begin();
    api.nvnCommandBufferCopyBufferToBuffer(s.c, from.address, args.address, sizeof groups, NVN_COPY_FLAGS_NONE);
    api.nvnCommandBufferBarrier(s.c, NVN_BARRIER_ORDER_INDIRECT_DATA_BIT);
    api.nvnCommandBufferBindProgram(s.c, prog.get(), NVN_SHADER_STAGE_COMPUTE_BIT);
    api.nvnCommandBufferBindStorageBuffer(s.c, NVN_SHADER_STAGE_COMPUTE, 0, out.address, 256);
    api.nvnCommandBufferDispatchComputeIndirect(s.c, args.address);
    s.app.end_and_submit(*s.cb);
    s.app.finish();
    uint32_t n[3];
    std::memcpy(n, out.ptr, sizeof n);
    for (int i = 0; i < 3; ++i) CHECK_EQ(n[i], groups[i]);
    s.check_valid();
}

// A game frees an object without finalizing it and its heap uses the first word: what is there is no object of ours any more.
NXTEST(an_overwritten_object_names_nothing) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto p = s.app.make_program({synth("screen.vert"), synth("flat_color.frag")});
    REQUIRE(p != nullptr);
    alignas(16) unsigned char junk[256];
    NVNprogram copy;
    std::memcpy(&copy, p.get(), sizeof copy);
    void* link = junk;
    std::memset(junk, 0xdd, sizeof junk);
    std::memcpy(&copy, &link, sizeof link);
    s.app.api.nvnProgramFinalize(&copy);                 // released the foreign pointer before
    for (unsigned char c : junk) CHECK_EQ(c, 0xdd);
    CHECK(nxrt::nvn::be::host_of<nxrt::nvn::be::Program>(p.get()) != nullptr);
}

// Every queue has its own bound state: what one binds, or leaves unbound, does not reach another's draws. A queue starts with every channel written.
NXTEST(each_queue_has_its_own_state) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto second = std::make_unique<NVNqueue>();
    std::memset(second.get(), 0, sizeof(NVNqueue));
    NVNqueueBuilder qb;
    api.nvnQueueBuilderSetDevice(&qb, s.app.device.get());
    api.nvnQueueBuilderSetDefaults(&qb);
    REQUIRE(api.nvnQueueInitialize(second.get(), &qb));
    const auto submit = [&](NVNqueue* q) {
        NVNcommandHandle h = api.nvnCommandBufferEndRecording(s.c);
        api.nvnQueueSubmitCommands(q, 1, &h);
        api.nvnQueueFinish(q);
    };
    auto a = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH), b = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    s.begin();
    set_target(s.app, s.c, a->obj.get(), nullptr, kW, kH);
    s.color(0, 1, 0, 1);
    submit(s.app.queue.get());
    std::vector<std::unique_ptr<App::CmdBuf>> held;
    held.push_back(std::move(s.cb));
    // the second one: no channel mask of its own, another target and colour, and in the end nothing is drawn any more
    s.cb = s.app.make_cmdbuf();
    s.c = s.cb->obj.get();
    api.nvnCommandBufferBeginRecording(s.c);
    api.nvnCommandBufferBindProgram(s.c, s.prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
    NVNpolygonState ps;
    api.nvnPolygonStateSetDefaults(&ps);
    api.nvnPolygonStateSetCullFace(&ps, NVN_FACE_NONE);
    api.nvnCommandBufferBindPolygonState(s.c, &ps);
    set_target(s.app, s.c, b->obj.get(), nullptr, kW, kH);
    s.color(0, 0, 1, 1);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    NVNchannelMaskState none;
    api.nvnChannelMaskStateSetDefaults(&none);
    api.nvnChannelMaskStateSetChannelMask(&none, 0, 0, 0, 0, 0);
    api.nvnCommandBufferBindChannelMaskState(s.c, &none);
    api.nvnCommandBufferSetRenderEnable(s.c, 0);
    submit(second.get());
    held.push_back(std::move(s.cb));
    // the first one goes on where it was
    s.cb = s.app.make_cmdbuf();
    s.c = s.cb->obj.get();
    api.nvnCommandBufferBeginRecording(s.c);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    CHECK_EQ(count_other(s.read(a->obj.get()), 0xff00ff00u), size_t(0));
    held.push_back(std::move(s.cb));
    // and also when the other one, used last, is gone
    s.cb = s.app.make_cmdbuf();
    s.c = s.cb->obj.get();
    api.nvnCommandBufferBeginRecording(s.c);
    api.nvnCommandBufferSetRenderEnable(s.c, 0);
    submit(second.get());
    held.push_back(std::move(s.cb));
    api.nvnQueueFinalize(second.get());
    s.cb = s.app.make_cmdbuf();
    s.c = s.cb->obj.get();
    api.nvnCommandBufferBeginRecording(s.c);
    api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
    s.color(1, 0, 0, 1);                                  // not the colour that is there already
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    CHECK_EQ(count_other(s.read(a->obj.get()), 0xff0000ffu), size_t(0));
    held.push_back(std::move(s.cb));
    s.begin();
    CHECK_EQ(count_other(s.read(b->obj.get()), 0xffff0000u), size_t(0));
    s.check_valid();
}

// gl_BaseVertex is 0 in a draw without indices, whatever its first vertex; draws of a multi-draw that the CPU converts keep their numbers.
NXTEST(base_vertex_and_draw_number) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("base.vert", "flat_color.frag"));
    if (!s.app.dev->features().shader_draw_parameters) { nxtest::skip("no shaderDrawParameters on this GPU"); return; }
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const App::Buf out = s.app.make_buffer(4096), args = s.app.make_buffer(256), idx = s.app.make_buffer(64);
    const auto run = [&](const std::function<void()>& draw) {
        std::memset(out.ptr, 0xee, out.size);
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        s.color(0, 0, 0, 0);
        api.nvnCommandBufferBindStorageBuffer(s.c, NVN_SHADER_STAGE_VERTEX, 0, out.address, out.size);
        draw();
        s.app.end_and_submit(*s.cb);
        s.app.finish();
    };
    const auto check = [&](uint32_t vertex, uint32_t base, uint32_t draw_id, bool drawn = true) {
        uint32_t w[4];
        std::memcpy(w, out.ptr + vertex * 16, sizeof w);
        if (!drawn) { CHECK_EQ(w[0], 0xeeeeeeeeu); return; }
        CHECK_EQ(w[0], vertex);
        CHECK_EQ(w[1], base);
        CHECK_EQ(w[2], draw_id);
    };
    run([&] { api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 4, 3); });
    check(3, 0, 0, false), check(4, 0, 0), check(6, 0, 0), check(7, 0, 0, false);
    const uint32_t one[4] = {3, 1, 9, 0};
    std::memcpy(args.ptr, one, sizeof one);
    run([&] { api.nvnCommandBufferDrawArraysIndirect(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, args.address); });
    check(8, 0, 0, false), check(9, 0, 0), check(11, 0, 0);
    const uint16_t seq[4] = {0, 1, 2, 3};
    std::memcpy(idx.ptr, seq, sizeof seq);
    run([&] { api.nvnCommandBufferDrawElementsBaseVertex(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3, idx.address, 5); });
    check(5, 5, 0), check(7, 5, 0);
    // three draws of a quad: the second has no instances
    const uint32_t three[3][5] = {{4, 1, 0, 16, 0}, {4, 0, 0, 32, 0}, {4, 1, 0, 48, 0}}, count = 3;
    std::memcpy(args.ptr, three, sizeof three);
    std::memcpy(args.ptr + 128, &count, 4);
    run([&] {
        api.nvnCommandBufferMultiDrawElementsIndirectCount(s.c, NVN_DRAW_PRIMITIVE_QUADS, NVN_INDEX_TYPE_UNSIGNED_SHORT, idx.address, args.address, args.address + 128, 3, 20);
    });
    check(16, 16, 0), check(19, 16, 0), check(32, 0, 0, false), check(48, 48, 2), check(51, 48, 2);
    s.check_valid();
}

// No instances: nothing is drawn and no primitive is counted.
NXTEST(draws_without_instances) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const App::Buf rep = s.app.make_buffer(64), idx = s.app.make_buffer(64);
    const uint16_t seq[3] = {0, 1, 2};
    std::memcpy(idx.ptr, seq, sizeof seq);
    s.begin();
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
    s.color(1, 1, 1, 1);
    api.nvnCommandBufferResetCounter(s.c, NVN_COUNTER_TYPE_PRIMITIVES_GENERATED);
    api.nvnCommandBufferDrawArraysInstanced(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3, 0, 0);
    api.nvnCommandBufferDrawElementsInstanced(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, NVN_INDEX_TYPE_UNSIGNED_SHORT, 3, idx.address, 0, 0, 0);
    api.nvnCommandBufferReportCounter(s.c, NVN_COUNTER_TYPE_PRIMITIVES_GENERATED, rep.address);
    CHECK_EQ(count_other(s.read(t->obj.get()), 0u), size_t(0));
    uint64_t n;
    std::memcpy(&n, rep.ptr, 8);
    CHECK_EQ(n, 0ull);
    s.check_valid();
}

// An integer texture is never filtered, but the shader still gets the mip level it asks for.
NXTEST(integer_textures_keep_their_mip_levels) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "lod.frag"));
    auto& api = s.app.api;
    auto src = s.app.make_texture_2d(NVN_FORMAT_R32UI, 8, 8, 0, 3);
    auto t = s.app.make_texture_2d(NVN_FORMAT_R32F, kW, kH);
    REQUIRE(src && t);
    const int smp = s.app.make_sampler([&](NVNsamplerBuilder& b) { api.nvnSamplerBuilderSetMinMagFilter(&b, NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR, NVN_MAG_FILTER_LINEAR); });
    for (int level = 0; level < 3; ++level) {
        s.begin();
        for (int l = 0; l < 3; ++l) {
            NVNtextureView v;
            api.nvnTextureViewSetDefaults(&v);
            api.nvnTextureViewSetLevels(&v, l, 1);
            const float f = 1.0f + static_cast<float>(l);
            uint32_t bits[4] = {};
            std::memcpy(bits, &f, 4);
            api.nvnCommandBufferClearTextureui(s.c, src->obj.get(), &v, nullptr, bits, NVN_CLEAR_COLOR_MASK_RGBA);
        }
        api.nvnCommandBufferBarrier(s.c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        s.color(static_cast<float>(level), 0, 0, 0);
        api.nvnCommandBufferBindTexture(s.c, NVN_SHADER_STAGE_FRAGMENT, 0, s.app.texture_handle(src->id, smp));
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        float got;
        std::memcpy(&got, s.read(t->obj.get()).data(), 4);
        CHECK_EQ(got, 1.0f + static_cast<float>(level));
    }
    s.check_valid();
}

// Depth ranges as they are set: outside 0..1, and 0..0.
NXTEST(depth_ranges_are_the_games) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_DEPTH32F, kW, kH);
    const bool wide = s.app.dev->features().depth_range_unrestricted;
    const bool as_set = !wide && s.app.dev->features().depth_range_unrestricted_known;      // handed on without the extension: not Vulkan's to promise
    for (const auto& [n, f, want] : {std::make_tuple(-0.5f, 1.0f, wide ? 0.25f : 0.5f), std::make_tuple(0.0f, 0.0f, 0.0f), std::make_tuple(0.0f, 1.0f, 0.5f)}) {
        if (n < 0.0f && as_set) continue;
        s.begin();
        set_target(s.app, s.c, nullptr, t->obj.get(), kW, kH);
        api.nvnCommandBufferClearDepthStencil(s.c, 0.375f, 1, 0, 0);
        NVNdepthStencilState ds;
        api.nvnDepthStencilStateSetDefaults(&ds);
        api.nvnDepthStencilStateSetDepthTestEnable(&ds, 1);
        api.nvnDepthStencilStateSetDepthWriteEnable(&ds, 1);
        api.nvnDepthStencilStateSetDepthFunc(&ds, NVN_DEPTH_FUNC_ALWAYS);
        api.nvnCommandBufferBindDepthStencilState(s.c, &ds);
        api.nvnCommandBufferSetDepthRange(s.c, n, f);
        s.color(0, 0, 0, 0);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        const auto px = s.read(t->obj.get());
        float got;
        std::memcpy(&got, &px[4 * (kW * 5 + 7)], 4);
        CHECK_MSG(got == want, "range " + std::to_string(n) + ".." + std::to_string(f) + ": " + std::to_string(got) + ", want " + std::to_string(want));
    }
    s.check_valid();
}

// A new sample mask alone is enough for the next draw.
NXTEST(sample_mask_between_two_draws) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto ms = make_multisampled(s.app, 4);
    REQUIRE(ms != nullptr);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    s.begin();
    set_target(s.app, s.c, ms->obj.get(), nullptr, kW, kH);
    NVNmultisampleState m;
    api.nvnMultisampleStateSetDefaults(&m);
    api.nvnMultisampleStateSetMultisampleEnable(&m, 1);
    api.nvnMultisampleStateSetSamples(&m, 4);
    api.nvnCommandBufferBindMultisampleState(s.c, &m);
    api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
    s.color(1, 1, 1, 1);
    api.nvnCommandBufferSetSampleMask(s.c, 0);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    api.nvnCommandBufferSetSampleMask(s.c, 0x3);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    api.nvnCommandBufferDownsample(s.c, ms->obj.get(), t->obj.get());
    const int red = static_cast<int>(texel(s.read(t->obj.get()), kW / 2, kH / 2) & 0xff);
    CHECK_MSG(std::abs(red - 0x80) <= 1, std::to_string(red) + ", want 128");
    s.check_valid();
}

// A logic operation has no effect on float targets, and works on others.
NXTEST(logic_operations_by_target) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    if (!s.app.dev->features().logic_op) { nxtest::skip("no logicOp on this GPU"); return; }
    auto& api = s.app.api;
    for (const bool is_float : {true, false}) {
        auto t = s.app.make_texture_2d(is_float ? NVN_FORMAT_R32F : NVN_FORMAT_RGBA8, kW, kH);
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        const float white[4] = {1, 1, 1, 1};
        api.nvnCommandBufferClearColor(s.c, 0, white, NVN_CLEAR_COLOR_MASK_RGBA);
        NVNcolorState cs;
        api.nvnColorStateSetDefaults(&cs);
        api.nvnColorStateSetLogicOp(&cs, NVN_LOGIC_OP_XOR);
        api.nvnCommandBufferBindColorState(s.c, &cs);
        s.color(1, 0, 0, 0);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        CHECK_EQ(count_other(s.read(t->obj.get()), is_float ? 0x3f800000u : 0xffffff00u), size_t(0));
    }
    s.check_valid();
}

// Viewports as games set them that Vulkan does not take: without a width (nothing is drawn), with a negative one, and one below that was never set.
NXTEST(odd_viewports) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const float rects[3][4] = {{0, 0, 0, kH}, {kW, 0, -kW, kH}, {0, 0, kW, 0}};
    for (int i = 0; i < 3; ++i) {
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
        s.color(1, 1, 1, 1);
        api.nvnCommandBufferSetViewports(s.c, 0, 1, rects[i]);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        CHECK_EQ(count_other(s.read(t->obj.get()), i == 1 ? 0xffffffffu : 0u), size_t{0});
    }
    s.check_valid();
}

// Many reports in one submission, each of another count, until the ring of queries has gone round: every one arrives ([nvn] query_wait_once).
NXTEST(many_sample_counts_in_one_submission) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    constexpr int kReports = 500;
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const App::Buf rep = s.app.make_buffer(kReports * 16);
    int bad = 0;
    for (int round = 0; round < 10; ++round) {
        std::memset(rep.ptr, 0xee, rep.size);
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        s.color(1, 1, 1, 1);
        const auto want = [round](int i) { return static_cast<uint64_t>(((i + round) % kW + 1) * ((i / kW) % kH + 1)); };
        for (int i = 0; i < kReports; ++i) {
            api.nvnCommandBufferSetScissor(s.c, 0, 0, (i + round) % kW + 1, (i / kW) % kH + 1);
            api.nvnCommandBufferResetCounter(s.c, NVN_COUNTER_TYPE_SAMPLES_PASSED);
            api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            api.nvnCommandBufferReportCounter(s.c, NVN_COUNTER_TYPE_SAMPLES_PASSED, rep.address + static_cast<uint64_t>(i) * 16);
        }
        s.app.end_and_submit(*s.cb);
        s.app.finish();
        for (int i = 0; i < kReports; ++i) {
            uint64_t v = 0;
            std::memcpy(&v, rep.ptr + i * 16, 8);
            if (v != want(i) && !bad++) std::printf("    round %d, report %d: %llu, want %llu\n", round, i, static_cast<unsigned long long>(v), static_cast<unsigned long long>(want(i)));
        }
    }
    CHECK_EQ(bad, 0);
    s.check_valid();
}

// A texture written, drawn to and sampled through a view of another format with texels of the same size: the bits go through as they are, and what it
// held before stays.
NXTEST(views_in_another_format_of_the_same_size) {
    NEED_SYNTH();
    constexpr uint32_t kBits = 0x3f812345u, kOld = 0x3e0a5a11u;
    struct { const char* name; NVNformat format; } cases[] = {{"RGBA8", NVN_FORMAT_RGBA8}, {"RGBA8_SRGB", NVN_FORMAT_RGBA8_SRGB}, {"RGB10A2", NVN_FORMAT_RGB10A2},
                                                              {"R11G11B10F", NVN_FORMAT_R11G11B10F}, {"RG16", NVN_FORMAT_RG16}, {"RG16F", NVN_FORMAT_RG16F}};
    Scene store;
    REQUIRE(store.init("screen.vert", "image_store_uint.frag"));
    auto& api = store.app.api;
    auto flat = store.app.make_program({synth("screen.vert"), synth("flat_color.frag")}), tex = store.app.make_program({synth("screen.vert"), synth("texture.frag")});
    REQUIRE(flat && tex);
    const int smp = store.app.make_nearest_sampler();
    const auto stages = NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT;
    float bits_f = 0;
    std::memcpy(&bits_f, &kBits, 4);
    for (const auto& k : cases) {
        for (const int how : {0, 1, 2}) {       // image store, render target, sampled
            auto t = store.app.make_texture_2d(k.format, kW, kH, NVN_TEXTURE_FLAGS_IMAGE), other = store.app.make_texture_2d(how == 2 ? NVN_FORMAT_RGBA32F : NVN_FORMAT_RGBA8, kW, kH);
            const App::Buf init = store.app.make_buffer(kW * kH * 4);
            for (int i = 0; i < kW * kH; ++i) std::memcpy(init.ptr + i * 4, how == 2 ? &kBits : &kOld, 4);
            NVNtextureView v;
            api.nvnTextureViewSetDefaults(&v);
            api.nvnTextureViewSetFormat(&v, how == 0 ? NVN_FORMAT_R32UI : NVN_FORMAT_R32F);
            store.begin();
            NVNcommandBuffer* c = store.c;
            const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
            api.nvnCommandBufferCopyBufferToTexture(c, init.address, t->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
            api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
            if (how == 0) {
                set_target(store.app, c, other->obj.get(), nullptr, kW, kH);
                const uint32_t w[4] = {kBits, kBits, kBits, kBits};
                const App::Buf u = store.app.make_buffer(256);
                std::memcpy(u.ptr, w, sizeof w);
                api.nvnCommandBufferBindUniformBuffer(c, NVN_SHADER_STAGE_FRAGMENT, 0, u.address, 256);
                const int id = store.app.next_tex_id++;
                api.nvnTexturePoolRegisterImage(store.app.tex_pool.get(), id, t->obj.get(), &v);
                api.nvnCommandBufferBindImage(c, NVN_SHADER_STAGE_FRAGMENT, 0, api.nvnDeviceGetImageHandle(store.app.device.get(), id));
            } else if (how == 1) {
                NVNtexture* targets[] = {t->obj.get()};
                const NVNtextureView* views[] = {&v};
                set_target(store.app, c, t->obj.get(), nullptr, kW, kH);
                api.nvnCommandBufferSetRenderTargets(c, 1, targets, views, nullptr, nullptr);
                api.nvnCommandBufferBindProgram(c, flat.get(), stages);
                store.color(bits_f, 0, 0, 1);
            } else {
                set_target(store.app, c, other->obj.get(), nullptr, kW, kH);
                api.nvnCommandBufferBindProgram(c, tex.get(), stages);
                const int id = store.app.next_tex_id++;
                api.nvnTexturePoolRegisterTexture(store.app.tex_pool.get(), id, t->obj.get(), &v);
                api.nvnCommandBufferBindTexture(c, NVN_SHADER_STAGE_FRAGMENT, 0, store.app.texture_handle(id, smp));
            }
            api.nvnCommandBufferSetScissor(c, 0, 0, kW / 2, kH);
            api.nvnCommandBufferDrawArrays(c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            const std::vector<uint8_t> px = store.read(how == 2 ? other->obj.get() : t->obj.get(), how == 2 ? 16 : 4);
            int bad = 0;
            for (int y = 0; y < kH; ++y)
                for (int x = 0; x < (how == 2 ? kW / 2 : kW); ++x) {
                    uint32_t got = 0;
                    std::memcpy(&got, &px[static_cast<size_t>(y * kW + x) * (how == 2 ? 16 : 4)], 4);
                    const uint32_t want = x < kW / 2 ? kBits : kOld;
                    if (got != want && !bad++) std::printf("    %s, way %d, texel %d,%d: %08x, want %08x\n", k.name, how, x, y, got, want);
                }
            CHECK_EQ(bad, 0);
        }
    }
    store.check_valid();
}

// Integer targets store the low bits of the word a pixel shader writes, whatever the shader calls it.
NXTEST(integer_targets_take_the_low_bits) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    const uint32_t w[4] = {0x3f8012a5u, 0x00c0fe81u, 0x00000307u, 0x4000000eu};
    float f[4];
    std::memcpy(f, w, sizeof f);
    const auto lo = [&w](int i, int bits) { return static_cast<uint8_t>(w[i] >> bits); };
    struct { const char* name; NVNformat format; std::vector<uint8_t> want; } cases[] = {
        {"R8UI", NVN_FORMAT_R8UI, {lo(0, 0)}}, {"R8I", NVN_FORMAT_R8I, {lo(0, 0)}},
        {"RGBA8UI", NVN_FORMAT_RGBA8UI, {lo(0, 0), lo(1, 0), lo(2, 0), lo(3, 0)}}, {"RGBA8I", NVN_FORMAT_RGBA8I, {lo(0, 0), lo(1, 0), lo(2, 0), lo(3, 0)}},
        {"R16UI", NVN_FORMAT_R16UI, {lo(0, 0), lo(0, 8)}}, {"RG16I", NVN_FORMAT_RG16I, {lo(0, 0), lo(0, 8), lo(1, 0), lo(1, 8)}},
        {"RGB10A2UI", NVN_FORMAT_RGB10A2UI, {}}, {"R32UI", NVN_FORMAT_R32UI, {lo(0, 0), lo(0, 8), lo(0, 16), lo(0, 24)}}};
    const uint32_t packed = (w[0] & 1023) | (w[1] & 1023) << 10 | (w[2] & 1023) << 20 | (w[3] & 3) << 30;
    for (int i = 0; i < 4; ++i) cases[6].want.push_back(static_cast<uint8_t>(packed >> (8 * i)));
    for (const auto& k : cases) {
        auto t = s.app.make_texture_2d(k.format, kW, kH);
        REQUIRE(t != nullptr);
        s.begin();
        set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
        s.color(f[0], f[1], f[2], f[3]);
        s.app.api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        const std::vector<uint8_t> px = s.read(t->obj.get(), static_cast<int>(k.want.size()));
        const bool same = std::memcmp(px.data(), k.want.data(), k.want.size()) == 0 && std::memcmp(&px[px.size() - k.want.size()], k.want.data(), k.want.size()) == 0;
        if (!same) {
            std::printf("    %s:", k.name);
            for (size_t i = 0; i < k.want.size(); ++i) std::printf(" %02x (want %02x)", px[i], k.want[i]);
            std::printf("\n");
        }
        CHECK(same);
    }
    s.check_valid();
}

// What lies exactly on the far plane (the same z and w) has the depth 1, whatever its triangles look like. AMD's cards can come out a step short of it.
NXTEST(far_plane_is_exactly_the_far_plane) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("far_plane.vert", "flat_color.frag"));
    auto& api = s.app.api;
    constexpr int kSize = 256, kCells = 24;
    api.nvnDeviceSetDepthMode(s.app.device.get(), NVN_DEPTH_MODE_NEAR_IS_ZERO);
    std::vector<float> v;
    uint32_t seed = 12345;
    const auto rnd = [&seed] { return static_cast<float>((seed = seed * 1664525u + 1013904223u) >> 8) / 16777216.0f; };
    std::vector<float> w((kCells + 1) * (kCells + 1));
    for (float& x : w) x = 0.3f + rnd() * 3000.0f;
    for (int y = 0; y < kCells; ++y)
        for (int x = 0; x < kCells; ++x)
            for (const int k : {0, 1, 2, 2, 1, 3}) {
                const int cx = x + (k & 1), cy = y + (k >> 1);
                for (const float f : {cx * 2.0f / kCells - 1, cy * 2.0f / kCells - 1, w[cy * (kCells + 1) + cx]}) v.push_back(f);
            }
    const App::Buf vb = s.app.make_buffer(v.size() * 4, v.data());
    for (const NVNformat format : {NVN_FORMAT_DEPTH32F, NVN_FORMAT_DEPTH24, NVN_FORMAT_DEPTH16})
        for (const bool reversed : {false, true}) {
            auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kSize, kSize), d = s.app.make_texture_2d(format, kSize, kSize);
            REQUIRE(t != nullptr && d != nullptr);
            s.begin();
            set_target(s.app, s.c, t->obj.get(), d->obj.get(), kSize, kSize);
            api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
            api.nvnCommandBufferClearDepthStencil(s.c, reversed ? 0.0f : 1.0f, 1, 0, 0);
            api.nvnCommandBufferSetDepthRange(s.c, reversed ? 1.0f : 0.0f, reversed ? 0.0f : 1.0f);
            NVNdepthStencilState ds;
            api.nvnDepthStencilStateSetDefaults(&ds);
            api.nvnDepthStencilStateSetDepthTestEnable(&ds, 1);
            api.nvnDepthStencilStateSetDepthWriteEnable(&ds, 0);
            api.nvnDepthStencilStateSetDepthFunc(&ds, NVN_DEPTH_FUNC_EQUAL);
            api.nvnCommandBufferBindDepthStencilState(s.c, &ds);
            NVNvertexAttribState a;
            NVNvertexStreamState st;
            api.nvnVertexAttribStateSetDefaults(&a);
            api.nvnVertexAttribStateSetFormat(&a, NVN_FORMAT_RGB32F, 0);
            api.nvnVertexStreamStateSetDefaults(&st);
            api.nvnVertexStreamStateSetStride(&st, 12);
            api.nvnCommandBufferBindVertexAttribState(s.c, 1, &a);
            api.nvnCommandBufferBindVertexStreamState(s.c, 1, &st);
            api.nvnCommandBufferBindVertexBuffer(s.c, 0, vb.address, v.size() * 4);
            s.color(0, 1, 0, 1);
            api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, static_cast<int>(v.size() / 3));
            CHECK_EQ(count_other(s.read(t->obj.get(), 4, kSize, kSize), 0xff00ff00u), size_t{0});
        }
    s.check_valid();
}

// A pixel shader's depth in a 24-bit target is one of its 2^24 - 1 steps, also where the driver has only 32-bit floats: two shaders that work out the
// same depth a little differently pass an "equal" test.
NXTEST(shader_depth_has_24_bits) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "frag_depth.frag"));
    auto& api = s.app.api;
    const auto next = [](float x, int n) { uint32_t u; std::memcpy(&u, &x, 4); u += n; std::memcpy(&x, &u, 4); return x; };
    int failed = 0;
    for (const NVNformat format : {NVN_FORMAT_DEPTH24, NVN_FORMAT_DEPTH24_STENCIL8})
        for (const float base : {0.0123f, 0.2501f, 1.0f / 3, 0.0007f}) {
            const double step = base * 16777215.0;
            const float depth = static_cast<float>(static_cast<double>(static_cast<int64_t>(step)) / 16777215.0);         // close to a step, so its neighbours belong to it too
            for (const int off : {0, 2, -2, 200}) {
                auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH), d = s.app.make_texture_2d(format, kW, kH);
                REQUIRE(t != nullptr && d != nullptr);
                s.begin();
                set_target(s.app, s.c, t->obj.get(), d->obj.get(), kW, kH);
                api.nvnCommandBufferClearColor(s.c, 0, kBlack, NVN_CLEAR_COLOR_MASK_RGBA);
                api.nvnCommandBufferClearDepthStencil(s.c, 1.0f, 1, 0, 0);
                for (const bool second : {false, true}) {
                    NVNdepthStencilState ds;
                    api.nvnDepthStencilStateSetDefaults(&ds);
                    api.nvnDepthStencilStateSetDepthTestEnable(&ds, 1);
                    api.nvnDepthStencilStateSetDepthWriteEnable(&ds, !second);
                    api.nvnDepthStencilStateSetDepthFunc(&ds, second ? NVN_DEPTH_FUNC_EQUAL : NVN_DEPTH_FUNC_ALWAYS);
                    api.nvnCommandBufferBindDepthStencilState(s.c, &ds);
                    s.color(second ? next(depth, off) : depth, second ? 1.0f : 0.0f, 0, 1);
                    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
                }
                const auto px = s.read(t->obj.get());
                const bool equal = (texel(px, 3, 3) >> 8 & 255) == 255;
                const auto code = [](float x) { return static_cast<int64_t>(static_cast<double>(x) * 16777215.0 + 0.5); };
                const bool want = code(next(depth, off)) == code(depth);
                if (equal != want && ++failed < 6) std::printf("    %.8f and %d float steps on: %s\n", depth, off, equal ? "equal" : "different");
            }
        }
    CHECK_EQ(failed, 0);
    s.check_valid();
}

// Polygon offset units are steps of the game's depth format. In 24 bits those are equally large everywhere; kept as floats they must not shrink with the depth.
NXTEST(polygon_offset_steps_of_24_bits) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("attr.vert", "varying.frag"));       // z 0.5, w 1
    auto& api = s.app.api;
    api.nvnDeviceSetDepthMode(s.app.device.get(), NVN_DEPTH_MODE_NEAR_IS_ZERO);
    for (const auto& [format, z] : {std::pair{NVN_FORMAT_DEPTH24, 0.75f}, {NVN_FORMAT_DEPTH24, 0.1f}, {NVN_FORMAT_DEPTH24, 0.001f}, {NVN_FORMAT_DEPTH16, 0.1f}}) {
        const bool d16 = format == NVN_FORMAT_DEPTH16;
        auto d = s.app.make_texture_2d(format, kW, kH);
        REQUIRE(d != nullptr);
        s.begin();
        set_target(s.app, s.c, nullptr, d->obj.get(), kW, kH);
        api.nvnCommandBufferClearDepthStencil(s.c, 1.0f, 1, 0, 0);
        NVNdepthStencilState ds;
        api.nvnDepthStencilStateSetDefaults(&ds);
        api.nvnDepthStencilStateSetDepthTestEnable(&ds, 1);
        api.nvnDepthStencilStateSetDepthWriteEnable(&ds, 1);
        api.nvnDepthStencilStateSetDepthFunc(&ds, NVN_DEPTH_FUNC_ALWAYS);
        api.nvnCommandBufferBindDepthStencilState(s.c, &ds);
        api.nvnCommandBufferSetDepthRange(s.c, z, z);
        NVNpolygonState ps;
        api.nvnPolygonStateSetDefaults(&ps);
        api.nvnPolygonStateSetPolygonOffsetEnables(&ps, NVN_POLYGON_OFFSET_ENABLE_FILL);
        api.nvnCommandBufferBindPolygonState(s.c, &ps);
        api.nvnCommandBufferSetPolygonOffsetClamp(s.c, 0.0f, 1024.0f, 0.0f);
        const float pos[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
        const App::Buf p = s.app.make_buffer(sizeof pos, pos);
        NVNvertexAttribState a;
        NVNvertexStreamState st;
        api.nvnVertexAttribStateSetDefaults(&a);
        api.nvnVertexAttribStateSetFormat(&a, NVN_FORMAT_RG32F, 0);
        api.nvnVertexStreamStateSetDefaults(&st);
        api.nvnVertexStreamStateSetStride(&st, 8);
        api.nvnCommandBufferBindVertexAttribState(s.c, 1, &a);
        api.nvnCommandBufferBindVertexStreamState(s.c, 1, &st);
        api.nvnCommandBufferBindVertexBuffer(s.c, 0, p.address, sizeof pos);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        const auto px = s.read(d->obj.get(), d16 ? 2 : 4);
        uint16_t half;
        std::memcpy(&half, &px[(5 * kW + 5) * 2], 2);
        const double steps = d16 ? half - z * 65535.0 : (texel(px, 5, 5) & 0xffffff) - z * 16777215.0;
        std::printf("    %d bits, depth %g: moved by %.1f steps for 1024 units\n", d16 ? 16 : 24, z, steps);
        CHECK(steps > 2042 && steps < 2054);                  // two steps a unit, as the console's driver writes it
    }
    s.check_valid();
}

// Half floats that a vertex shader stores in a buffer: the numbers, with the driver kept from joining the multiply-add and the rounding (spirv_guard_pack_half).
NXTEST(halves_stored_by_a_vertex_shader) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("store_half.vert", "flat_color.frag"));
    std::vector<uint32_t> out, again;
    CHECK(nxrt::nvn::be::gpu::spirv_guard_pack_half({std::begin(k_store_half_vert), std::end(k_store_half_vert)}, out));
    CHECK(!nxrt::nvn::be::gpu::spirv_guard_pack_half({std::begin(k_store_vert), std::end(k_store_vert)}, again));
    auto& api = s.app.api;
    const float in[4][3] = {{1.5f, 2.0f, 0.25f}, {-3.0f, 0.1f, 7.0f}, {0.33333f, 0.7777f, 100.0f}, {100.0f, 100.0f, 24.0f}};
    const uint32_t want[4] = {0x4280, 0x46b3, 0x5644, 0x70e5};       // 3.25, 6.7, 100.26, 10024
    const App::Buf vb = s.app.make_buffer(sizeof in, in), sb = s.app.make_buffer(256);
    std::memset(sb.ptr, 0xff, 256);
    auto t = s.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    s.begin();
    set_target(s.app, s.c, t->obj.get(), nullptr, kW, kH);
    NVNvertexAttribState a;
    NVNvertexStreamState st;
    api.nvnVertexAttribStateSetDefaults(&a);
    api.nvnVertexAttribStateSetFormat(&a, NVN_FORMAT_RGB32F, 0);
    api.nvnVertexStreamStateSetDefaults(&st);
    api.nvnVertexStreamStateSetStride(&st, 12);
    api.nvnCommandBufferBindVertexAttribState(s.c, 1, &a);
    api.nvnCommandBufferBindVertexStreamState(s.c, 1, &st);
    api.nvnCommandBufferBindVertexBuffer(s.c, 0, vb.address, sizeof in);
    api.nvnCommandBufferBindStorageBuffer(s.c, NVN_SHADER_STAGE_VERTEX, 0, sb.address, 256);
    s.color(1, 1, 1, 1);
    api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_POINTS, 0, 4);
    s.read(t->obj.get());
    for (int i = 0; i < 4; ++i) {
        uint32_t got;
        std::memcpy(&got, sb.ptr + 4 * i, 4);
        CHECK_EQ(got, 0xffff0000u | want[i]);
    }
    s.check_valid();
}

// Short of memory: the image of a target goes once newer targets cover all its bytes, not while one byte is left, and what is drawn afterwards is right.
NXTEST(targets_that_newer_ones_cover) {
    NEED_SYNTH();
    Scene s;
    REQUIRE(s.init("screen.vert", "flat_color.frag"));
    auto& api = s.app.api;
    auto pool = s.app.make_pool(4u << 20);
    REQUIRE(pool != nullptr);
    const auto at = [&](size_t offset, int w, int h, int format) {
        pool->bump = offset;
        return s.app.make_texture_2d(format, w, h, 0, 1, true, pool.get());
    };
    constexpr size_t kStart = 1u << 20;
    auto big = at(kStart, 256, 256, NVN_FORMAT_RGBA8);
    REQUIRE(big != nullptr);
    const size_t half = big->size / 2;
    const auto draw = [&](Tex& t, float r) {
        s.begin();
        set_target(s.app, s.c, t.obj.get(), nullptr, t.width, t.height);
        s.color(r, 0, 0, 1);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        s.app.end_and_submit(*s.cb);
        s.app.finish();
    };
    const auto drop = [] {
        uint64_t bytes = 0;
        nxrt::nvn::be::gpu::run_on_render_thread([&] { bytes = nxrt::nvn::be::gpu::tex_drop_covered(0); });
        return bytes;
    };
    draw(*big, 1);
    CHECK_EQ(drop(), 0ull);
    auto low = at(kStart, 256, 128, NVN_FORMAT_RGBA8);
    REQUIRE(low != nullptr && low->size == half);
    draw(*low, 0.5f);
    CHECK_EQ(drop(), 0ull);                             // its second half is still there
    auto high = at(kStart + half, 256, 128, NVN_FORMAT_RGBA8);
    draw(*high, 0.25f);
    CHECK_EQ(drop(), static_cast<uint64_t>(big->size));
    CHECK_EQ(drop(), 0ull);                             // the newer two stay
    {   // one layer of an array was drawn: what lies under the others is still there
        const size_t start = 3u << 20;
        auto small = at(start, 64, 64, NVN_FORMAT_RGBA8);
        REQUIRE(small != nullptr);
        draw(*small, 1);
        pool->bump = start;
        NVNtexture array;
        std::memset(&array, 0, sizeof array);
        NVNtextureBuilder b;
        api.nvnTextureBuilderSetDevice(&b, s.app.device.get());
        api.nvnTextureBuilderSetDefaults(&b);
        api.nvnTextureBuilderSetTarget(&b, NVN_TEXTURE_TARGET_2D_ARRAY);
        api.nvnTextureBuilderSetSize3D(&b, 64, 64, 4);
        api.nvnTextureBuilderSetFormat(&b, NVN_FORMAT_RGBA8);
        api.nvnTextureBuilderSetStorage(&b, pool->obj.get(), static_cast<ptrdiff_t>(start));
        REQUIRE(api.nvnTextureInitialize(&array, &b));
        s.begin();
        NVNtextureView v;
        api.nvnTextureViewSetDefaults(&v);
        api.nvnTextureViewSetLayers(&v, 2, 1);
        const NVNtexture* tex = &array;
        const NVNtextureView* view = &v;
        api.nvnCommandBufferSetRenderTargets(s.c, 1, &tex, &view, nullptr, nullptr);
        api.nvnCommandBufferSetViewport(s.c, 0, 0, 64, 64);
        api.nvnCommandBufferSetScissor(s.c, 0, 0, 64, 64);
        s.color(1, 1, 0, 1);
        api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        s.app.end_and_submit(*s.cb);
        s.app.finish();
        CHECK_EQ(drop(), 0ull);
        // nor does a copy into a corner cover anything
        auto over = at(start, 64, 64, NVN_FORMAT_RGBA8UI);
        REQUIRE(over != nullptr);
        const App::Buf px = s.app.make_buffer(64);
        const NVNcopyRegion corner{0, 0, 0, 4, 4, 1};
        s.begin();
        api.nvnCommandBufferCopyBufferToTexture(s.c, px.address, over->obj.get(), nullptr, &corner, NVN_COPY_FLAGS_NONE);
        s.app.end_and_submit(*s.cb);
        s.app.finish();
        CHECK_EQ(drop(), 0ull);
        api.nvnTextureFinalize(&array);
    }
    draw(*big, 1);                                      // and it can be drawn again: now it is the newest and the others go
    CHECK_EQ(drop(), static_cast<uint64_t>(low->size + high->size));
    s.begin();
    CHECK_EQ(texel(s.read(big->obj.get(), 4, 256, 256), 200, 200, 256), 0xff0000ffu);
    s.check_valid();
}
