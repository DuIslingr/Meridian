// SPDX-License-Identifier: GPL-3.0-or-later
// XC3's brightness histogram: two compute shaders of shd_post count the pixels of a picture into a 12x1 image, one cell per brightness
// range, with an image atomic (SURED). Real shaders of the game; skipped when that data is not on this machine.
#include <cstdio>
#include <cstring>
#include <vector>

#include "nvn_app.h"
#include "nvn_shaders.h"
NXTEST_GROUP(gfx_nvn_histogram)

using namespace nvnapp;

namespace {

constexpr int kW = 20, kH = 10, kCells = 12;   // two work groups of 16x16: the second reaches past the picture

// `with_depth`: the second shader, which leaves out the pixels whose value in another picture is 8160 or more
void count_pixels(const char* hash, bool with_depth) {
    if (!real_data_available()) { nxtest::skip("shader corpus / cache not found"); return; }
    App app;
    App::Opts o;
    o.width = 64;
    o.height = 48;
    REQUIRE(app.init(o));
    App::ShaderBlob cs;
    REQUIRE(App::load_shader(hash, &cs));
    if (!nxrt::nvn::be::shader_cache().find(cs.code.data(), cs.control.data())) { nxtest::skip("not in the shader cache, no converter"); app.shutdown(); return; }
    auto prog = app.make_program({&cs});
    REQUIRE(prog != nullptr);
    auto& api = app.api;

    std::vector<float> light(kW * kH), depth(kW * kH);
    std::vector<uint32_t> want(kCells, 0);
    for (int i = 0; i < kW * kH; ++i) {
        light[i] = static_cast<float>((i * 7) % 130) / 10.0f;         // 0 to 12.9; the ranges start at 0, 1, ... 11
        depth[i] = i % 5 ? 100.0f : 8160.0f;
        if (with_depth && depth[i] >= 8160.0f) continue;
        want[light[i] < 11.0f ? static_cast<int>(light[i]) : 0]++;    // in no range: the first cell
    }
    std::vector<float> c3(kCells * 4, 0.0f);
    for (int i = 0; i < kCells; ++i) c3[i * 4] = static_cast<float>(i), c3[i * 4 + 1] = static_cast<float>(i + 1);   // x: from, y: to

    auto t_light = app.make_texture_2d(NVN_FORMAT_R32F, kW, kH), t_depth = app.make_texture_2d(NVN_FORMAT_R32F, kW, kH);
    auto t_cells = app.make_texture_2d(NVN_FORMAT_R32UI, kCells, 1, NVN_TEXTURE_FLAGS_IMAGE);
    REQUIRE(t_light && t_depth && t_cells);
    api.nvnTexturePoolRegisterImage(app.tex_pool.get(), t_cells->id, t_cells->obj.get(), nullptr);
    const int smp = app.make_nearest_sampler();
    const std::vector<uint32_t> zero(kCells, 0);
    App::Buf b_light = app.make_buffer(light.size() * 4, light.data()), b_depth = app.make_buffer(depth.size() * 4, depth.data());
    App::Buf b_zero = app.make_buffer(kCells * 4, zero.data()), b_out = app.make_buffer(4096), b_c3 = app.make_buffer(c3.size() * 4, c3.data());

    auto cb = app.make_cmdbuf();
    REQUIRE(cb != nullptr);
    NVNcommandBuffer* c = cb->obj.get();
    api.nvnCommandBufferBeginRecording(c);
    api.nvnCommandBufferSetTexturePool(c, app.tex_pool.get());
    api.nvnCommandBufferSetSamplerPool(c, app.smp_pool.get());
    auto upload = [&](const App::Buf& from, NVNtexture* to, int w, int h) {
        const NVNcopyRegion r{0, 0, 0, w, h, 1};
        api.nvnCommandBufferCopyBufferToTexture(c, from.address, to, nullptr, &r, NVN_COPY_FLAGS_NONE);
    };
    upload(b_light, t_light->obj.get(), kW, kH);
    upload(b_depth, t_depth->obj.get(), kW, kH);
    upload(b_zero, t_cells->obj.get(), kCells, 1);
    api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
    api.nvnCommandBufferBindProgram(c, prog.get(), NVN_SHADER_STAGE_COMPUTE_BIT);
    api.nvnCommandBufferBindUniformBuffer(c, NVN_SHADER_STAGE_COMPUTE, 0, b_c3.address, b_c3.size);
    api.nvnCommandBufferBindTexture(c, NVN_SHADER_STAGE_COMPUTE, 0, app.texture_handle(t_light->id, smp));
    if (with_depth) api.nvnCommandBufferBindTexture(c, NVN_SHADER_STAGE_COMPUTE, 1, app.texture_handle(t_depth->id, smp));
    api.nvnCommandBufferBindImage(c, NVN_SHADER_STAGE_COMPUTE, 0, api.nvnDeviceGetImageHandle(app.device.get(), t_cells->id));
    api.nvnCommandBufferDispatchCompute(c, 2, 1, 1);
    api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
    const NVNcopyRegion all{0, 0, 0, kCells, 1, 1};
    api.nvnCommandBufferCopyTextureToBuffer(c, t_cells->obj.get(), nullptr, &all, b_out.address, NVN_COPY_FLAGS_NONE);
    app.end_and_submit(*cb);
    app.finish();

    std::vector<uint32_t> got(kCells);
    std::memcpy(got.data(), b_out.ptr, kCells * 4);
    for (int i = 0; i < kCells; ++i) CHECK_EQ(got[i], want[i]);
    std::printf("    cells:");
    for (uint32_t n : got) std::printf(" %u", n);
    std::printf("\n");
    app.shutdown();
}

}  // namespace

NXTEST(pixels_are_counted_by_brightness) { count_pixels("5f722ce1044057c7", false); }
NXTEST(far_pixels_are_left_out) { count_pixels("be38679c314933f6", true); }
