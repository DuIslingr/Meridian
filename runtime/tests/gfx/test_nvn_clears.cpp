// SPDX-License-Identifier: GPL-3.0-or-later
// Clears through the NVN entry points, read back with CopyTextureToBuffer: rectangles, channel masks and layers of ClearTexture, clears that
// follow each other without a barrier of the game's, and masked clears in passes whose attachments differ. No shaders are needed. Validation
// (with synchronisation validation) must report nothing.
#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>

#include "nvn_app.h"
NXTEST_GROUP(gfx_nvn_clears)

using namespace nvnapp;

namespace {

constexpr int kW = 32, kH = 16;

void check_validation(App& app) {
    const auto v = app.validation();
    CHECK_EQ(v.errors, 0ull);
    if (!v.first_error.empty()) std::printf("    first error: %s\n", v.first_error.c_str());
}

bool inside(const NVNcopyRegion& r, int x, int y) { return x >= r.xoffset && x < r.xoffset + r.width && y >= r.yoffset && y < r.yoffset + r.height; }

// Records with `rec`, copies level 0 of layer `layer` to a buffer and returns its 32-bit texels.
std::vector<uint32_t> run(App& app, NVNtexture* tex, int layer, const std::function<void(NVNcommandBuffer*)>& rec) {
    const App::Buf out = app.make_buffer(kW * kH * 4);
    auto cb = app.make_cmdbuf();
    NVNcommandBuffer* c = cb->obj.get();
    app.api.nvnCommandBufferBeginRecording(c);
    rec(c);
    app.api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
    NVNtextureView v;
    app.api.nvnTextureViewSetDefaults(&v);
    app.api.nvnTextureViewSetLayers(&v, layer, 1);
    const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
    app.api.nvnCommandBufferCopyTextureToBuffer(c, tex, &v, &all, out.address, NVN_COPY_FLAGS_NONE);
    app.end_and_submit(*cb);
    app.finish();
    std::vector<uint32_t> px(kW * kH);
    std::memcpy(px.data(), out.ptr, px.size() * 4);
    return px;
}

size_t wrong_texels(const std::vector<uint32_t>& px, const std::function<uint32_t(int, int)>& want) {
    size_t n = 0;
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            const uint32_t got = px[static_cast<size_t>(y) * kW + x], w = want(x, y);
            if (got != w && !n++) std::printf("    texel %d,%d: got %08x, want %08x\n", x, y, got, w);
        }
    return n;
}

const float kRed[4] = {1, 0, 0, 1}, kBlue[4] = {0, 0, 1, 0}, kWhite[4] = {1, 1, 1, 1};
constexpr uint32_t kRedPx = 0xff0000ffu, kBluePx = 0x00ff0000u;
constexpr NVNcopyRegion kPart{5, 3, 0, 11, 7, 1};

}  // namespace

NXTEST(clear_texture_keeps_to_its_region_and_mask) {
    App app;
    REQUIRE(app.init());
    auto t = app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    REQUIRE(t != nullptr);
    auto& api = app.api;
    NVNtexture* tex = t->obj.get();
    auto px = run(app, tex, 0, [&](NVNcommandBuffer* c) {
        api.nvnCommandBufferClearTexture(c, tex, nullptr, nullptr, kRed, NVN_CLEAR_COLOR_MASK_RGBA);
        api.nvnCommandBufferClearTexture(c, tex, nullptr, &kPart, kBlue, NVN_CLEAR_COLOR_MASK_RGBA);
    });
    CHECK_EQ(wrong_texels(px, [](int x, int y) { return inside(kPart, x, y) ? kBluePx : kRedPx; }), size_t(0));
    // one channel of the whole texture, then two of a part
    px = run(app, tex, 0, [&](NVNcommandBuffer* c) {
        api.nvnCommandBufferClearTexture(c, tex, nullptr, nullptr, kRed, NVN_CLEAR_COLOR_MASK_RGBA);
        api.nvnCommandBufferClearTexture(c, tex, nullptr, nullptr, kWhite, 0x2);
        api.nvnCommandBufferClearTexture(c, tex, nullptr, &kPart, kBlue, 0x1 | 0x4);
    });
    CHECK_EQ(wrong_texels(px, [](int x, int y) { return inside(kPart, x, y) ? 0xffffff00u : 0xff00ffffu; }), size_t(0));
    check_validation(app);
}

NXTEST(clear_texture_of_a_part_of_a_depth_target) {
    App app;
    REQUIRE(app.init());
    auto t = app.make_texture_2d(NVN_FORMAT_DEPTH32F, kW, kH);
    REQUIRE(t != nullptr);
    auto& api = app.api;
    NVNtexture* tex = t->obj.get();
    const float half[4] = {0.5f, 0, 0, 0};
    const auto px = run(app, tex, 0, [&](NVNcommandBuffer* c) {
        api.nvnCommandBufferClearTexture(c, tex, nullptr, nullptr, kWhite, NVN_CLEAR_COLOR_MASK_RGBA);
        api.nvnCommandBufferClearTexture(c, tex, nullptr, &kPart, half, NVN_CLEAR_COLOR_MASK_RGBA);
    });
    CHECK_EQ(wrong_texels(px, [](int x, int y) { return inside(kPart, x, y) ? 0x3f000000u : 0x3f800000u; }), size_t(0));
    check_validation(app);
}

NXTEST(clear_texture_region_picks_layers_of_an_array) {
    App app;
    REQUIRE(app.init());
    auto& api = app.api;
    auto obj = std::make_unique<NVNtexture>();
    std::memset(obj.get(), 0, sizeof(NVNtexture));
    NVNtextureBuilder b;
    api.nvnTextureBuilderSetDevice(&b, app.device.get());
    api.nvnTextureBuilderSetDefaults(&b);
    api.nvnTextureBuilderSetTarget(&b, NVN_TEXTURE_TARGET_2D_ARRAY);
    api.nvnTextureBuilderSetSize3D(&b, kW, kH, 4);
    api.nvnTextureBuilderSetFormat(&b, NVN_FORMAT_RGBA8);
    const size_t off = app.pool_main->take(api.nvnTextureBuilderGetStorageSize(&b), api.nvnTextureBuilderGetStorageAlignment(&b));
    api.nvnTextureBuilderSetStorage(&b, app.pool_main->obj.get(), static_cast<ptrdiff_t>(off));
    REQUIRE(api.nvnTextureInitialize(obj.get(), &b));
    NVNcopyRegion two = kPart;
    two.zoffset = 1;
    two.depth = 2;
    for (int layer = 0; layer < 4; ++layer) {
        const auto px = run(app, obj.get(), layer, [&](NVNcommandBuffer* c) {
            api.nvnCommandBufferClearTexture(c, obj.get(), nullptr, nullptr, kRed, NVN_CLEAR_COLOR_MASK_RGBA);
            api.nvnCommandBufferClearTexture(c, obj.get(), nullptr, &two, kBlue, NVN_CLEAR_COLOR_MASK_RGBA);
        });
        const bool hit = layer == 1 || layer == 2;
        CHECK_EQ(wrong_texels(px, [hit](int x, int y) { return hit && inside(kPart, x, y) ? kBluePx : kRedPx; }), size_t(0));
    }
    check_validation(app);
}

// Two whole clears and a copy with no barrier between them: the back end orders them itself.
NXTEST(clears_in_a_row_are_ordered) {
    App app;
    REQUIRE(app.init());
    auto t = app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH), u = app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    REQUIRE(t != nullptr && u != nullptr);
    auto& api = app.api;
    const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
    const auto px = run(app, u->obj.get(), 0, [&](NVNcommandBuffer* c) {
        for (NVNtexture* x : {t->obj.get(), u->obj.get(), t->obj.get(), u->obj.get()})
            api.nvnCommandBufferClearTexture(c, x, nullptr, nullptr, kRed, NVN_CLEAR_COLOR_MASK_RGBA);
        api.nvnCommandBufferClearTexture(c, t->obj.get(), nullptr, nullptr, kBlue, NVN_CLEAR_COLOR_MASK_RGBA);
        api.nvnCommandBufferCopyTextureToTexture(c, t->obj.get(), nullptr, &all, u->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
    });
    CHECK_EQ(wrong_texels(px, [](int, int) { return kBluePx; }), size_t(0));
    check_validation(app);
}

// A pass with a multisampled depth-stencil target and no colour target: the pipeline of a masked stencil clear has its sample count.
NXTEST(masked_stencil_clear_of_a_multisampled_depth_only_pass) {
    App app;
    REQUIRE(app.init());
    auto& api = app.api;
    auto obj = std::make_unique<NVNtexture>();
    std::memset(obj.get(), 0, sizeof(NVNtexture));
    NVNtextureBuilder b;
    api.nvnTextureBuilderSetDevice(&b, app.device.get());
    api.nvnTextureBuilderSetDefaults(&b);
    api.nvnTextureBuilderSetFlags(&b, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    api.nvnTextureBuilderSetTarget(&b, NVN_TEXTURE_TARGET_2D_MULTISAMPLE);
    api.nvnTextureBuilderSetSize2D(&b, kW, kH);
    api.nvnTextureBuilderSetSamples(&b, 4);
    api.nvnTextureBuilderSetFormat(&b, NVN_FORMAT_DEPTH32F_STENCIL8);
    const size_t off = app.pool_main->take(api.nvnTextureBuilderGetStorageSize(&b), api.nvnTextureBuilderGetStorageAlignment(&b));
    api.nvnTextureBuilderSetStorage(&b, app.pool_main->obj.get(), static_cast<ptrdiff_t>(off));
    REQUIRE(api.nvnTextureInitialize(obj.get(), &b));
    auto cb = app.make_cmdbuf();
    NVNcommandBuffer* c = cb->obj.get();
    api.nvnCommandBufferBeginRecording(c);
    api.nvnCommandBufferSetRenderTargets(c, 0, nullptr, nullptr, obj.get(), nullptr);
    api.nvnCommandBufferSetViewport(c, 0, 0, kW, kH);
    api.nvnCommandBufferSetScissor(c, 0, 0, kW, kH);
    api.nvnCommandBufferClearDepthStencil(c, 1.0f, 1, 0, 0xff);
    api.nvnCommandBufferClearDepthStencil(c, 0.5f, 1, 0x0f, 0x0f);
    app.end_and_submit(*cb);
    app.finish();
    CHECK_EQ(app.validation().warnings, 0ull);
    check_validation(app);
}
