// SPDX-License-Identifier: GPL-3.0-or-later
// Texture storage that commands of the GPU write as plain memory (CopyBufferToBuffer over a texture's bytes): the texture shows them, in the order of
// the commands, whether its image was there before or is made after the copy in the same command list. All levels, layers and slices are compared.
#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>

#include "nvn_app.h"
#include "nvn_core.h"
#include "nvn_gpu_internal.h"
#include "nvn_texture_layout.h"
NXTEST_GROUP(gfx_nvn_tex_reload)

using namespace nvnapp;
namespace be = nxrt::nvn::be;

namespace {

struct Shape { const char* name; NVNformat format; NVNtextureTarget target; int w, h, d, levels, flags; };
const Shape kShapes[] = {
    {"RGBA8, one level", NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D, 256, 128, 1, 1, 0},
    {"RGBA8, mip chain", NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D, 100, 60, 1, 7, 0},
    {"R8, odd size, layers", NVN_FORMAT_R8, NVN_TEXTURE_TARGET_2D_ARRAY, 45, 33, 3, 3, 0},
    {"RG8, odd size", NVN_FORMAT_RG8, NVN_TEXTURE_TARGET_2D, 77, 21, 1, 1, 0},
    {"RGBA16F, volume", NVN_FORMAT_RGBA16F, NVN_TEXTURE_TARGET_3D, 40, 24, 13, 3, 0},
    {"BC1, mip chain", NVN_FORMAT_RGBA_DXT1, NVN_TEXTURE_TARGET_2D, 128, 128, 1, 8, 0},
    {"BC7, cube", NVN_FORMAT_BPTC_UNORM, NVN_TEXTURE_TARGET_CUBEMAP, 64, 64, 1, 5, 0},
    {"RGBA32F, layers", NVN_FORMAT_RGBA32F, NVN_TEXTURE_TARGET_2D_ARRAY, 33, 70, 2, 2, 0},
};

struct Made {
    std::unique_ptr<NVNtexture> obj;
    size_t off = 0, size = 0;
    be::TexLayout L;
};

Made make(App& app, const Shape& s) {
    Made m;
    m.obj = std::make_unique<NVNtexture>();
    std::memset(m.obj.get(), 0, sizeof(NVNtexture));
    NVNtextureBuilder b;
    auto& api = app.api;
    api.nvnTextureBuilderSetDevice(&b, app.device.get());
    api.nvnTextureBuilderSetDefaults(&b);
    api.nvnTextureBuilderSetFlags(&b, s.flags);
    api.nvnTextureBuilderSetTarget(&b, s.target);
    if (s.d > 1) api.nvnTextureBuilderSetSize3D(&b, s.w, s.h, s.d);
    else api.nvnTextureBuilderSetSize2D(&b, s.w, s.h);
    api.nvnTextureBuilderSetFormat(&b, s.format);
    api.nvnTextureBuilderSetLevels(&b, s.levels);
    m.size = api.nvnTextureBuilderGetStorageSize(&b);
    m.off = app.pool_main->take(m.size, std::max<size_t>(api.nvnTextureBuilderGetStorageAlignment(&b), 256));
    api.nvnTextureBuilderSetStorage(&b, app.pool_main->obj.get(), static_cast<ptrdiff_t>(m.off));
    if (!api.nvnTextureInitialize(m.obj.get(), &b)) return m;
    m.L = be::compute_texture_layout(be::host_of<be::Texture>(m.obj.get())->b);
    return m;
}

struct Piece { uint32_t level, layer; App::Buf buf; size_t bytes; };

// Records the copy of every level and layer (a volume's slices together) into buffers of their own.
std::vector<Piece> record_read(App& app, NVNcommandBuffer* c, const Made& m, const Shape& s) {
    std::vector<Piece> out;
    for (uint32_t layer = 0; layer < m.L.layers; ++layer)
        for (uint32_t i = 0; i < m.L.levels; ++i) {
            const auto& lv = m.L.layout.levels[i];
            Piece p{i, layer, {}, static_cast<size_t>(lv.blocks_x) * m.L.desc.bytes_per_block * lv.blocks_y * std::max(1u, lv.depth)};
            p.buf = app.make_buffer(p.bytes);
            std::memset(p.buf.ptr, 0xee, p.bytes);
            NVNtextureView v;
            app.api.nvnTextureViewSetDefaults(&v);
            app.api.nvnTextureViewSetLevels(&v, static_cast<int>(i), 1);
            if (s.target != NVN_TEXTURE_TARGET_3D && m.L.layers > 1) app.api.nvnTextureViewSetLayers(&v, static_cast<int>(layer), 1);
            const NVNcopyRegion all{0, 0, 0, static_cast<int>(lv.width), static_cast<int>(lv.height), static_cast<int>(std::max(1u, lv.depth))};
            app.api.nvnCommandBufferCopyTextureToBuffer(c, m.obj.get(), &v, &all, p.buf.address, NVN_COPY_FLAGS_NONE);
            out.push_back(p);
        }
    return out;
}

int wrong_pieces(const std::vector<Piece>& got, const Made& m, const std::vector<uint8_t>& tiled) {
    tegra::TextureDesc d = m.L.desc;
    d.linear_stride_align = 1;
    const tegra::Layout l = tegra::compute_layout(d);
    std::vector<uint8_t> want;
    int bad = 0;
    for (const Piece& p : got) {
        const auto& lv = l.levels[p.level];
        want.assign(p.bytes, 0);
        tegra::untile_level(d, lv, tiled.data() + p.layer * l.tiled_layer_stride + lv.tiled_offset, want.data());
        if (std::memcmp(p.buf.ptr, want.data(), p.bytes) != 0 && !bad++) std::printf("    level %u, layer %u differs\n", p.level, p.layer);
    }
    return bad;
}

std::vector<uint8_t> noise(size_t n, uint32_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(((seed = seed * 1664525u + 1013904223u) >> 24) & 0x3f);     // no float is a NaN
    return v;
}

}  // namespace

NXTEST(a_copy_over_the_storage_of_a_texture_shows) {
    App app;
    REQUIRE(app.init());
    auto& api = app.api;
    const uint64_t base = api.nvnMemoryPoolGetBufferAddress(app.pool_main->obj.get());
    for (const Shape& s : kShapes) {
        Made m = make(app, s);
        REQUIRE(m.L.valid);
        for (const bool used_before : {true, false}) {       // false: a second texture object, whose first use follows the copy
            Made t = used_before ? std::move(m) : make(app, s);
            const std::vector<uint8_t> old = noise(t.size, 7), fresh = noise(t.size, 99);
            std::memcpy(app.pool_main->base() + t.off, old.data(), t.size);
            const App::Buf src = app.make_buffer(t.size);
            std::memcpy(src.ptr, fresh.data(), t.size);
            auto cb = app.make_cmdbuf();
            NVNcommandBuffer* c = cb->obj.get();
            api.nvnCommandBufferBeginRecording(c);
            std::vector<Piece> before;
            if (used_before) before = record_read(app, c, t, s);
            api.nvnCommandBufferCopyBufferToBuffer(c, src.address, base + t.off, t.size, NVN_COPY_FLAGS_NONE);
            api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
            const std::vector<Piece> after = record_read(app, c, t, s);
            app.end_and_submit(*cb);
            app.finish();
            if (used_before) CHECK_EQ(wrong_pieces(before, t, old), 0);
            const int bad = wrong_pieces(after, t, fresh);
            if (bad) std::printf("    %s, %s\n", s.name, used_before ? "in use before" : "first use after the copy");
            CHECK_EQ(bad, 0);
            api.nvnTextureFinalize(t.obj.get());
        }
    }
    const auto v = app.validation();
    CHECK_EQ(v.errors, 0ull);
    if (!v.first_error.empty()) std::printf("    first error: %s\n", v.first_error.c_str());
}

// A copy or a clear of the whole of a one-level texture: its old bytes are not loaded first. One of a part of it: they are.
NXTEST(a_texture_about_to_be_overwritten_is_not_loaded) {
    App app;
    REQUIRE(app.init());
    auto& api = app.api;
    auto& ctr = nxrt::nvn::be::gpu::counters();
    constexpr int W = 128, H = 64;
    const App::Buf src = app.make_buffer(W * H * 4);
    std::memset(src.ptr, 0x22, src.size);
    for (const int kind : {0, 1, 2, 3}) {                 // from a buffer, half of that, ClearTexture, from a texture
        auto t = app.make_texture_2d(NVN_FORMAT_RGBA8, W, H), from = app.make_texture_2d(NVN_FORMAT_RGBA8, W, H);
        REQUIRE(t && from);
        std::memset(t->memory(), 0x11, t->size);
        std::memset(from->memory(), 0x22, from->size);
        const App::Buf out = app.make_buffer(W * H * 4);
        const uint64_t loads = ctr.texture_uploads.load(), saved = ctr.texture_loads_saved.load();
        auto cb = app.make_cmdbuf();
        NVNcommandBuffer* c = cb->obj.get();
        api.nvnCommandBufferBeginRecording(c);
        const NVNcopyRegion all{0, 0, 0, W, H, 1}, half{0, 0, 0, W, H / 2, 1};
        const float grey[4] = {0x22 / 255.0f, 0x22 / 255.0f, 0x22 / 255.0f, 0x22 / 255.0f};
        if (kind < 2) api.nvnCommandBufferCopyBufferToTexture(c, src.address, t->obj.get(), nullptr, kind ? &half : &all, NVN_COPY_FLAGS_NONE);
        else if (kind == 2) api.nvnCommandBufferClearTexture(c, t->obj.get(), nullptr, nullptr, grey, NVN_CLEAR_COLOR_MASK_RGBA);
        else api.nvnCommandBufferCopyTextureToTexture(c, from->obj.get(), nullptr, &all, t->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
        api.nvnCommandBufferCopyTextureToBuffer(c, t->obj.get(), nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
        app.end_and_submit(*cb);
        app.finish();
        CHECK_EQ(ctr.texture_uploads.load() - loads, kind == 1 || kind == 3 ? 1ull : 0ull);      // 3: the texture it comes from
        CHECK_EQ(ctr.texture_loads_saved.load() - saved, kind == 1 ? 0ull : 1ull);
        int bad = 0;
        for (size_t i = 0; i < out.size && i < W * H * 4; ++i) bad += out.ptr[i] != (kind == 1 && i >= W * H * 2 ? 0x11 : 0x22);
        CHECK_EQ(bad, 0);
    }
    const auto v = app.validation();
    CHECK_EQ(v.errors, 0ull);
    if (!v.first_error.empty()) std::printf("    first error: %s\n", v.first_error.c_str());
}
