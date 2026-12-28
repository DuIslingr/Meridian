// SPDX-License-Identifier: GPL-3.0-or-later
// Pipelines that crash the driver's compiler (src/gfx/nvn/nvn_pipe_journal.cpp): what the next run knows about them, and what it does.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>

#include "nvn_app.h"
#include "nvn_pipe_journal.h"
#include "nxrt/config.h"
#include "nxrt/diag.h"
#include "synth_shader.h"
#include "vk_fault.h"
NXTEST_GROUP(gfx_nvn_quarantine)

using namespace nvnapp;
namespace fs = std::filesystem;
namespace gpu = nxrt::nvn::be::gpu;

namespace {
struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() / ("nxrt_gfx_quarantine_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::error_code ec;
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};
}  // namespace

// The compile journal over a few runs: a crash in a compile gives that pipeline a strike, a run that only stopped gives none.
NXTEST(pipelines_that_crash_the_compiler_are_remembered) {
    TempDir dir;
    const std::string base = (dir.path / "pipelines.bin").string();
    constexpr uint64_t kBad = 0x1234, kOther = 0x77;
    gpu::PipeJournal& j = gpu::pipe_journal();       // the one the crash report asks
    REQUIRE(j.open(base));
    CHECK_EQ(j.strikes(kBad), 0);
    j.end(j.begin(kBad, false));
    CHECK(j.crashed().empty());                      // a crash outside any compile
    j.begin(kBad, false);
    REQUIRE(j.open(base));                           // the run was closed in the middle of the compile
    CHECK_EQ(j.strikes(kBad), 0);
    for (int run = 1; run <= 2; ++run) {
        std::thread other([&] { j.begin(kOther, true); });       // compiling too, on a thread that did not crash
        other.join();
        j.begin(kBad, false);
        CHECK(nxrt::diag_extra_reports().find("0000000000001234") != std::string::npos);
        REQUIRE(j.open(base));
        CHECK_EQ(j.strikes(kBad), run);
        CHECK_EQ(j.strikes(kOther), 0);
    }
    REQUIRE(j.open(base));                           // no new crash, no new strike
    CHECK_EQ(j.strikes(kBad), 2);
    j.close();
}

// The same through the back end: a pipeline whose compile "crashed" is built again (without optimisation), after a second time it is left out.
NXTEST(draws_of_a_quarantined_pipeline) {
    const App::ShaderBlob *vs = synth("screen.vert"), *fs = synth("flat_color.frag");
    if (!vs || !fs) { nxtest::skip("no synthetic shaders"); return; }
    TempDir dir;
    nxrt::config_set("nvn", "pipeline_cache", (dir.path / "cache.bin").string().c_str());
    nxrt::config_set("nvn", "pipeline_keys", (dir.path / "keys.bin").string().c_str());
    nxrt::config_set("nvn", "prewarm", "0");
    for (int run = 0; run < 4; ++run) {
        const bool crash = run == 0 || run == 2;
        App app;
        if (!app.init()) { nxtest::skip(app.error.c_str()); return; }
        auto& api = app.api;
        auto prog = app.make_program({vs, fs});
        auto t = app.make_texture_2d(NVN_FORMAT_RGBA8, 16, 16);
        auto cb = app.make_cmdbuf();
        NVNcommandBuffer* c = cb->obj.get();
        const App::Buf u = app.make_buffer(256), out = app.make_buffer(16 * 16 * 4);
        const float white[4] = {1, 1, 1, 1};
        std::memcpy(u.ptr, white, sizeof white);
        api.nvnCommandBufferBeginRecording(c);
        default_states(app, c);
        api.nvnCommandBufferBindProgram(c, prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
        set_target(app, c, t->obj.get(), nullptr, 16, 16);
        const float black[4] = {0, 0, 0, 0};
        api.nvnCommandBufferClearColor(c, 0, black, NVN_CLEAR_COLOR_MASK_RGBA);
        api.nvnCommandBufferBindUniformBuffer(c, NVN_SHADER_STAGE_FRAGMENT, 0, u.address, 256);
        api.nvnCommandBufferDrawArrays(c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
        const NVNcopyRegion all{0, 0, 0, 16, 16, 1};
        api.nvnCommandBufferCopyTextureToBuffer(c, t->obj.get(), nullptr, &all, out.address, NVN_COPY_FLAGS_NONE);
        if (crash) nxrt::gfx::fault_arm(nxrt::gfx::Fault::CompileCrash, 1, 100);
        app.end_and_submit(*cb);
        app.finish();
        nxrt::gfx::fault_disarm_all();
        CHECK_EQ(static_cast<int>(out.ptr[0]), run == 1 ? 255 : 0);      // run 1: one strike; run 3: two
        CHECK_EQ(app.validation().errors, 0ull);
    }
}
