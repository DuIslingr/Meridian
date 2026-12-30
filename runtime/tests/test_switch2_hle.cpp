// SPDX-License-Identifier: GPL-3.0-or-later
// Switch 2 SDK functions answered on the host (src/core/switch2.cpp): the frames shown, and a console without a camera.
#include <cstdint>
#include <initializer_list>

#include "nxrt/abi.h"
#include "nxrt/dispatch.h"
#include "nxrt/frame_history.h"
#include "nxrt/game.h"
#include "nxrt/kernel.h"
#include "nxrt/module.h"
#include "svc_test_util.h"

NXTEST_GROUP(switch2_hle)

using namespace nxrt;
namespace nxrt { void install_switch2_hle(); }

namespace {
uint64_t call(const char* name, std::initializer_list<uint64_t> args) {
    alignas(16) static thread_local unsigned char stack[4096];
    ::Ctx c{};
    int i = 0;
    for (uint64_t a : args) c.x[i++] = a;
    c.x[31] = reinterpret_cast<uint64_t>(stack + 2048);
    c.x[30] = 0x7100000100ull;
    dispatch_call(&c, hle_address(name));
    return c.x[0];
}
uint64_t p(void* v) { return reinterpret_cast<uint64_t>(v); }
struct Switch2 {
    const game::Info* saved = &game::info();
    game::Info info = *saved;
    Switch2() {
        info.platform = game::Platform::Switch2;
        game::set_current(&info);
        install_switch2_hle();
    }
    ~Switch2() { game::set_current(saved); }
};
}  // namespace

NXTEST(frames_shown_newest_first) {
    Switch2 s2;
    const char* kList = "_ZN2nn2vi16ListFrameHistoryEPNS0_9FrameInfoEiPKNS0_5LayerE";
    const char* kLatest = "_ZN2nn2vi20GetLatestFrameNumberEPmPKNS0_5LayerE";
    const uint64_t before = frame_history().latest();
    // two threads present at once: each marks its own, and a mark for one long gone does nothing
    const uint64_t a = frame_history().queued(1), b = frame_history().queued(2);
    frame_history().shown(a, 3);
    frame_history().shown(b - 8, 4);             // the entry b has now
    FrameInfo two[2];
    CHECK_EQ(call(kList, {p(two), 2, 0}), uint64_t{2});
    CHECK(two[0].number == b && two[0].status == 1 && two[1].number == a && two[1].status == 2);
    for (int i = 1; i <= 10; ++i) {
        const uint64_t frame = frame_history().queued(100 * i);
        if (i < 10) frame_history().shown(frame, 100 * i + 5);
    }
    uint64_t n = 0;
    CHECK_EQ(call(kLatest, {p(&n), 0}), uint64_t{0});
    CHECK_EQ(n, before + 12);
    CHECK_EQ(call(kList, {0, 0, 0}), uint64_t{8});
    FrameInfo f[9];
    CHECK_EQ(call(kList, {p(f), 9, 0}), uint64_t{8});
    CHECK(f[0].number == n && f[0].status == 1 && f[0].queued == 1000 && f[0].shown == 0);
    CHECK(f[1].number == n - 1 && f[1].status == 2 && f[1].queued == 900 && f[1].shown == 905 && f[1].shown_again == 905);
    CHECK_EQ(f[7].number, n - 7);
    CHECK_EQ(call(kList, {p(f), 2, 0}), uint64_t{2});
}

NXTEST(camera_session_of_a_console_without_one) {
    nxsvc::Env env;
    Switch2 s2;
    uint32_t h[2] = {0, 0xEEEEEEEE};
    CHECK_EQ(call("_ZN2nn6camera3sdk19CreateCameraContextEPNS_5gsdrv18UniqueNativeHandleE", {p(h)}), uint64_t{0});
    REQUIRE(h[0] != 0);
    CHECK_EQ(h[1], 0xEEEEEEEEu);
    nxsvc::Session s(h[0]);
    CHECK_EQ(s.call(3).get<uint64_t>(0), uint64_t{0});
    CHECK(s.call(4).ok());
    CHECK_EQ(s.call(21).copy.size(), size_t{1});
    CHECK_EQ(s.call(29).result, 0x7C4u);
}
