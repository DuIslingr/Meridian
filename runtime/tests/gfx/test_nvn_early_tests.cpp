// SPDX-License-Identifier: GPL-3.0-or-later
// A fragment shader whose control section asks for early tests: a fragment that the depth test rejects stores nothing into an image.
#include <cstring>
#include <vector>

#include "nvn_app.h"
#include "nvn_pipeline.h"
#include "synth_shader.h"
NXTEST_GROUP(gfx_nvn_early_tests)

using namespace nvnapp;

NXTEST(rejected_fragments_store_nothing) {
    constexpr int kW = 32, kH = 16;
    const App::ShaderBlob *vs = synth("screen.vert"), *plain = synth("image_store.frag");
    if (!vs || !plain) { nxtest::skip("a shader cache of this machine is configured"); return; }
    App::ShaderBlob fs = *plain;
    CHECK(!nxrt::nvn::be::read_control(fs.control.data()).early_tests);
    fs.control[0x718] = 1;
    App app;
    if (!app.init()) { nxtest::skip(app.error.c_str()); return; }
    nxrt::nvn::be::ShaderInfo info;
    info.control = nxrt::nvn::be::read_control(fs.control.data());
    info.stage = nxrt::nvn::be::ShaderStage::Fragment;
    if (nxrt::nvn::be::gpu::program_early_tests(info) == nxrt::nvn::be::gpu::EarlyTests::Off) { nxtest::skip("this driver does not get early tests"); return; }
    auto& api = app.api;
    auto prog = app.make_program({vs, &fs});
    auto color = app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH), depth = app.make_texture_2d(NVN_FORMAT_DEPTH32F, kW, kH, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    auto img = app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH, NVN_TEXTURE_FLAGS_IMAGE, 1, false);
    api.nvnTexturePoolRegisterImage(app.tex_pool.get(), 300, img->obj.get(), nullptr);
    const App::Buf red = app.make_buffer(256), out = app.make_buffer(kW * kH * 4), start = app.make_buffer(kW * kH * 4);
    const float v[4] = {1, 0, 0, 1};
    std::memcpy(red.ptr, v, sizeof v);
    std::memset(start.ptr, 0x55, kW * kH * 4);
    const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
    for (const bool pass : {false, true}) {
        auto cb = app.make_cmdbuf();
        NVNcommandBuffer* c = cb->obj.get();
        api.nvnCommandBufferBeginRecording(c);
        api.nvnCommandBufferSetTexturePool(c, app.tex_pool.get());
        api.nvnCommandBufferSetSamplerPool(c, app.smp_pool.get());
        default_states(app, c);
        api.nvnCommandBufferCopyBufferToTexture(c, start.address, img->obj.get(), nullptr, &all, NVN_COPY_FLAGS_NONE);
        api.nvnCommandBufferBindProgram(c, prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
        api.nvnCommandBufferBindImage(c, NVN_SHADER_STAGE_FRAGMENT, 0, api.nvnDeviceGetImageHandle(app.device.get(), 300));
        api.nvnCommandBufferBindUniformBuffer(c, NVN_SHADER_STAGE_FRAGMENT, 0, red.address, 256);
        set_target(app, c, color->obj.get(), depth->obj.get(), kW, kH);
        api.nvnCommandBufferClearDepthStencil(c, 0.5f, 1, 0, 0);
        NVNdepthStencilState ds;
        api.nvnDepthStencilStateSetDefaults(&ds);
        api.nvnDepthStencilStateSetDepthTestEnable(&ds, 1);
        api.nvnDepthStencilStateSetDepthFunc(&ds, pass ? NVN_DEPTH_FUNC_ALWAYS : NVN_DEPTH_FUNC_NEVER);
        api.nvnCommandBufferBindDepthStencilState(c, &ds);
        api.nvnCommandBufferDrawArrays(c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_FRAGMENTS_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
        api.nvnCommandBufferCopyTextureToBuffer(c, img->obj.get(), nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
        app.end_and_submit(*cb);
        app.finish();
        size_t other = 0;
        for (int i = 0; i < kW * kH; ++i) {
            uint32_t px;
            std::memcpy(&px, out.ptr + 4 * i, 4);
            other += px != (pass ? 0xff0000ffu : 0x55555555u);
        }
        CHECK_EQ(other, size_t{0});
    }
    CHECK_EQ(app.validation().errors, 0ull);
}

// Early tests in a shader that cuts pixels out: what is behind the holes is still drawn, so no depth may stay there.
NXTEST(holes_leave_no_depth) {
    constexpr int kW = 32, kH = 16;
    const App::ShaderBlob *vs = synth("screen.vert"), *plain = synth("cut.frag"), *flat = synth("flat_color.frag");
    if (!vs || !plain || !flat) { nxtest::skip("a shader cache of this machine is configured"); return; }
    App::ShaderBlob fs = *plain;
    fs.control[0x718] = 1;
    App app;
    if (!app.init()) { nxtest::skip(app.error.c_str()); return; }
    auto& api = app.api;
    auto cut = app.make_program({vs, &fs}), whole = app.make_program({vs, flat});
    auto color = app.make_texture_2d(NVN_FORMAT_RGBA8, kW, kH), depth = app.make_texture_2d(NVN_FORMAT_DEPTH32F, kW, kH, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1}, black[4] = {};
    const App::Buf front = app.make_buffer(256), back = app.make_buffer(256), out = app.make_buffer(kW * kH * 4);
    std::memcpy(front.ptr, red, sizeof red);
    std::memcpy(back.ptr, green, sizeof green);
    auto cb = app.make_cmdbuf();
    NVNcommandBuffer* c = cb->obj.get();
    api.nvnCommandBufferBeginRecording(c);
    api.nvnCommandBufferSetTexturePool(c, app.tex_pool.get());
    api.nvnCommandBufferSetSamplerPool(c, app.smp_pool.get());
    default_states(app, c);
    set_target(app, c, color->obj.get(), depth->obj.get(), kW, kH);
    api.nvnCommandBufferClearColor(c, 0, black, NVN_CLEAR_COLOR_MASK_RGBA);
    api.nvnCommandBufferClearDepthStencil(c, 1.0f, 1, 0, 0);
    NVNdepthStencilState ds;
    api.nvnDepthStencilStateSetDefaults(&ds);
    api.nvnDepthStencilStateSetDepthTestEnable(&ds, 1);
    api.nvnDepthStencilStateSetDepthWriteEnable(&ds, 1);
    api.nvnDepthStencilStateSetDepthFunc(&ds, NVN_DEPTH_FUNC_LESS);
    api.nvnCommandBufferBindDepthStencilState(c, &ds);
    for (const bool holes : {true, false}) {
        api.nvnCommandBufferBindProgram(c, (holes ? cut : whole).get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
        api.nvnCommandBufferBindUniformBuffer(c, NVN_SHADER_STAGE_FRAGMENT, 0, holes ? front.address : back.address, 256);
        api.nvnCommandBufferDrawArrays(c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);      // both at the same depth
    }
    const NVNcopyRegion all{0, 0, 0, kW, kH, 1};
    api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_FRAGMENTS_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT);
    api.nvnCommandBufferCopyTextureToBuffer(c, color->obj.get(), nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
    app.end_and_submit(*cb);
    app.finish();
    size_t hidden = 0, other = 0;
    for (int i = 0; i < kW * kH; ++i) {
        uint32_t px;
        std::memcpy(&px, out.ptr + 4 * i, 4);
        hidden += i % kW < 16 && px != 0xff00ff00u;
        other += i % kW >= 16 && px != 0xff0000ffu;
    }
    CHECK_EQ(hidden, size_t{0});
    CHECK_EQ(other, size_t{0});
    CHECK_EQ(app.validation().errors, 0ull);
}
