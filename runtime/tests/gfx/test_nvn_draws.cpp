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
