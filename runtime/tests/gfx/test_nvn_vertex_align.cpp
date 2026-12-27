// SPDX-License-Identifier: GPL-3.0-or-later
// A vertex buffer whose address is 2 modulo 4, with a packed colour next to the float position: what the opening of XC3's Future Redeemed
// draws, and what hangs a Radeon card when the draw reads it in place. The picture is that of the aligned buffer, and the draws of a submission
// share one copy. Real shaders of the game (position = attribute 0, colour = attribute 1); skipped when that data is not on this machine.
#include <cstdio>
#include <cstring>
#include <vector>

#include "nvn_app.h"
NXTEST_GROUP(gfx_nvn_vertex_align)

using namespace nvnapp;

namespace {

constexpr int kW = 64, kH = 48;
struct V { float p[4]; uint8_t c[4]; };
static_assert(sizeof(V) == 20);

bool draw_square(App& app, NVNprogram* prog, const App::Buf& vb, std::vector<uint8_t>* px) {
    auto target = app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    const App::Buf out = app.make_buffer(kW * kH * 4);
    if (!target) return false;
    auto cb = app.make_cmdbuf();
    if (!cb) return false;
    auto& api = app.api;
    NVNcommandBuffer* c = cb->obj.get();
    NVNtexture* targets[] = {target->obj.get()};
    api.nvnCommandBufferBeginRecording(c);
    api.nvnCommandBufferSetRenderTargets(c, 1, targets, nullptr, nullptr, nullptr);
    api.nvnCommandBufferSetViewport(c, 0, 0, kW, kH);
    api.nvnCommandBufferSetScissor(c, 0, 0, kW, kH);
    const float black[4] = {0, 0, 0, 1};
    api.nvnCommandBufferClearColor(c, 0, black, NVN_CLEAR_COLOR_MASK_RGBA);
    NVNvertexAttribState a[2];
    for (auto& s : a) api.nvnVertexAttribStateSetDefaults(&s);
    api.nvnVertexAttribStateSetFormat(&a[0], NVN_FORMAT_RGBA32F, 0);
    api.nvnVertexAttribStateSetFormat(&a[1], NVN_FORMAT_RGBA8, 16);
    NVNvertexStreamState s;
    api.nvnVertexStreamStateSetDefaults(&s);
    api.nvnVertexStreamStateSetStride(&s, sizeof(V));
    api.nvnCommandBufferBindVertexAttribState(c, 2, a);
    api.nvnCommandBufferBindVertexStreamState(c, 1, &s);
    NVNpolygonState ps;
    api.nvnPolygonStateSetDefaults(&ps);
    api.nvnPolygonStateSetCullFace(&ps, NVN_FACE_NONE);
    api.nvnCommandBufferBindPolygonState(c, &ps);
    NVNblendState bs;
    api.nvnBlendStateSetDefaults(&bs);
    api.nvnCommandBufferBindBlendState(c, &bs);
    NVNcolorState cs;
    api.nvnColorStateSetDefaults(&cs);
    api.nvnCommandBufferBindColorState(c, &cs);
    NVNchannelMaskState ms;
    api.nvnChannelMaskStateSetDefaults(&ms);
    api.nvnCommandBufferBindChannelMaskState(c, &ms);
    NVNdepthStencilState ds;
    api.nvnDepthStencilStateSetDefaults(&ds);
    api.nvnCommandBufferBindDepthStencilState(c, &ds);
    NVNmultisampleState mss;
    api.nvnMultisampleStateSetDefaults(&mss);
    api.nvnCommandBufferBindMultisampleState(c, &mss);
    api.nvnCommandBufferBindProgram(c, prog, NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
    for (int half = 0; half < 2; ++half) {   // the second draw binds the buffer again and finds the copy
        api.nvnCommandBufferBindVertexBuffer(c, 0, vb.address, vb.size);
        api.nvnCommandBufferDrawArrays(c, NVN_DRAW_PRIMITIVE_TRIANGLES, half * 3, 3);
    }
    api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
    const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
    api.nvnCommandBufferCopyTextureToBuffer(c, target->obj.get(), nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
    app.end_and_submit(*cb);
    app.finish();
    px->assign(out.ptr, out.ptr + kW * kH * 4);
    return true;
}

// The square covers x 16..47, y 12..35 in red 255, green 128 (the vertex shader gives no blue); returns the pixels with that colour.
size_t square_pixels(const std::vector<uint8_t>& px) {
    size_t n = 0;
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            const uint8_t* p = &px[(static_cast<size_t>(y) * kW + x) * 4];
            const bool in = x >= 16 && x < 48 && y >= 12 && y < 36;
            if (in && p[0] == 255 && p[1] == 128) ++n;
            else if (!in) CHECK(p[0] == 0 && p[1] == 0);
        }
    const uint8_t* m = &px[(static_cast<size_t>(kH / 2) * kW + kW / 2) * 4];
    std::printf("    %zu pixels, centre %d %d %d %d\n", n, m[0], m[1], m[2], m[3]);
    return n;
}

}  // namespace

NXTEST(address_2_modulo_4) {
    if (!real_data_available()) { nxtest::skip("shader corpus / cache not found"); return; }
    App app;
    App::Opts o;
    o.width = kW;
    o.height = kH;
    REQUIRE(app.init(o));
    App::ShaderBlob vs, fs;
    if (!App::load_shader("8bf234a8195c3981", &vs) || !App::load_shader("42c917e6eb2c6411", &fs)) { nxtest::skip("not XC3's shaders"); app.shutdown(); return; }
    auto prog = app.make_program({&vs, &fs});
    REQUIRE(prog != nullptr);
    const auto copies = [] { return nxrt::nvn::backend_stats().aligned_vertex_copies; };
    const uint64_t before = copies();
    const float at[6][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
    V quad[6];
    for (int i = 0; i < 6; ++i) quad[i] = {{at[i][0], at[i][1], 0, 1}, {255, 128, 0, 255}};
    const App::Buf aligned = app.make_buffer(sizeof quad, quad);
    App::Buf odd = app.make_buffer(sizeof quad + 2);
    std::memcpy(odd.ptr + 2, quad, sizeof quad);
    odd.address += 2;
    odd.size = sizeof quad;
    std::vector<uint8_t> px;
    REQUIRE(draw_square(app, prog.get(), aligned, &px));
    CHECK_EQ(square_pixels(px), size_t(32 * 24));
    CHECK_EQ(copies() - before, 0ull);
    REQUIRE(draw_square(app, prog.get(), odd, &px));
    CHECK_EQ(square_pixels(px), size_t(32 * 24));
    CHECK_EQ(copies() - before, 1ull);
    const auto v = app.validation();
    std::printf("    %llu copies, validation: %llu errors %s\n", static_cast<unsigned long long>(copies() - before), static_cast<unsigned long long>(v.errors), v.first_error.c_str());
    // (lavapipe: the stream-out pipelines built at start have a complaint of their own)
    CHECK(v.errors == 0 || v.first_error.find("PointSize-12588") != std::string::npos);
    app.shutdown();
}
