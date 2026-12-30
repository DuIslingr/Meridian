// SPDX-License-Identifier: GPL-3.0-or-later
// Virtual memory pools on the GPU (nvnMemoryPoolMapVirtual): buffer addresses in commands reach the memory behind them, also over several pieces, and a
// page that a copy filled through one texture shows in the next one it is mapped into.
#include <cstdio>
#include <cstring>
#include <vector>

#include "nvn_app.h"
#include "nvn_core.h"
#include "nvn_gpu_internal.h"
#include "nvn_texture_layout.h"
#include "synth_shader.h"
NXTEST_GROUP(gfx_nvn_virtual)

using namespace nvnapp;
namespace be = nxrt::nvn::be;

namespace {

constexpr size_t kPage = 0x10000;

struct Request { uint64_t pool; int64_t from, at; uint64_t size; int32_t storage_class, pad; };

struct FinalizeTexture {
    App* app = nullptr;
    void operator()(NVNtexture* t) const {
        app->api.nvnTextureFinalize(t);
        delete t;
    }
};
using TexturePtr = std::unique_ptr<NVNtexture, FinalizeTexture>;

struct Virtual {
    App app;
    bool have_pool = false;
    ~Virtual() {
        if (have_pool) app.api.nvnMemoryPoolFinalize(&pool);
    }
    NVNmemoryPool pool;
    uint64_t base = 0;
    size_t pages = 0;               // the physical pages, one after the other in the main pool
    bool init(size_t virtual_pages, size_t physical_pages) {
        synth("attr.vert");         // the shader cache is opened by the first device
        if (!app.init()) return false;
        std::memset(&pool, 0, sizeof pool);
        NVNmemoryPoolBuilder b;
        app.api.nvnMemoryPoolBuilderSetDevice(&b, app.device.get());
        app.api.nvnMemoryPoolBuilderSetDefaults(&b);
        app.api.nvnMemoryPoolBuilderSetStorage(&b, nullptr, virtual_pages * kPage);
        app.api.nvnMemoryPoolBuilderSetFlags(&b, NVN_MEMORY_POOL_FLAGS_VIRTUAL);
        if (!app.api.nvnMemoryPoolInitialize(&pool, &b)) return false;
        have_pool = true;
        base = app.api.nvnMemoryPoolGetBufferAddress(&pool);
        pages = app.pool_main->take(physical_pages * kPage, kPage);
        std::memset(page(0), 0, physical_pages * kPage);
        return true;
    }
    uint8_t* page(size_t i) { return app.pool_main->base() + pages + i * kPage; }
    void map(size_t at, int physical) {     // -1: nothing
        const Request r{physical < 0 ? 0 : reinterpret_cast<uint64_t>(app.pool_main->obj.get()), physical < 0 ? 0 : static_cast<int64_t>(pages + static_cast<size_t>(physical) * kPage),
                        static_cast<int64_t>(at * kPage), kPage, 0, 0};
        CHECK(app.api.nvnMemoryPoolMapVirtual(&pool, 1, reinterpret_cast<const NVNmappingRequest*>(&r)) != 0);
    }
    TexturePtr texture(size_t at, int w, int h, NVNformat f = NVN_FORMAT_RGBA8) {
        auto t = std::make_unique<NVNtexture>();
        std::memset(t.get(), 0, sizeof(NVNtexture));
        NVNtextureBuilder b;
        app.api.nvnTextureBuilderSetDevice(&b, app.device.get());
        app.api.nvnTextureBuilderSetDefaults(&b);
        app.api.nvnTextureBuilderSetTarget(&b, NVN_TEXTURE_TARGET_2D);
        app.api.nvnTextureBuilderSetSize2D(&b, w, h);
        app.api.nvnTextureBuilderSetFormat(&b, f);
        app.api.nvnTextureBuilderSetStorage(&b, &pool, static_cast<ptrdiff_t>(at * kPage));
        if (!app.api.nvnTextureInitialize(t.get(), &b)) return nullptr;
        return TexturePtr(t.release(), {&app});
    }
    template <class Fn>
    void run(Fn&& f) {
        auto cb = app.make_cmdbuf();
        app.api.nvnCommandBufferBeginRecording(cb->obj.get());
        f(cb->obj.get());
        app.end_and_submit(*cb);
        app.finish();
    }
    void valid() {
        const auto v = app.validation();
        CHECK_EQ(v.errors, 0ull);
        if (!v.first_error.empty()) std::printf("    first error: %s\n", v.first_error.c_str());
    }
};

void fill(uint8_t* p, size_t n, uint32_t seed) {
    for (size_t i = 0; i < n; ++i) p[i] = static_cast<uint8_t>((seed = seed * 1664525u + 1013904223u) >> 24);
}

}  // namespace

NXTEST(buffer_addresses_reach_the_mapped_memory) {
    Virtual v;
    REQUIRE(v.init(16, 8));
    auto& api = v.app.api;
    for (int i = 0; i < 8; ++i) fill(v.page(static_cast<size_t>(i)), kPage, 11u + static_cast<uint32_t>(i));
    const std::vector<uint8_t> p1(v.page(1), v.page(1) + kPage), p5(v.page(5), v.page(5) + kPage);
    v.map(0, 1);
    v.map(1, 5);
    const App::Buf one = v.app.make_buffer(1024), two = v.app.make_buffer(4096), src = v.app.make_buffer(4096);
    fill(src.ptr, 4096, 77);
    v.run([&](NVNcommandBuffer* c) {
        api.nvnCommandBufferCopyBufferToBuffer(c, v.base + 0x100, one.address, 1024, NVN_COPY_FLAGS_NONE);
        api.nvnCommandBufferCopyBufferToBuffer(c, v.base + kPage - 2048, two.address, 4096, NVN_COPY_FLAGS_NONE);      // over two pieces
    });
    CHECK(std::memcmp(one.ptr, p1.data() + 0x100, 1024) == 0);
    CHECK(std::memcmp(two.ptr, p1.data() + kPage - 2048, 2048) == 0);
    CHECK(std::memcmp(two.ptr + 2048, p5.data(), 2048) == 0);
    v.map(0, 2);
    v.run([&](NVNcommandBuffer* c) {
        api.nvnCommandBufferCopyBufferToBuffer(c, src.address, v.base + kPage - 2048, 4096, NVN_COPY_FLAGS_NONE);
        api.nvnCommandBufferClearBuffer(c, v.base + 0x400, 0x100, 0x5a5a5a5a);
    });
    CHECK(std::memcmp(v.page(2) + kPage - 2048, src.ptr, 2048) == 0);
    CHECK(std::memcmp(v.page(5), src.ptr + 2048, 2048) == 0);
    CHECK(std::memcmp(v.page(1), p1.data(), kPage) == 0);              // the page mapped there before
    CHECK_EQ(int(v.page(2)[0x4ff]), 0x5a);
    v.valid();
}

// 128 x 128 RGBA8 is one page, 256 x 256 four of them (blocks of 128 x 128 texels, 2 x 2).
NXTEST(a_page_filled_through_one_texture_shows_in_the_next) {
    Virtual v;
    REQUIRE(v.init(64, 8));
    auto& api = v.app.api;
    auto small = v.texture(0, 128, 128), large = v.texture(16, 256, 256);
    REQUIRE(small && large);
    const be::TexLayout L = be::compute_texture_layout(be::host_of<be::Texture>(large.get())->b);
    CHECK_EQ(L.storage_size, uint64_t(4 * kPage));
    const App::Buf src = v.app.make_buffer(kPage * 4), got = v.app.make_buffer(kPage * 4);
    fill(src.ptr, kPage * 4, 5);
    const NVNcopyRegion all_small{0, 0, 0, 128, 128, 1}, all_large{0, 0, 0, 256, 256, 1};
    v.map(17, 6);                                       // something else in the large one first
    v.run([&](NVNcommandBuffer* c) { api.nvnCommandBufferCopyTextureToBuffer(c, large.get(), nullptr, &all_large, got.address, NVN_COPY_FLAGS_NONE); });
    for (int i = 0; i < 4; ++i) {                       // each page is filled through the small texture
        v.map(0, i);
        v.run([&](NVNcommandBuffer* c) {
            api.nvnCommandBufferCopyBufferToTexture(c, src.address + static_cast<uint64_t>(i) * kPage, small.get(), nullptr, &all_small, NVN_COPY_FLAGS_NONE);
        });
    }
    v.map(0, -1);
    const int order[4] = {2, 0, 3, 1};
    for (size_t i = 0; i < 4; ++i) v.map(16 + i, order[i]);
    v.run([&](NVNcommandBuffer* c) { api.nvnCommandBufferCopyTextureToBuffer(c, large.get(), nullptr, &all_large, got.address, NVN_COPY_FLAGS_NONE); });
    // a page of the large texture holds the texels at (blocks across) * 128, (blocks down) * 128, laid out as in the small one
    int bad = 0;
    for (int i = 0; i < 4; ++i)
        for (int y = 0; y < 128; ++y) {
            const uint8_t* want = src.ptr + static_cast<size_t>(order[i]) * kPage + static_cast<size_t>(y) * 512;
            const uint8_t* have = got.ptr + (static_cast<size_t>(i / 2 * 128 + y) * 256 + static_cast<size_t>(i % 2) * 128) * 4;
            if (std::memcmp(want, have, 512) != 0 && !bad++) std::printf("    page %d, row %d differs\n", i, y);
        }
    CHECK_EQ(bad, 0);
    v.valid();
}

NXTEST(a_part_of_a_page_leaves_the_rest_alone) {
    Virtual v;
    REQUIRE(v.init(64, 8));
    auto& api = v.app.api;
    auto t = v.texture(0, 256, 256);
    REQUIRE(t != nullptr);
    const be::TexLayout L = be::compute_texture_layout(be::host_of<be::Texture>(t.get())->b);
    for (size_t i = 0; i < 4; ++i) v.map(i, static_cast<int>(7 - i));
    for (size_t i = 4; i < 8; ++i) fill(v.page(i), kPage, 40u + static_cast<uint32_t>(i));
    std::vector<uint8_t> tiled(4 * kPage), rows(256 * 256 * 4);
    for (size_t i = 0; i < 4; ++i) std::memcpy(&tiled[i * kPage], v.page(7 - i), kPage);
    tegra::TextureDesc d = L.desc;
    d.linear_stride_align = 1;
    const tegra::Layout l = tegra::compute_layout(d);
    tegra::untile_level(d, l.levels[0], tiled.data(), rows.data());
    const App::Buf src = v.app.make_buffer(99 * 61 * 4), got = v.app.make_buffer(256 * 256 * 4);
    fill(src.ptr, 99 * 61 * 4, 3);
    const NVNcopyRegion part{77, 101, 0, 99, 61, 1}, all{0, 0, 0, 256, 256, 1};
    v.run([&](NVNcommandBuffer* c) {
        api.nvnCommandBufferCopyBufferToTexture(c, src.address, t.get(), nullptr, &part, NVN_COPY_FLAGS_NONE);
        api.nvnCommandBufferCopyTextureToBuffer(c, t.get(), nullptr, &all, got.address, NVN_COPY_FLAGS_NONE);
    });
    for (int y = 0; y < 61; ++y) std::memcpy(&rows[static_cast<size_t>((101 + y) * 256 + 77) * 4], src.ptr + y * 99 * 4, 99 * 4);
    CHECK(std::memcmp(got.ptr, rows.data(), rows.size()) == 0);        // the image
    std::vector<uint8_t> back(rows.size());
    for (size_t i = 0; i < 4; ++i) std::memcpy(&tiled[i * kPage], v.page(7 - i), kPage);
    tegra::untile_level(d, l.levels[0], tiled.data(), back.data());
    CHECK(back == rows);                                               // the memory
    v.valid();
}

NXTEST(mapping_the_same_page_again_keeps_what_was_drawn) {
    Virtual v;
    REQUIRE(v.init(16, 2));
    auto& api = v.app.api;
    auto t = v.texture(0, 128, 128);
    REQUIRE(t != nullptr);
    v.map(0, 0);
    const App::Buf got = v.app.make_buffer(kPage);
    const NVNcopyRegion all{0, 0, 0, 128, 128, 1};
    const uint32_t red[4] = {0x3f800000u, 0, 0, 0x3f800000u};
    v.run([&](NVNcommandBuffer* c) {
        NVNtexture* targets[] = {t.get()};
        api.nvnCommandBufferSetRenderTargets(c, 1, targets, nullptr, nullptr, nullptr);
        api.nvnCommandBufferSetScissor(c, 0, 0, 128, 128);
        api.nvnCommandBufferClearColor(c, 0, reinterpret_cast<const float*>(red), NVN_CLEAR_COLOR_MASK_RGBA);
    });
    v.map(0, 0);
    v.run([&](NVNcommandBuffer* c) { api.nvnCommandBufferCopyTextureToBuffer(c, t.get(), nullptr, &all, got.address, NVN_COPY_FLAGS_NONE); });
    uint32_t px = 0;
    std::memcpy(&px, got.ptr + kPage / 2, 4);
    CHECK_EQ(px, 0xff0000ffu);
    fill(v.page(1), kPage, 9);                                         // other memory does replace it
    v.map(0, 1);
    v.run([&](NVNcommandBuffer* c) { api.nvnCommandBufferCopyTextureToBuffer(c, t.get(), nullptr, &all, got.address, NVN_COPY_FLAGS_NONE); });
    std::memcpy(&px, got.ptr, 4);
    CHECK(std::memcmp(got.ptr, v.page(1), 16) == 0);
    v.valid();
}

// Indices on both sides of the border between two pieces: the triangle that covers the target stands behind it.
NXTEST(indices_in_two_pieces) {
    if (!synth("attr.vert") || !synth("varying.frag")) { nxtest::skip("a shader cache of this machine is configured"); return; }
    Virtual v;
    REQUIRE(v.init(16, 8));
    auto& api = v.app.api;
    auto prog = v.app.make_program({synth("attr.vert"), synth("varying.frag")});
    REQUIRE(prog != nullptr);
    v.map(0, 1);
    v.map(1, 5);
    struct V { float x, y; uint32_t color; };
    const V verts[4] = {{-1, -1, 0xff00ff00u}, {3, -1, 0xff00ff00u}, {-1, 3, 0xff00ff00u}, {-1, 3, 0xff00ff00u}};
    const App::Buf vb = v.app.make_buffer(sizeof verts, verts);
    constexpr int kW = 16, kH = 16;
    auto t = v.app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH);
    struct Case { const char* what; NVNdrawPrimitive prim; NVNindexType type; int size, first, count; };      // `first` indices stand before the border
    for (const Case& k : {Case{"16-bit triangles", NVN_DRAW_PRIMITIVE_TRIANGLES, NVN_INDEX_TYPE_UNSIGNED_SHORT, 2, 3, 6},
                          Case{"32-bit triangles", NVN_DRAW_PRIMITIVE_TRIANGLES, NVN_INDEX_TYPE_UNSIGNED_INT, 4, 3, 6},
                          Case{"16-bit quads", NVN_DRAW_PRIMITIVE_QUADS, NVN_INDEX_TYPE_UNSIGNED_SHORT, 2, 4, 8}}) {
        for (int i = 0; i < k.count; ++i) {
            const uint32_t index = i < k.first ? 0 : static_cast<uint32_t>(i - k.first);
            std::memcpy(i < k.first ? v.page(1) + kPage - static_cast<size_t>((k.first - i) * k.size) : v.page(5) + static_cast<size_t>((i - k.first) * k.size), &index, static_cast<size_t>(k.size));
        }
        const App::Buf out = v.app.make_buffer(kW * kH * 4);
        v.run([&](NVNcommandBuffer* c) {
            NVNtexture* target = t->obj.get();
            api.nvnCommandBufferSetRenderTargets(c, 1, &target, nullptr, nullptr, nullptr);
            api.nvnCommandBufferSetViewport(c, 0, 0, kW, kH);
            api.nvnCommandBufferSetScissor(c, 0, 0, kW, kH);
            default_states(v.app, c);
            const float black[4] = {0, 0, 0, 1};
            api.nvnCommandBufferClearColor(c, 0, black, NVN_CLEAR_COLOR_MASK_RGBA);
            api.nvnCommandBufferBindProgram(c, prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
            NVNvertexAttribState a[2];
            for (int i = 0; i < 2; ++i) {
                api.nvnVertexAttribStateSetDefaults(&a[i]);
                api.nvnVertexAttribStateSetFormat(&a[i], i ? NVN_FORMAT_RGBA8 : NVN_FORMAT_RG32F, i ? 8 : 0);
            }
            NVNvertexStreamState st;
            api.nvnVertexStreamStateSetDefaults(&st);
            api.nvnVertexStreamStateSetStride(&st, sizeof(V));
            api.nvnCommandBufferBindVertexAttribState(c, 2, a);
            api.nvnCommandBufferBindVertexStreamState(c, 1, &st);
            api.nvnCommandBufferBindVertexBuffer(c, 0, vb.address, vb.size);
            api.nvnCommandBufferDrawElements(c, k.prim, k.type, k.count, v.base + kPage - static_cast<size_t>(k.first * k.size));
            api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
            const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
            api.nvnCommandBufferCopyTextureToBuffer(c, target, nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
        });
        uint32_t px;
        std::memcpy(&px, out.ptr + (kW * 4 + 5) * 4, 4);
        CHECK_EQ(px, 0xff00ff00u);
        if (px != 0xff00ff00u) std::printf("    %s\n", k.what);
    }
    v.valid();
}
