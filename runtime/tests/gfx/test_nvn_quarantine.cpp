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

// Compiles that never come back: the file names them, so the next run knows, however this one ended.
NXTEST(compiles_that_hang_or_eat_the_memory_are_remembered) {
    TempDir dir;
    const std::string base = (dir.path / "pipelines.bin").string();
    constexpr uint64_t kHang = 0x1111, kGrow = 0x2222, kSlow = 0x3333;
    static uint64_t bytes;
    const auto have = []() -> uint64_t { return bytes; };
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const gpu::PipeJournal::Limits hang{120, 0}, grow{0, 1000};
    gpu::PipeJournal j;
    REQUIRE(j.open(base));
    // the size counts from the first look past 1.5 s on, not from the start of the compile
    bytes = 5000;
    j.begin(kGrow, false, "vs aa fs bb");
    j.look(t + 1, have, grow);
    bytes = 7000;
    j.look(t + 2, have, grow);
    std::string text;
    const auto other_thread = [&] { std::thread([&] { text = j.crashed(); }).join(); };
    other_thread();
    CHECK(text.find("graphics pipeline 0000000000002222 (vs aa fs bb)") != std::string::npos);
    REQUIRE(j.open(base));
    CHECK_EQ(j.strikes(kGrow), 0);
    j.begin(kGrow, false);
    j.look(t + 2, have, grow);
    bytes = 8000;
    j.look(t + 3, have, grow);
    REQUIRE(j.open(base));
    CHECK_EQ(j.strikes(kGrow), 1);
    // two minutes in the driver; one that comes back after all is not held against it
    j.begin(kHang, true);
    const int slow = j.begin(kSlow, false);
    j.look(t + 100, have, hang);
    j.look(t + 130, have, hang);
    j.end(slow);
    REQUIRE(j.open(base));
    CHECK_EQ(j.strikes(kHang), 1);
    CHECK_EQ(j.strikes(kSlow), 0);
    CHECK_EQ(j.strikes(kGrow), 1);
    // a freeze is reported by another thread: every compile in progress is named, none is blamed
    j.begin(kSlow, true, "cs cc");
    other_thread();
    CHECK(text.find("compute pipeline 0000000000003333 (cs cc)") != std::string::npos);
    REQUIRE(j.open(base));
    CHECK_EQ(j.strikes(kSlow), 0);
    // the thread that looks starts and stops
    j.watch({0.1, 0});
    j.begin(kSlow, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(900));
    REQUIRE(j.open(base));
    CHECK_EQ(j.strikes(kSlow), 1);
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
