// SPDX-License-Identifier: GPL-3.0-or-later
// Clears through the NVN entry points, read back with CopyTextureToBuffer: rectangles, channel masks and layers of ClearTexture, clears that
// follow each other without a barrier of the game's, and masked clears in passes whose attachments differ. No shaders are needed. Validation
// (with synchronisation validation) must report nothing.
#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>

#include "../../src/gfx/nvn/nvn_atlas.h"
#include "../../src/gfx/vk_fault.h"
#include "nvn_app.h"
#include "synth_shader.h"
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

// Which draws are pieces of an atlas and must not be left out while their pipeline is built (nvn_atlas.h).
NXTEST(atlas_pieces_are_told_from_whole_pictures) {
    using nxrt::nvn::be::gpu::atlas_piece;
    const float whole[4] = {0, 0, 2048, 2048}, flipped[4] = {0, 2048, 2048, -2048}, tile[4] = {512, 0, 512, 512}, flipped_tile[4] = {0, 512, 512, -512};
    const float none[4] = {0, 0, 0, 0}, outside[4] = {4096, 0, 512, 512}, scene[4] = {0, 0, 1280, 720};
    CHECK(!atlas_piece(2048, 2048, whole));
    CHECK(!atlas_piece(2048, 2048, flipped));
    CHECK(atlas_piece(2048, 2048, tile));
    CHECK(atlas_piece(2048, 2048, flipped_tile));
    CHECK(!atlas_piece(2048, 2048, none));
    CHECK(!atlas_piece(2048, 2048, outside));
    CHECK(!atlas_piece(1920, 1080, scene));     // dynamic resolution, not an atlas
    CHECK(!atlas_piece(64, 64, tile));
}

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

// Copies between a buffer and an array: the region's z and depth are layers, MIRROR_Y and MIRROR_Z turn the picture and the order of the
// layers around, a region past the level's edge is cut off there, and the bytes between the rows stay.
NXTEST(buffer_copies_of_layers_mirrored_and_clipped) {
    App app;
    REQUIRE(app.init());
    auto& api = app.api;
    constexpr int W = 16, H = 8, L = 3;
    constexpr uint64_t row = 96, layer_bytes = row * H;      // 64 bytes of texels a row
    auto obj = std::make_unique<NVNtexture>();
    std::memset(obj.get(), 0, sizeof(NVNtexture));
    NVNtextureBuilder b;
    api.nvnTextureBuilderSetDevice(&b, app.device.get());
    api.nvnTextureBuilderSetDefaults(&b);
    api.nvnTextureBuilderSetTarget(&b, NVN_TEXTURE_TARGET_2D_ARRAY);
    api.nvnTextureBuilderSetSize3D(&b, W, H, L);
    api.nvnTextureBuilderSetFormat(&b, NVN_FORMAT_RGBA8);
    const size_t off = app.pool_main->take(api.nvnTextureBuilderGetStorageSize(&b), api.nvnTextureBuilderGetStorageAlignment(&b));
    api.nvnTextureBuilderSetStorage(&b, app.pool_main->obj.get(), static_cast<ptrdiff_t>(off));
    REQUIRE(api.nvnTextureInitialize(obj.get(), &b));
    NVNtexture* tex = obj.get();
    auto texel = [](int x, int y, int z) { return 0x01000000u * static_cast<uint32_t>(z + 1) + static_cast<uint32_t>(y * 256 + x); };
    App::Buf in = app.make_buffer(layer_bytes * L);
    for (int z = 0; z < L; ++z)
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const uint32_t v = texel(x, y, z);
                std::memcpy(in.ptr + static_cast<uint64_t>(z) * layer_bytes + static_cast<uint64_t>(y) * row + static_cast<uint64_t>(x) * 4, &v, 4);
            }
    App::Buf whole = app.make_buffer(layer_bytes * L), second = app.make_buffer(layer_bytes), turned = app.make_buffer(layer_bytes * 2),
             clipped = app.make_buffer(layer_bytes), moved = app.make_buffer(layer_bytes);
    for (App::Buf* o : {&whole, &second, &turned, &clipped, &moved}) std::memset(o->ptr, 0xee, o->size);
    const NVNcopyRegion one{0, 0, 1, W, H, 1}, two{0, 0, 1, W, H, 2}, past{W - 4, H - 2, 2, W, H, 1}, last{0, 0, 2, W, H, 1}, first{0, 0, 0, W, H, 1};
    auto cb = app.make_cmdbuf();
    NVNcommandBuffer* c = cb->obj.get();
    api.nvnCommandBufferBeginRecording(c);
    api.nvnCommandBufferSetCopyRowStride(c, static_cast<ptrdiff_t>(row));
    for (int z = 0; z < L; ++z) {
        const NVNcopyRegion r{0, 0, z, W, H, 1};
        api.nvnCommandBufferCopyBufferToTexture(c, in.address + static_cast<uint64_t>(z) * layer_bytes, tex, nullptr, &r, NVN_COPY_FLAGS_NONE);
    }
    api.nvnCommandBufferCopyTextureToBuffer(c, tex, nullptr, nullptr, whole.address, NVN_COPY_FLAGS_NONE);
    api.nvnCommandBufferCopyTextureToBuffer(c, tex, nullptr, &one, second.address, NVN_COPY_FLAGS_NONE);
    api.nvnCommandBufferCopyTextureToBuffer(c, tex, nullptr, &two, turned.address, NVN_COPY_FLAGS_MIRROR_Y_BIT | NVN_COPY_FLAGS_MIRROR_Z_BIT);
    api.nvnCommandBufferCopyTextureToBuffer(c, tex, nullptr, &past, clipped.address, NVN_COPY_FLAGS_NONE);
    api.nvnCommandBufferCopyTextureToTexture(c, tex, nullptr, &last, tex, nullptr, &first, NVN_COPY_FLAGS_NONE);
    api.nvnCommandBufferCopyTextureToBuffer(c, tex, nullptr, &first, moved.address, NVN_COPY_FLAGS_NONE);
    app.end_and_submit(*cb);
    app.finish();
    auto wrong = [&](const App::Buf& o, int layers, auto want) {       // want(x, y, z of the buffer): the word, or 0xeeeeeeee where nothing is written
        int bad = 0;
        for (int z = 0; z < layers; ++z)
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < static_cast<int>(row / 4); ++x) {
                    uint32_t got = 0;
                    std::memcpy(&got, o.ptr + static_cast<uint64_t>(z) * layer_bytes + static_cast<uint64_t>(y) * row + static_cast<uint64_t>(x) * 4, 4);
                    const uint32_t w = x < W ? want(x, y, z) : 0xeeeeeeeeu;
                    if (got != w && !bad++) std::printf("    (%d,%d,%d): %08x, want %08x\n", x, y, z, got, w);
                }
        return bad;
    };
    CHECK_EQ(wrong(whole, L, [&](int x, int y, int z) { return texel(x, y, z); }), 0);
    CHECK_EQ(wrong(second, 1, [&](int x, int y, int) { return texel(x, y, 1); }), 0);
    CHECK_EQ(wrong(turned, 2, [&](int x, int y, int z) { return texel(x, H - 1 - y, 2 - z); }), 0);
    CHECK_EQ(wrong(clipped, 1, [&](int x, int y, int) { return x < 4 && y < 2 ? texel(W - 4 + x, H - 2 + y, 2) : 0xeeeeeeeeu; }), 0);
    CHECK_EQ(wrong(moved, 1, [&](int x, int y, int) { return texel(x, y, 2); }), 0);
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

// Depth-stencil textures in a buffer: the console's packed texels (stencil in the low byte of a D24S8 word), whatever format the image has.
NXTEST(depth_stencil_copies_have_the_console_layout) {
    App app;
    if (!app.init()) { nxtest::skip(app.error.c_str()); return; }
    auto& api = app.api;
    constexpr int W = 37, H = 9;            // odd: the stencil bytes do not fill whole words
    struct F { int format, bytes; bool stencil; } const formats[] = {{NVN_FORMAT_DEPTH24_STENCIL8, 4, true}, {NVN_FORMAT_DEPTH32F_STENCIL8, 8, true},
                                                                     {NVN_FORMAT_DEPTH24, 4, false}, {NVN_FORMAT_DEPTH32F, 4, false},
                                                                     {NVN_FORMAT_DEPTH16, 2, false}, {NVN_FORMAT_STENCIL8, 1, true}};
    for (const F& f : formats) {
        const uint64_t stride = 64 * static_cast<uint64_t>(f.bytes);
        auto t = app.make_texture_2d(f.format, W, H, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
        REQUIRE(t != nullptr);
        App::Buf in = app.make_buffer(stride * H), out = app.make_buffer(stride * H), cleared = app.make_buffer(stride * H);
        std::memset(in.ptr, 0, in.size);
        std::memset(out.ptr, 0xee, out.size);
        std::memset(cleared.ptr, 0xee, cleared.size);
        auto word = [&](int x, int y) -> uint64_t {     // a texel of the input, every bit of it meaningful
            const uint32_t n = static_cast<uint32_t>(y * W + x), d24 = n * 50389u & 0xffffffu, s = (n * 7 + 3) & 0xff;
            const float z = static_cast<float>(n) / 400.0f;
            uint32_t zb;
            std::memcpy(&zb, &z, 4);
            switch (f.format) {
                case NVN_FORMAT_DEPTH24_STENCIL8: return d24 << 8 | s;
                case NVN_FORMAT_DEPTH32F_STENCIL8: return static_cast<uint64_t>(s) << 32 | zb;
                case NVN_FORMAT_DEPTH24: return d24;
                case NVN_FORMAT_DEPTH32F: return zb;
                case NVN_FORMAT_DEPTH16: return n * 197u & 0xffffu;
                default: return s;
            }
        };
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const uint64_t v = word(x, y);
                std::memcpy(in.ptr + static_cast<uint64_t>(y) * stride + static_cast<uint64_t>(x * f.bytes), &v, static_cast<size_t>(f.bytes));
            }
        auto cb = app.make_cmdbuf();
        NVNcommandBuffer* c = cb->obj.get();
        api.nvnCommandBufferBeginRecording(c);
        api.nvnCommandBufferSetCopyRowStride(c, static_cast<ptrdiff_t>(stride));
        const NVNcopyRegion all{0, 0, 0, W, H, 1};
        api.nvnCommandBufferCopyBufferToTexture(c, in.address, t->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
        api.nvnCommandBufferCopyTextureToBuffer(c, t->obj.get(), nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
        nvnapp::set_target(app, c, nullptr, t->obj.get(), W, H);
        api.nvnCommandBufferClearDepthStencil(c, 1.0f, true, 0xa5, f.stencil ? 0xff : 0);
        api.nvnCommandBufferCopyTextureToBuffer(c, t->obj.get(), nullptr, &all, cleared.address, NVN_COPY_FLAGS_NONE);
        app.end_and_submit(*cb);
        app.finish();
        int bad = 0, bad_clear = 0;
        const uint64_t want_clear = f.format == NVN_FORMAT_DEPTH24_STENCIL8 ? 0xffffffa5u : f.format == NVN_FORMAT_DEPTH32F_STENCIL8 ? 0xa53f800000ull :
                                    f.format == NVN_FORMAT_DEPTH24 ? 0xffffffu : f.format == NVN_FORMAT_DEPTH32F ? 0x3f800000u : f.format == NVN_FORMAT_DEPTH16 ? 0xffffu : 0xa5u;
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                uint64_t got = 0, clr = 0;
                const uint64_t at = static_cast<uint64_t>(y) * stride + static_cast<uint64_t>(x * f.bytes);
                std::memcpy(&got, out.ptr + at, static_cast<size_t>(f.bytes));
                std::memcpy(&clr, cleared.ptr + at, static_cast<size_t>(f.bytes));
                if (f.format == NVN_FORMAT_DEPTH24) { got &= 0xffffffu; clr &= 0xffffffu; }     // the top byte has no meaning
                if (got != word(x, y) && !bad++) std::printf("    format %d (%d,%d): %llx, want %llx\n", f.format, x, y, (unsigned long long)got, (unsigned long long)word(x, y));
                if (clr != want_clear && !bad_clear++) std::printf("    format %d cleared: %llx, want %llx\n", f.format, (unsigned long long)clr, (unsigned long long)want_clear);
            }
        CHECK_EQ(bad, 0);
        CHECK_EQ(bad_clear, 0);
        CHECK_EQ(out.ptr[static_cast<size_t>(W * f.bytes)], uint8_t{0xee});       // between the rows nothing is written
    }
    CHECK_EQ(app.validation().errors, 0ull);
    if (!app.validation().first_error.empty()) std::printf("    %s\n", app.validation().first_error.c_str());
}

// A copy that scales a depth-stencil texture has to write both parts. One region for both together writes neither on RADV.
NXTEST(scaled_depth_stencil_copies_write_depth_and_stencil) {
    App app;
    if (!app.init()) { nxtest::skip(app.error.c_str()); return; }
    auto& api = app.api;
    constexpr int W = 16, H = 8;
    constexpr uint64_t in_stride = 128, out_stride = 256;               // 8-byte texels: the depth float, then the stencil in the low byte
    auto small = app.make_texture_2d(NVN_FORMAT_DEPTH32F_STENCIL8, W, H, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    auto big = app.make_texture_2d(NVN_FORMAT_DEPTH32F_STENCIL8, 2 * W, 2 * H, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    REQUIRE(small != nullptr && big != nullptr);
    App::Buf in = app.make_buffer(in_stride * H), out = app.make_buffer(out_stride * 2 * H);
    std::memset(out.ptr, 0xee, out.size);
    auto word = [](int x, int y) {
        const float z = static_cast<float>(y * W + x + 1) / 400.0f;
        uint32_t zb;
        std::memcpy(&zb, &z, 4);
        return static_cast<uint64_t>(static_cast<uint8_t>((y * W + x) * 7 + 3)) << 32 | zb;
    };
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const uint64_t v = word(x, y);
            std::memcpy(in.ptr + static_cast<uint64_t>(y) * in_stride + static_cast<uint64_t>(x) * 8, &v, 8);
        }
    auto cb = app.make_cmdbuf();
    NVNcommandBuffer* c = cb->obj.get();
    const NVNcopyRegion rs{0, 0, 0, W, H, 1}, rb{0, 0, 0, 2 * W, 2 * H, 1};
    api.nvnCommandBufferBeginRecording(c);
    api.nvnCommandBufferSetCopyRowStride(c, static_cast<ptrdiff_t>(in_stride));
    api.nvnCommandBufferCopyBufferToTexture(c, in.address, small->obj.get(), nullptr, &rs, NVN_COPY_FLAGS_NONE);
    api.nvnCommandBufferCopyTextureToTexture(c, small->obj.get(), nullptr, &rs, big->obj.get(), nullptr, &rb, NVN_COPY_FLAGS_NONE);
    api.nvnCommandBufferSetCopyRowStride(c, static_cast<ptrdiff_t>(out_stride));
    api.nvnCommandBufferCopyTextureToBuffer(c, big->obj.get(), nullptr, &rb, out.address, NVN_COPY_FLAGS_NONE);
    // and back down into the small one, turned around left to right
    api.nvnCommandBufferCopyTextureToTexture(c, big->obj.get(), nullptr, &rb, small->obj.get(), nullptr, &rs, NVN_COPY_FLAGS_MIRROR_X_BIT);
    api.nvnCommandBufferSetCopyRowStride(c, static_cast<ptrdiff_t>(in_stride));
    App::Buf back = app.make_buffer(in_stride * H);
    api.nvnCommandBufferCopyTextureToBuffer(c, small->obj.get(), nullptr, &rs, back.address, NVN_COPY_FLAGS_NONE);
    app.end_and_submit(*cb);
    app.finish();
    int bad_depth = 0, bad_stencil = 0, bad_mirrored = 0;
    for (int y = 0; y < 2 * H; ++y)
        for (int x = 0; x < 2 * W; ++x) {
            uint64_t got = 0;
            std::memcpy(&got, out.ptr + static_cast<uint64_t>(y) * out_stride + static_cast<uint64_t>(x) * 8, 8);
            bad_depth += static_cast<uint32_t>(got) != static_cast<uint32_t>(word(x / 2, y / 2));
            bad_stencil += (got >> 32 & 0xff) != word(x / 2, y / 2) >> 32;
        }
    CHECK_EQ(bad_depth, 0);
    CHECK_EQ(bad_stencil, 0);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            uint64_t got = 0;
            std::memcpy(&got, back.ptr + static_cast<uint64_t>(y) * in_stride + static_cast<uint64_t>(x) * 8, 8);
            bad_mirrored += (got & 0xffffffffffull) != word(W - 1 - x, y);
        }
    CHECK_EQ(bad_mirrored, 0);
    check_validation(app);
}

NXTEST(texture_without_memory_gets_its_image_later) {
    App app;
    REQUIRE(app.init());
    auto t = app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    REQUIRE(t != nullptr);
    NVNtexture* tex = t->obj.get();
    const auto red = [&](NVNcommandBuffer* c) { app.api.nvnCommandBufferClearTexture(c, tex, nullptr, nullptr, kRed, NVN_CLEAR_COLOR_MASK_RGBA); };
    const auto want = [](int, int) { return kRedPx; };
    app.present_and_capture(app.acquire(), nullptr);              // the window's own textures exist
    nxrt::gfx::fault_arm(nxrt::gfx::Fault::DeviceMemory, 1, 1000);
    CHECK(wrong_texels(run(app, tex, 0, red), want) != 0);         // no memory anywhere
    nxrt::gfx::fault_disarm_all();
    for (int i = 0; i < 61; ++i) app.present_and_capture(app.acquire(), nullptr);
    CHECK_EQ(wrong_texels(run(app, tex, 0, red), want), size_t(0));
    check_validation(app);
}

// A colour clear covers every slice of a volume target, whether the depth target beside it has one layer or not, and whichever channels it names.
NXTEST(clears_reach_every_slice_of_a_volume) {
    App app;
    REQUIRE(app.init());
    auto& api = app.api;
    auto obj = std::make_unique<NVNtexture>();
    std::memset(obj.get(), 0, sizeof(NVNtexture));
    NVNtextureBuilder b;
    api.nvnTextureBuilderSetDevice(&b, app.device.get());
    api.nvnTextureBuilderSetDefaults(&b);
    api.nvnTextureBuilderSetTarget(&b, NVN_TEXTURE_TARGET_3D);
    api.nvnTextureBuilderSetSize3D(&b, kW, kH, 4);
    api.nvnTextureBuilderSetFormat(&b, NVN_FORMAT_RGBA8);
    const size_t off = app.pool_main->take(api.nvnTextureBuilderGetStorageSize(&b), api.nvnTextureBuilderGetStorageAlignment(&b));
    api.nvnTextureBuilderSetStorage(&b, app.pool_main->obj.get(), static_cast<ptrdiff_t>(off));
    REQUIRE(api.nvnTextureInitialize(obj.get(), &b));
    auto depth = app.make_texture_2d(NVN_FORMAT_DEPTH32F, kW, kH);
    for (const bool with_depth : {true, false})
        for (int slice = 0; slice < 4; ++slice) {
            const App::Buf out = app.make_buffer(kW * kH * 4);
            auto cb = app.make_cmdbuf();
            NVNcommandBuffer* c = cb->obj.get();
            api.nvnCommandBufferBeginRecording(c);
            NVNtexture* targets[] = {obj.get()};
            api.nvnCommandBufferSetRenderTargets(c, 1, targets, nullptr, with_depth ? depth->obj.get() : nullptr, nullptr);
            api.nvnCommandBufferSetViewport(c, 0, 0, kW, kH);
            api.nvnCommandBufferSetScissor(c, 0, 0, kW, kH);
            api.nvnCommandBufferClearColor(c, 0, kRed, NVN_CLEAR_COLOR_MASK_RGBA);
            api.nvnCommandBufferSetScissor(c, kPart.xoffset, kPart.yoffset, kPart.width, kPart.height);
            api.nvnCommandBufferClearColor(c, 0, kBlue, NVN_CLEAR_COLOR_MASK_RGBA);
            api.nvnCommandBufferClearColor(c, 0, kWhite, 0x2);
            api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
            const NVNcopyRegion all{0, 0, slice, kW, kH, 1};
            api.nvnCommandBufferCopyTextureToBuffer(c, obj.get(), nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
            app.end_and_submit(*cb);
            app.finish();
            std::vector<uint32_t> px(kW * kH);
            std::memcpy(px.data(), out.ptr, px.size() * 4);
            CHECK_EQ(wrong_texels(px, [](int x, int y) { return inside(kPart, x, y) ? kBluePx | 0xff00u : kRedPx; }), size_t(0));
        }
    check_validation(app);
}

// Texture to texture with MIRROR_Z: the layers arrive in the opposite order.
NXTEST(texture_copies_of_layers_mirrored) {
    App app;
    REQUIRE(app.init());
    auto& api = app.api;
    constexpr int L = 4;
    std::unique_ptr<NVNtexture> tex[2];
    for (auto& t : tex) {
        t = std::make_unique<NVNtexture>();
        std::memset(t.get(), 0, sizeof(NVNtexture));
        NVNtextureBuilder b;
        api.nvnTextureBuilderSetDevice(&b, app.device.get());
        api.nvnTextureBuilderSetDefaults(&b);
        api.nvnTextureBuilderSetTarget(&b, NVN_TEXTURE_TARGET_2D_ARRAY);
        api.nvnTextureBuilderSetSize3D(&b, kW, kH, L);
        api.nvnTextureBuilderSetFormat(&b, NVN_FORMAT_RGBA8);
        const size_t off = app.pool_main->take(api.nvnTextureBuilderGetStorageSize(&b), api.nvnTextureBuilderGetStorageAlignment(&b));
        api.nvnTextureBuilderSetStorage(&b, app.pool_main->obj.get(), static_cast<ptrdiff_t>(off));
        REQUIRE(api.nvnTextureInitialize(t.get(), &b));
    }
    const NVNcopyRegion all{0, 0, 0, kW, kH, L};
    const float shades[L][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    for (int layer = 0; layer < L; ++layer) {
        const auto px = run(app, tex[1].get(), layer, [&](NVNcommandBuffer* c) {
            for (int z = 0; z < L; ++z) {
                NVNcopyRegion one = all;
                one.zoffset = z;
                one.depth = 1;
                api.nvnCommandBufferClearTexture(c, tex[0].get(), nullptr, &one, shades[z], NVN_CLEAR_COLOR_MASK_RGBA);
            }
            api.nvnCommandBufferCopyTextureToTexture(c, tex[0].get(), nullptr, &all, tex[1].get(), nullptr, &all, NVN_COPY_FLAGS_MIRROR_Z_BIT);
        });
        const uint32_t want = 0xffu << (8 * (L - 1 - layer));
        CHECK_EQ(wrong_texels(px, [want](int, int) { return want; }), size_t(0));
    }
    check_validation(app);
}

// A depth clear that begins a pass sets the target through the load operation; one that a scissor, a mask or a layer keeps from part of it must not.
NXTEST(depth_clears_that_begin_a_pass) {
    App app;
    REQUIRE(app.init());
    auto& api = app.api;
    auto t = app.make_texture_2d(NVN_FORMAT_DEPTH32F, kW, kH), other = app.make_texture_2d(NVN_FORMAT_DEPTH32F, kW, kH), ds = app.make_texture_2d(NVN_FORMAT_DEPTH24_STENCIL8, kW, kH);
    REQUIRE(t && other && ds);
    NVNtexture* tex = t->obj.get();
    const auto target = [&](NVNcommandBuffer* c, NVNtexture* d) {
        api.nvnCommandBufferSetRenderTargets(c, 0, nullptr, nullptr, d, nullptr);
        api.nvnCommandBufferSetScissor(c, 0, 0, kW, kH);
    };
    auto px = run(app, tex, 0, [&](NVNcommandBuffer* c) {
        target(c, tex);
        api.nvnCommandBufferClearDepthStencil(c, 0.25f, 1, 0, 0xff);
        api.nvnCommandBufferClearDepthStencil(c, 0.75f, 1, 0, 0xff);            // the pass is open
    });
    CHECK_EQ(wrong_texels(px, [](int, int) { return 0x3f400000u; }), size_t(0));
    px = run(app, tex, 0, [&](NVNcommandBuffer* c) {
        target(c, tex);
        api.nvnCommandBufferClearDepthStencil(c, 1.0f, 1, 0, 0xff);
        target(c, other->obj.get());
        api.nvnCommandBufferClearDepthStencil(c, 0.0f, 1, 0, 0xff);
        target(c, tex);
        api.nvnCommandBufferSetScissor(c, kPart.xoffset, kPart.yoffset, kPart.width, kPart.height);
        api.nvnCommandBufferClearDepthStencil(c, 0.5f, 1, 0, 0xff);
    });
    // the scissor counts from the lower left or the upper left corner, as the window origin says: compare what is covered
    size_t part = 0, rest = 0;
    for (uint32_t v : px) {
        part += v == 0x3f000000u;
        rest += v == 0x3f800000u;
    }
    CHECK_EQ(part, static_cast<size_t>(kPart.width) * static_cast<size_t>(kPart.height));
    CHECK_EQ(part + rest, px.size());
    // stencil alone, then depth alone: the other one stays
    px = run(app, ds->obj.get(), 0, [&](NVNcommandBuffer* c) {
        target(c, ds->obj.get());
        api.nvnCommandBufferClearDepthStencil(c, 1.0f, 1, 0x11, 0xff);
        target(c, tex);
        api.nvnCommandBufferClearDepthStencil(c, 0.0f, 1, 0, 0xff);
        target(c, ds->obj.get());
        api.nvnCommandBufferClearDepthStencil(c, 0.0f, 0, 0x7e, 0xff);
        target(c, tex);
        api.nvnCommandBufferClearDepthStencil(c, 0.0f, 1, 0, 0xff);
        target(c, ds->obj.get());
        api.nvnCommandBufferClearDepthStencil(c, 0.0f, 1, 0x33, 0);
    });
    size_t good = 0;
    for (uint32_t v : px) good += v == 0x0000007eu || v == 0x7e000000u;
    CHECK_EQ(good, px.size());
    if (good != px.size()) std::printf("    depth-stencil texel %08x\n", px[0]);
    check_validation(app);
}

// A clear of an array of depth layers next to a colour target of one layer, whole and with a part of the stencil: it reaches every layer.
NXTEST(depth_clears_reach_every_layer) {
    App app;
    REQUIRE(app.init());
    auto& api = app.api;
    constexpr int kLayers = 4;
    auto color = app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    auto obj = std::make_unique<NVNtexture>();
    std::memset(obj.get(), 0, sizeof(NVNtexture));
    NVNtextureBuilder b;
    api.nvnTextureBuilderSetDevice(&b, app.device.get());
    api.nvnTextureBuilderSetDefaults(&b);
    api.nvnTextureBuilderSetFlags(&b, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    api.nvnTextureBuilderSetTarget(&b, NVN_TEXTURE_TARGET_2D_ARRAY);
    api.nvnTextureBuilderSetSize3D(&b, kW, kH, kLayers);
    api.nvnTextureBuilderSetFormat(&b, NVN_FORMAT_DEPTH24_STENCIL8);
    const size_t off = app.pool_main->take(api.nvnTextureBuilderGetStorageSize(&b), api.nvnTextureBuilderGetStorageAlignment(&b));
    api.nvnTextureBuilderSetStorage(&b, app.pool_main->obj.get(), static_cast<ptrdiff_t>(off));
    REQUIRE(color && api.nvnTextureInitialize(obj.get(), &b));
    NVNtexture* ds = obj.get();
    for (const bool with_color : {false, true}) {
        for (int layer = 0; layer < kLayers; ++layer) {
            const auto px = run(app, ds, layer, [&](NVNcommandBuffer* c) {
                const NVNtexture* colors[] = {color->obj.get()};
                api.nvnCommandBufferSetScissor(c, 0, 0, kW, kH);
                api.nvnCommandBufferSetRenderTargets(c, with_color ? 1 : 0, with_color ? colors : nullptr, nullptr, ds, nullptr);
                api.nvnCommandBufferClearDepthStencil(c, 0.0f, 1, 0xa5, 0xff);
                api.nvnCommandBufferClearDepthStencil(c, 1.0f, 1, 0x3c, 0x0f);       // depth whole, the low half of the stencil
            });
            const size_t wrong = wrong_texels(px, [](int, int) { return 0xffffffacu; });
            CHECK_EQ(wrong, size_t(0));
            if (wrong) std::printf("    layer %d, %s a colour target: %08x\n", layer, with_color ? "with" : "without", px.empty() ? 0u : px[0]);
        }
    }
    check_validation(app);
}
