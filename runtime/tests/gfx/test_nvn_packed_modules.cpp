// SPDX-License-Identifier: GPL-3.0-or-later
// [nvn] keep_shader_modules = false: draws and dispatches whose shader modules exist only while a pipeline is made.
#include "compute_cases.h"
#include "nxrt/gauge.h"
NXTEST_GROUP(gfx_nvn_packed_modules)

using namespace nvnapp;

namespace {
int64_t gauge(const char* name) {
    for (const auto& [n, v] : nxrt::gauge_read_all())
        if (n == name) return v;
    return -1;
}
}  // namespace

NXTEST(pipelines_are_made_from_packed_words) {
    nxrt::config_set("nvn", "keep_shader_modules", "0");
    const App::ShaderBlob *vs = synth("screen.vert"), *fs = synth("flat_color.frag");
    if (!vs || !fs) { nxtest::skip("no synthetic shaders"); return; }
    {
        App app;
        if (!app.init()) { nxtest::skip(app.error.c_str()); return; }
        auto& api = app.api;
        auto prog = app.make_program({vs, fs});
        auto cb = app.make_cmdbuf();
        NVNcommandBuffer* c = cb->obj.get();
        const App::Buf u = app.make_buffer(256), out = app.make_buffer(2 * 16 * 16 * 4);
        const float white[4] = {1, 1, 1, 1};
        std::memcpy(u.ptr, white, sizeof white);
        api.nvnCommandBufferBeginRecording(c);
        default_states(app, c);
        api.nvnCommandBufferBindProgram(c, prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
        // Two target formats: two pipelines from the same modules.
        auto a = app.make_texture_2d(NVN_FORMAT_RGBA8, 16, 16), b = app.make_texture_2d(NVN_FORMAT_R32F, 16, 16);
        const NVNcopyRegion all{0, 0, 0, 16, 16, 1};
        int i = 0;
        for (auto* t : {&a, &b}) {
            set_target(app, c, (*t)->obj.get(), nullptr, 16, 16);
            const float black[4] = {0, 0, 0, 0};
            api.nvnCommandBufferClearColor(c, 0, black, NVN_CLEAR_COLOR_MASK_RGBA);
            api.nvnCommandBufferBindUniformBuffer(c, NVN_SHADER_STAGE_FRAGMENT, 0, u.address, 256);
            api.nvnCommandBufferDrawArrays(c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
            api.nvnCommandBufferCopyTextureToBuffer(c, (*t)->obj.get(), nullptr, &all, out.address + 1024 * i++, NVN_COPY_FLAGS_NONE);
        }
        app.end_and_submit(*cb);
        app.finish();
        uint32_t px[2];
        std::memcpy(&px[0], out.ptr, 4);
        std::memcpy(&px[1], out.ptr + 1024, 4);
        CHECK_EQ(px[0], 0xffffffffu);
        CHECK_EQ(px[1], 0x3f800000u);
        CHECK_EQ(app.validation().errors, 0ull);
        const int64_t modules = gauge("nvn.shader_modules"), bytes = gauge("nvn.shader_module_bytes");
        std::printf("    %lld modules, %lld bytes packed\n", static_cast<long long>(modules), static_cast<long long>(bytes));
        CHECK(modules >= 2);
        CHECK(bytes > 0);
    }
    if (!synth("add.comp")) return;
    Compute k;
    REQUIRE(k.init());
    compute_chain(k);
}
