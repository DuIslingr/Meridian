// SPDX-License-Identifier: GPL-3.0-or-later
// Live mode of the scripted-run runner (tt_runner.cpp, Runner::poll_live): when the script has no steps left, the run waits for lines
// appended to the [test] live file, runs them, and writes <live>.status each time it goes idle. Covers the status handshake and @end, and
// a line that does not parse: it is skipped with a note in the status, and the run goes on.
#include "test_framework.h"

#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/game.h"
#include "nxrt/kernel.h"
#include "nxrt/tt.h"

NXTEST_GROUP(tt_live)

namespace {

using namespace nxrt::tt;

int g_exit_seen = -999;
void on_exit_code(int code) { g_exit_seen = code; }

std::string slurp(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
void spit(const std::string& p, const std::string& t, bool append = false) {
    std::ofstream f(p, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
    f << t;
}

// The status file's text once it contains `what`; empty after about 10 s.
std::string wait_status(const std::string& status, const char* what) {
    for (int waited = 0; waited < 10000; waited += 10) {
        const std::string s = slurp(status);
        if (s.find(what) != std::string::npos) return s;
        Sleep(10);
    }
    return std::string();
}

// the number after "key": in a status line, -1 when absent
long long field(const std::string& s, const char* key) {
    const std::string k = std::string("\"") + key + "\":";
    const size_t p = s.find(k);
    return p == std::string::npos ? -1 : std::atoll(s.c_str() + p + k.size());
}

// One live run on a helper thread: frame_boundary blocks inside the runner's poll while the script is idle, so the test thread only
// watches and appends files. The destructor ends the run (appends @end if it is still waiting) and joins the thread.
struct LiveRun {
    std::string live, status, out;
    std::thread th;
    explicit LiveRun(const char* name, const std::string& script_text, const char* wall_timeout_s = nullptr) {
        CreateDirectoryA("tt_test_out", nullptr);
        out = std::string("tt_test_out/") + name;
        CreateDirectoryA(out.c_str(), nullptr);
        live = out + "/live.nxs";
        status = live + ".status";
        DeleteFileA(status.c_str());
        spit(live, "");
        spit(out + "/script.nxs", script_text);
        nxrt::config_clear();
        reset_for_tests();
        set_exit_handler(on_exit_code);
        g_exit_seen = -999;
        nxrt::config_set("test", "out", out.c_str());
        nxrt::config_set("test", "frame_source", "manual");
        nxrt::config_set("test", "script", (out + "/script.nxs").c_str());
        nxrt::config_set("test", "live", live.c_str());
        if (wall_timeout_s) nxrt::config_set("test", "wall_timeout_s", wall_timeout_s);
        init();
        th = std::thread([] {
            ::Ctx ctx{};
            for (int i = 0; i < 1000 && !finished(); i++) frame_boundary(&ctx);
        });
    }
    void join() {
        if (th.joinable()) th.join();
    }
    ~LiveRun() {
        if (th.joinable()) {
            spit(live, "@end\n", true);
            th.join();
        }
        shutdown();
    }
};

}  // namespace

NXTEST(lines_appended_while_idle_run_and_end_the_run) {
    LiveRun r("tt_live_run", "@timeout 0\n");
    const std::string s0 = wait_status(r.status, "\"lines\":0,");
    CHECK(!s0.empty());
    spit(r.live, "wait 2\n@log hello\n", true);
    const std::string s2 = wait_status(r.status, "\"lines\":2,");
    CHECK(!s2.empty());
    CHECK(field(s2, "frame") >= field(s0, "frame") + 2);     // the wait takes two frames, the log line runs after them
    spit(r.live, "@end\n", true);
    r.join();
    CHECK_EQ(g_exit_seen, 0);
    CHECK(slurp(r.out + "/result.json").find("\"verdict\":\"pass\"") != std::string::npos);
}

NXTEST(a_line_that_does_not_parse_is_skipped_and_the_run_goes_on) {
    LiveRun r("tt_live_bad", "@timeout 0\n");
    CHECK(!wait_status(r.status, "\"lines\":0,").empty());
    spit(r.live, "bogus step\n", true);                       // its own append: a parse error skips the whole append
    const std::string sb = wait_status(r.status, "parse error");
    CHECK(!sb.empty());
    CHECK_EQ(field(sb, "lines"), 1);
    spit(r.live, "wait 3\n@end\n", true);                     // the lines after the bad one still run, and @end ends the run
    r.join();
    CHECK_EQ(g_exit_seen, 0);
}

NXTEST(a_long_parse_error_leaves_the_status_line_whole) {
    LiveRun r("tt_live_long", "@timeout 0\n");
    CHECK(!wait_status(r.status, "\"lines\":0,").empty());
    spit(r.live, std::string(3000, 'b') + " step\n", true);
    const std::string s = wait_status(r.status, "parse error");
    CHECK(s.size() > 3 && s.compare(s.size() - 3, 3, "\"}\n") == 0);
}

// The wall-clock deadline ends a live run that waits for its next line.
NXTEST(the_deadline_ends_an_idle_live_run) {
    LiveRun r("tt_live_deadline", "@timeout 0\n", "0.5");
    for (int waited = 0; waited < 5000 && !finished(); waited += 10) Sleep(10);
    CHECK(finished());
    CHECK_EQ(exit_code(), 124);
}

namespace {
std::vector<std::pair<std::string, bool>> g_keys;
bool key_sink(const char* name, bool down) {
    g_keys.emplace_back(name, down);
    return true;
}

// A run without live mode, driven by the test itself.
void plain_run(const char* name, const std::string& script_text, const std::vector<std::pair<const char*, const char*>>& extra = {}) {
    CreateDirectoryA("tt_test_out", nullptr);
    const std::string out = std::string("tt_test_out/") + name;
    CreateDirectoryA(out.c_str(), nullptr);
    nxrt::config_clear();
    reset_for_tests();
    set_exit_handler(on_exit_code);
    g_exit_seen = -999;
    nxrt::config_set("test", "out", out.c_str());
    nxrt::config_set("test", "frame_source", "manual");
    if (!script_text.empty()) {
        spit(out + "/script.nxs", script_text);
        nxrt::config_set("test", "script", (out + "/script.nxs").c_str());
    }
    for (const auto& kv : extra) nxrt::config_set("test", kv.first, kv.second);
    init();
}
}  // namespace

NXTEST(abort_releases_the_keys_that_are_down) {
    g_keys.clear();
    set_key_sink(key_sink);
    {
        LiveRun r("tt_live_abort", "@timeout 0\n");
        CHECK(!wait_status(r.status, "\"lines\":0,").empty());
        spit(r.live + ".abort", "");                           // seen by the first frame after the steps below
        spit(r.live, "keydown W\nwait 1\nwait 500000\n", true);
        CHECK(!wait_status(r.status, "\"lines\":3,").empty());
        CHECK(g_keys == (std::vector<std::pair<std::string, bool>>{{"W", true}, {"W", false}}));
    }
    set_key_sink(nullptr);
}

NXTEST(a_timed_stick_step_ends_at_the_centre) {
    plain_run("tt_stick", "stick l 0.5 0\nstick l 1 0 for 2\nwait 3\n");
    ::Ctx ctx{};
    int lx[4];
    for (int& x : lx) {
        frame_boundary(&ctx);
        x = current_pad().lx;
    }
    CHECK_EQ(lx[0], 32767);
    CHECK_EQ(lx[1], 32767);
    CHECK_EQ(lx[2], 0);
    CHECK_EQ(lx[3], 0);
    shutdown();
}

NXTEST(mashuntil_a_frame_needs_no_game_state) {
    plain_run("tt_mash", "@mashuntil A every 10 until frame >= 5 timeout=30\n@pass\n");
    ::Ctx ctx{};
    for (int i = 0; i < 60 && !finished(); i++) frame_boundary(&ctx);
    CHECK_EQ(g_exit_seen, 0);
    shutdown();
}

// The virtual clock runs in console ticks, 31.25 MHz on a Switch 2 title: a second slept is a second on the guest's wall clock.
NXTEST(virtual_sleep_and_wall_time_follow_the_tick_rate) {
    const nxrt::game::Info* saved = &nxrt::game::info();
    for (const nxrt::game::Platform platform : {nxrt::game::Platform::Switch1, nxrt::game::Platform::Switch2}) {
        nxrt::game::Info gi = *saved;
        gi.platform = platform;
        nxrt::game::set_current(&gi);
        plain_run("tt_clock", "", {{"deterministic", "1"}, {"trace", "none"}});
        uint64_t t0 = 0, t1 = 0;
        REQUIRE(virtual_tick(&t0));
        const uint64_t w0 = wall_filetime();
        virtual_sleep(2500000000ll);
        const uint64_t w1 = wall_filetime();
        REQUIRE(virtual_tick(&t1));
        CHECK_EQ(t1 - t0, nxrt::kernel::tick_hz() * 5 / 2 + 1);
        CHECK(w1 - w0 >= 24999990 && w1 - w0 <= 25000010);     // 100 ns units
        shutdown();
        nxrt::game::set_current(saved);
    }
}

// shutdown while the deadline runs out: the wall thread may be waiting to end the run.
NXTEST(shutdown_at_the_deadline_does_not_hang) {
    for (int ms = 0; ms <= 160; ms += 8) {
        plain_run("tt_wall", "@timeout 0\nwait 100000\n", {{"wall_timeout_s", "0.1"}});
        ::Ctx ctx{};
        frame_boundary(&ctx);
        Sleep(static_cast<DWORD>(ms));
        shutdown();
        CHECK(finished());
        CHECK(exit_code() == 6 || exit_code() == 124);
    }
}
