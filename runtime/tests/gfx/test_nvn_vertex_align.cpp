// SPDX-License-Identifier: GPL-3.0-or-later
// Vertex data whose address or stride is no multiple of its components: what the opening of XC3's Future Redeemed draws, and what hangs a Radeon
// card when the draw reads it in place. The picture is that of the aligned data, and the draws of a submission share one copy. Data that only
// looks odd (16-bit components) is read in place. Real shaders of the game (position = attribute 0, colour = attribute 1); skipped when that
// data is not on this machine.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "nvn_app.h"
#include "nvn_format.h"
NXTEST_GROUP(gfx_nvn_vertex_align)

using namespace nvnapp;

namespace {

constexpr int kW = 64, kH = 48;

bool draw_square(App& app, NVNprogram* prog, const App::Buf& vb, bool half_floats, int stride, std::vector<uint8_t>* px) {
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
    api.nvnVertexAttribStateSetFormat(&a[0], half_floats ? NVN_FORMAT_RGBA16F : NVN_FORMAT_RGBA32F, 0);
    api.nvnVertexAttribStateSetFormat(&a[1], NVN_FORMAT_RGBA8, half_floats ? 8 : 16);
    NVNvertexStreamState s;
    api.nvnVertexStreamStateSetDefaults(&s);
    api.nvnVertexStreamStateSetStride(&s, stride);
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

NXTEST(component_sizes) {
    using nxrt::nvn::vertex_component_bytes;
    uint32_t n = 0;
    CHECK(vertex_component_bytes(VK_FORMAT_R8_SNORM, &n) == 1 && n == 1);
    CHECK(vertex_component_bytes(VK_FORMAT_R8G8_UINT, &n) == 1 && n == 2);
    CHECK(vertex_component_bytes(VK_FORMAT_R8G8B8_UNORM, &n) == 1 && n == 3);
    CHECK(vertex_component_bytes(VK_FORMAT_R8G8B8A8_SNORM, &n) == 1 && n == 4);
    CHECK(vertex_component_bytes(VK_FORMAT_R16_UINT, &n) == 2 && n == 2);
    CHECK(vertex_component_bytes(VK_FORMAT_R16G16_SFLOAT, &n) == 2 && n == 4);
    CHECK(vertex_component_bytes(VK_FORMAT_R16G16B16_UNORM, &n) == 2 && n == 6);
    CHECK(vertex_component_bytes(VK_FORMAT_R16G16B16A16_SFLOAT, &n) == 2 && n == 8);
    CHECK(vertex_component_bytes(VK_FORMAT_R32_UINT, &n) == 4 && n == 4);
    CHECK(vertex_component_bytes(VK_FORMAT_R32G32B32_SFLOAT, &n) == 4 && n == 12);
    CHECK(vertex_component_bytes(VK_FORMAT_R32G32B32A32_SFLOAT, &n) == 4 && n == 16);
    CHECK(vertex_component_bytes(VK_FORMAT_A2B10G10R10_SNORM_PACK32, &n) == 4 && n == 4);
    CHECK(vertex_component_bytes(VK_FORMAT_B10G11R11_UFLOAT_PACK32, &n) == 4 && n == 4);
}

NXTEST(odd_address_and_stride) {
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
    const float at[6][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
    const uint8_t colour[4] = {255, 128, 0, 255};
    struct Case { const char* what; int shift; bool half_floats; int stride; uint64_t copies; };
    const Case cases[] = {{"aligned", 0, false, 20, 0}, {"address 2 modulo 4", 2, false, 20, 1}, {"stride 22", 0, false, 22, 1},
                          {"both", 2, false, 22, 1},    {"address 1 modulo 4, stride 21", 1, false, 21, 1},
                          {"16-bit components at 2 modulo 4, stride 14", 2, true, 14, 0}, {"16-bit components at 1 modulo 4", 1, true, 14, 1}};
    const char* un = std::getenv("NXRT_NVN_POOL_UNSHARED");   // as the game runs, with NXRT_NVN_MIRROR_CAPTURE=1
    const bool unshared = un && !std::strcmp(un, "1");
    std::vector<std::unique_ptr<Pool>> pools;   // alive until the back end is gone
    uint64_t imports = 0, start_errors = 0;
    for (const Case& k : cases) {
        // a pool of its own: nothing but the draw reads it
        auto pool = app.make_pool(1 << 20);
        REQUIRE(pool != nullptr);
        App::Buf b;
        b.size = static_cast<size_t>(k.stride) * 6 + 4;
        b.ptr = pool->base();
        b.address = app.api.nvnMemoryPoolGetBufferAddress(pool->obj.get());
        pools.push_back(std::move(pool));
        std::memset(b.ptr, 0xEE, b.size);
        b.ptr += k.shift;
        b.address += static_cast<uint64_t>(k.shift);
        b.size = static_cast<size_t>(k.stride) * 5 + (k.half_floats ? 12 : 20);   // the last vertex ends with its attributes
        for (int i = 0; i < 6; ++i) {
            uint8_t* v = b.ptr + i * k.stride;
            const float p[4] = {at[i][0], at[i][1], 0, 1};
            const uint16_t h[4] = {static_cast<uint16_t>(p[0] < 0 ? 0xB800 : 0x3800), static_cast<uint16_t>(p[1] < 0 ? 0xB800 : 0x3800), 0, 0x3C00};
            if (k.half_floats) std::memcpy(v, h, 8); else std::memcpy(v, p, 16);
            std::memcpy(v + (k.half_floats ? 8 : 16), colour, 4);
        }
        const uint64_t before = copies();
        std::vector<uint8_t> px;
        std::printf("    %s:", k.what);
        REQUIRE(draw_square(app, prog.get(), b, k.half_floats, k.stride, &px));
        CHECK_EQ(square_pixels(px), size_t(32 * 24));
        CHECK_EQ(copies() - before, k.copies);
        // the copy is the CPU's work: it must not import the pool ([nvn] pool_unshared: each import slows down every later capture)
        const uint64_t now = nxrt::nvn::backend_stats().pools_imported;
        if (unshared && k.copies) CHECK_EQ(now, imports);
        imports = now;
        if (&k == cases) start_errors = app.validation().errors;
    }
    std::printf("    pools imported: %llu\n", static_cast<unsigned long long>(imports));
    const auto v = app.validation();
    std::printf("    validation: %llu errors %s\n", static_cast<unsigned long long>(v.errors), v.first_error.c_str());
    // (lavapipe: the stream-out pipelines built at start have a complaint of their own)
    CHECK(v.errors == 0 || v.first_error.find("PointSize-12588") != std::string::npos);
    CHECK_EQ(v.errors, start_errors);   // only the first error's text is kept: the draws after the aligned one must add none
    app.shutdown();
}
