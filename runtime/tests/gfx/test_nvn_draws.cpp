// SPDX-License-Identifier: GPL-3.0-or-later
// Draws through the NVN entry points with small authored shaders (synth_shader.h), read back with CopyTextureToBuffer. Validation must report nothing.
#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>

#include "nvn_app.h"
#include "synth_shader.h"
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
