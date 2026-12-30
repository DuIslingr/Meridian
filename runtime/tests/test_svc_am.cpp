// SPDX-License-Identifier: GPL-3.0-or-later
// appletOE / appletAE (S3c): command replies, the applet message queue, launch parameters, storages, save data, the language.
// Request bytes and expected reply bytes are written out from Switchbrew "Applet Manager services" and ScarletNX am.swipc, and from
// Ryujinx for the result codes (module 128: result = module | description << 9), not read from the service.
#include <filesystem>
#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif
#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/input_source.h"
#include "nxrt/kernel.h"
#include "nxrt/services_api.h"
#include "svc_test_util.h"
#include "../src/services/services_internal.h"

NXTEST_GROUP(svc_am)

using namespace nxrt;
namespace amctl = nxrt::services::amctl;

namespace {

// OpenApplicationProxy(pid) with a copy of a process handle. The service closes the copy, so the test hands it an event handle.
nxsvc::Session open_proxy() {
    nxsvc::Session oe = nxsvc::connect("appletOE");
    if (!oe.valid()) return nxsvc::Session();
    services::ServiceEvent process_stand_in;
    nxsvc::Reply r = oe.call(0, nxsvc::Args().with_pid().hcopy(process_stand_in.new_handle()));
    if (!r.ok() || r.move.empty()) return nxsvc::Session();
    return oe.sub(r);
}

// Is an event signalled right now (a zero timeout poll)?
bool signalled(uint32_t h) {
    int32_t idx = -1;
    return kernel::wait_synchronization(&h, 1, 0, &idx) == 0;
}

// The fixed launch parameter layout bytes, from the Switchbrew / Ryujinx layout: magic 0xC79497CA, flag 1, Uid low word, Uid high word.
// The test profile's user id (config below) is hi = 1, lo = 2.
void set_test_user() {
    config_set("account", "uid", "00000000000000010000000000000002");
    services::profile_reload();
}

void clear_config() {
    config_clear();
    services::profile_reload();
}

}  // namespace

NXTEST(am_unknown_command_is_stub) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Reply r = proxy.call(4321);
    CHECK_EQ(r.result, kernel::kStubService);
}

NXTEST(am_proxy_interfaces) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    // Each command returns one interface as a move handle.
    const uint32_t cmds[] = {0, 1, 2, 3, 11, 20, 1000};
    for (uint32_t c : cmds) {
        nxsvc::Reply r = proxy.call(c);
        CHECK_EQ(r.result, 0u);
        CHECK_EQ(r.move.size(), 1u);
    }
    // Display and process-winding controllers answer with an interface that has no commands.
    CHECK_EQ(proxy.call(4).move.size(), 1u);
    CHECK_EQ(proxy.call(10).move.size(), 1u);
}

NXTEST(am_common_state_getters) {
    nxsvc::Env env;
    config_clear();
    services::profile_reload();
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session common = proxy.sub(proxy.call(0));
    REQUIRE(common.valid());
    // Docked start-up (profile default): OperationMode Console (1), PerformanceMode Boost (1), InFocus (1).
    nxsvc::Reply mode = common.call(5);
    CHECK_EQ(mode.result, 0u);
    CHECK_EQ(mode.get<uint8_t>(0), 1u);
    nxsvc::Reply perf = common.call(6);
    CHECK_EQ(perf.get<uint32_t>(0), 1u);
    CHECK_EQ(common.call(9).get<uint8_t>(0), 1u);
    // GetDefaultDisplayResolution: 1920 x 1080 docked.
    nxsvc::Reply res_r = common.call(60);
    CHECK_EQ(res_r.result, 0u);
    CHECK_EQ(res_r.get<int32_t>(0), 1920);
    CHECK_EQ(res_r.get<int32_t>(4), 1080);
    // Boot mode is Normal (0); the cpu boost request is accepted.
    CHECK_EQ(common.call(8).get<uint8_t>(0), 0u);
    CHECK_EQ(common.call(66, nxsvc::Args().u32(1)).result, 0u);
    CHECK_EQ(services::apm_cpu_boost_mode(), 1u);
    CHECK_EQ(common.call(67).result, 0u);
    CHECK_EQ(services::apm_cpu_boost_mode(), 0u);
}

NXTEST(am_message_queue_sequence) {
    nxsvc::Env env;
    config_clear();
    services::profile_reload();
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session common = proxy.sub(proxy.call(0));
    nxsvc::Session self = proxy.sub(proxy.call(1));
    REQUIRE(common.valid());
    REQUIRE(self.valid());

    // GetEventHandle: the queue holds FocusStateChanged (15) from start-up, so the event is signalled.
    nxsvc::Reply ev_r = common.call(0);
    REQUIRE(ev_r.copy.size() == 1);
    const uint32_t ev = ev_r.copy[0];
    CHECK(signalled(ev));

    nxsvc::Reply m1 = common.call(1);
    CHECK_EQ(m1.result, 0u);
    CHECK_EQ(m1.get<uint32_t>(0), 15u);
    // Drained: ReceiveMessage on an empty queue is ResultNoMessages, 128-3 = 0x680, and the event is cleared.
    CHECK_EQ(common.call(1).result, 0x680u);
    CHECK(!signalled(ev));

    // Operation / performance notifications are off until the guest asks: a dock change queues nothing.
    amctl::set_docked(false);
    CHECK_EQ(common.call(5).get<uint8_t>(0), 0u);
    CHECK_EQ(common.call(6).get<uint32_t>(0), 0u);
    CHECK_EQ(common.call(1).result, 0x680u);
    CHECK(!signalled(ev));

    // The default resolution changes with the dock, whatever the guest asked for: its event fires, for a change only.
    const nxsvc::Reply res = common.call(61);
    REQUIRE(res.copy.size() == 1);
    CHECK_EQ(common.call(62).get<uint32_t>(0), 0u);      // no television
    kernel::handle_as<kernel::KEvent>(res.copy[0])->state->signaled = false;
    amctl::set_docked(false);
    CHECK(!signalled(res.copy[0]));
    amctl::set_docked(true);
    CHECK(signalled(res.copy[0]));
    CHECK_EQ(common.call(62).get<uint32_t>(0), 1u);
    amctl::set_docked(false);

    // Enable both notifications: a dock change now queues OperationModeChanged (30) then PerformanceModeChanged (31).
    CHECK_EQ(self.call(11, nxsvc::Args().u8(1)).result, 0u);
    CHECK_EQ(self.call(12, nxsvc::Args().u8(1)).result, 0u);
    amctl::set_docked(true);
    CHECK(signalled(ev));
    CHECK_EQ(common.call(1).get<uint32_t>(0), 30u);
    CHECK(signalled(ev));
    CHECK_EQ(common.call(1).get<uint32_t>(0), 31u);
    CHECK(!signalled(ev));
    CHECK_EQ(common.call(1).result, 0x680u);
    CHECK_EQ(common.call(5).get<uint8_t>(0), 1u);

    // Focus: set_focus(false) queues FocusStateChanged, and GetCurrentFocusState reports OutOfFocus (2).
    amctl::set_focus(false);
    CHECK(!amctl::in_focus());
    CHECK(signalled(ev));
    CHECK_EQ(common.call(1).get<uint32_t>(0), 15u);
    CHECK_EQ(common.call(9).get<uint8_t>(0), 2u);
    amctl::set_focus(true);
    CHECK(amctl::in_focus());

    kernel::handle_close(ev);
}

NXTEST(am_lock_accessor) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session common = proxy.sub(proxy.call(0));
    REQUIRE(common.valid());
    nxsvc::Session lock = common.sub(common.call(30));
    REQUIRE(lock.valid());
    // Free at first: TryLock succeeds (flag 1) and returns the event when asked to.
    nxsvc::Reply t1 = lock.call(1, nxsvc::Args().u8(1));
    CHECK_EQ(t1.result, 0u);
    CHECK_EQ(t1.get<uint8_t>(0), 1u);
    CHECK_EQ(t1.copy.size(), 1u);
    if (!t1.copy.empty()) kernel::handle_close(t1.copy[0]);
    // Held: a second TryLock fails (flag 0) and, without the return flag, returns no handle.
    nxsvc::Reply t2 = lock.call(1, nxsvc::Args().u8(0));
    CHECK_EQ(t2.get<uint8_t>(0), 0u);
    CHECK_EQ(t2.copy.size(), 0u);
    CHECK_EQ(lock.call(4).get<uint8_t>(0), 1u);
    CHECK_EQ(lock.call(2).result, 0u);
    CHECK_EQ(lock.call(4).get<uint8_t>(0), 0u);
    // The event is signalled when the lock is released.
    nxsvc::Reply e = lock.call(3);
    REQUIRE(e.copy.size() == 1);
    CHECK(signalled(e.copy[0]));
    kernel::handle_close(e.copy[0]);
}

NXTEST(am_self_controller) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session self = proxy.sub(proxy.call(1));
    REQUIRE(self.valid());
    // Managed display layers: increasing ids from 1, the separable call takes the next two.
    CHECK_EQ(self.call(40).get<uint64_t>(0), 1ull);
    CHECK_EQ(self.call(40).get<uint64_t>(0), 2ull);
    nxsvc::Reply sep = self.call(44);
    CHECK_EQ(sep.get<uint64_t>(0), 3ull);
    CHECK_EQ(sep.get<uint64_t>(8), 4ull);
    // Idle time detection extension round-trips.
    CHECK_EQ(self.call(62, nxsvc::Args().u32(120)).result, 0u);
    CHECK_EQ(self.call(63).get<uint32_t>(0), 120u);
    // The library applet launchable event is signalled (a library applet can be launched, in the console's view).
    nxsvc::Reply launch = self.call(9);
    REQUIRE(launch.copy.size() == 1);
    CHECK(signalled(launch.copy[0]));
    kernel::handle_close(launch.copy[0]);
    // Exit is answered with success (the run is ended by the shell, not by the services library).
    CHECK_EQ(self.call(0).result, 0u);
    static int asked;
    asked = 0;
    amctl::on_exit_request([] { ++asked; });
    CHECK_EQ(self.call(0).result, 0u);
    amctl::on_exit_request(nullptr);
    CHECK_EQ(asked, 1);
}

NXTEST(am_window_and_audio_controllers) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session window = proxy.sub(proxy.call(2));
    REQUIRE(window.valid());
    CHECK_EQ(window.call(1).get<uint64_t>(0), 0x51ull);
    CHECK_EQ(window.call(10).result, 0u);

    nxsvc::Session audio = proxy.sub(proxy.call(3));
    REQUIRE(audio.valid());
    // Volumes start at 1.0 (f32 0x3F800000) and are clamped to 0..1 when set.
    CHECK_EQ(audio.call(1).get<float>(0), 1.0f);
    CHECK_EQ(audio.call(2).get<float>(0), 1.0f);
    CHECK_EQ(audio.call(0, nxsvc::Args().f32(0.5f).f32(0.25f)).result, 0u);
    CHECK_EQ(audio.call(1).get<float>(0), 0.5f);
    CHECK_EQ(audio.call(2).get<float>(0), 0.25f);
    CHECK_EQ(audio.call(0, nxsvc::Args().f32(2.0f).f32(-1.0f)).result, 0u);
    CHECK_EQ(audio.call(1).get<float>(0), 1.0f);
    CHECK_EQ(audio.call(2).get<float>(0), 0.0f);
}

NXTEST(am_launch_parameter_preselected_user) {
    nxsvc::Env env;
    set_test_user();
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session app = proxy.sub(proxy.call(20));
    REQUIRE(app.valid());

    // PopLaunchParameter(PreselectedUser = 2): an IStorage of 0x88 bytes.
    nxsvc::Reply pop = app.call(1, nxsvc::Args().u32(2));
    REQUIRE(pop.ok());
    REQUIRE(pop.move.size() == 1);
    nxsvc::Session storage = app.sub(pop);
    nxsvc::Session accessor = storage.sub(storage.call(0));
    REQUIRE(accessor.valid());
    CHECK_EQ(accessor.call(0).get<int64_t>(0), 0x88ll);

    uint8_t buf[0x88];
    std::memset(buf, 0xEE, sizeof buf);
    CHECK_EQ(accessor.call(11, nxsvc::Args().i64(0).buf_b(buf, sizeof buf)).result, 0u);
    // magic 0xC79497CA (LE), flag 1, then the Uid in memory order (first u64 = uid_hi = 1, second = uid_lo = 2), the rest zero.
    const uint8_t want[24] = {0xCA, 0x97, 0x94, 0xC7, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0};
    CHECK(std::memcmp(buf, want, sizeof want) == 0);
    CHECK_EQ(buf[24], 0u);
    CHECK_EQ(buf[0x87], 0u);

    // Popped once: the second PopLaunchParameter(2) and an empty user channel both answer NotAvailable, 128-2 = 0x480.
    CHECK_EQ(app.call(1, nxsvc::Args().u32(2)).result, 0x480u);
    CHECK_EQ(app.call(1, nxsvc::Args().u32(1)).result, 0x480u);
    CHECK_EQ(app.call(1, nxsvc::Args().u32(7)).result, 0x480u);
    clear_config();
}

NXTEST(am_user_channel_round_trip) {
    nxsvc::Env env;
    set_test_user();
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session app = proxy.sub(proxy.call(20));
    REQUIRE(app.valid());

    // Pop the preselected-user storage (0x88 bytes), then unpop it to the user channel. The storage's handle is passed on as a
    // move, so it is not wrapped in a Session here (a Session would close it).
    nxsvc::Reply pre = app.call(1, nxsvc::Args().u32(2));
    REQUIRE(pre.ok());
    REQUIRE(pre.move.size() == 1);
    const uint32_t storage_h = pre.move[0];
    CHECK_EQ(app.call(122, nxsvc::Args().hmove(storage_h)).result, 0u);

    // The user channel hands the copy back (PopLaunchParameter kind 1 = UserChannel): same 0x88 bytes.
    nxsvc::Reply again = app.call(1, nxsvc::Args().u32(1));
    CHECK_EQ(again.result, 0u);
    REQUIRE(again.move.size() == 1);
    nxsvc::Session copy = app.sub(again);
    nxsvc::Session acc = copy.sub(copy.call(0));
    REQUIRE(acc.valid());
    CHECK_EQ(acc.call(0).get<int64_t>(0), 0x88ll);
    uint8_t buf[0x88];
    std::memset(buf, 0xEE, sizeof buf);
    CHECK_EQ(acc.call(11, nxsvc::Args().i64(0).buf_b(buf, sizeof buf)).result, 0u);
    const uint8_t want[8] = {0xCA, 0x97, 0x94, 0xC7, 1, 0, 0, 0};
    CHECK(std::memcmp(buf, want, sizeof want) == 0);
    // The channel is empty again.
    CHECK_EQ(app.call(1, nxsvc::Args().u32(1)).result, 0x480u);
    clear_config();
}

NXTEST(am_storage_bounds) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session creator = proxy.sub(proxy.call(11));
    REQUIRE(creator.valid());
    nxsvc::Session storage = creator.sub(creator.call(10, nxsvc::Args().i64(0x20)));
    REQUIRE(storage.valid());
    nxsvc::Session acc = storage.sub(storage.call(0));
    REQUIRE(acc.valid());
    CHECK_EQ(acc.call(0).get<int64_t>(0), 0x20ll);

    // Write 8 bytes at 0x18 (the last 8 of 0x20), then read them back.
    const uint8_t data[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK_EQ(acc.call(10, nxsvc::Args().i64(0x18).buf_a(data, sizeof data)).result, 0u);
    uint8_t back[8] = {};
    CHECK_EQ(acc.call(11, nxsvc::Args().i64(0x18).buf_b(back, sizeof back)).result, 0u);
    CHECK(std::memcmp(back, data, sizeof data) == 0);
    // Past the end: ResultInvalidOffset, 128-503 = 0x3EE80.
    CHECK_EQ(acc.call(10, nxsvc::Args().i64(0x1C).buf_a(data, sizeof data)).result, 0x3EE80u);
    CHECK_EQ(acc.call(11, nxsvc::Args().i64(0x1C).buf_b(back, sizeof back)).result, 0x3EE80u);
    CHECK_EQ(acc.call(11, nxsvc::Args().i64(-1).buf_b(back, sizeof back)).result, 0x3EE80u);
}

NXTEST(am_create_storage_too_large) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session creator = proxy.sub(proxy.call(11));
    REQUIRE(creator.valid());
    // 0x20000000 bytes is past the storage limit: MemoryAllocationFailed, 128-600 = 0x4B080.
    CHECK_EQ(creator.call(10, nxsvc::Args().i64(0x20000000)).result, 0x4B080u);
}

NXTEST(am_error_and_shop_applets_close) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session creator = proxy.sub(proxy.call(11));
    REQUIRE(creator.valid());
    // The inline software keyboard (0x11 in a partial-foreground mode) is still refused: 128-712 = 0x59080.
    CHECK_EQ(creator.call(0, nxsvc::Args().u32(0x1010011).u32(1)).result, 0x59080u);
    // The error applet as Pokopia creates it (0x100000E, mode 0): Start ends it at once and GetResult is success (exit reason Normal).
    nxsvc::Session err = creator.sub(creator.call(0, nxsvc::Args().u32(0x100000E).u32(0)));
    REQUIRE(err.valid());
    CHECK_EQ(err.call(10).result, 0u);
    CHECK_EQ(err.call(1).get<uint8_t>(0), 1u);
    CHECK_EQ(err.call(30).result, 0u);
    // The shop (0x1000014) ends cancelled: LibraryAppletCanceled, 128-22 = 0x2C80.
    nxsvc::Session shop = creator.sub(creator.call(0, nxsvc::Args().u32(0x1000014).u32(0)));
    REQUIRE(shop.valid());
    CHECK_EQ(shop.call(10).result, 0u);
    CHECK_EQ(shop.call(1).get<uint8_t>(0), 1u);
    CHECK_EQ(shop.call(30).result, 0x2C80u);
}

namespace {
// A new storage holding `bytes`, as a raw handle for PushInData's move (a Session would close it after the move).
uint32_t make_storage(nxsvc::Session& creator, const std::vector<uint8_t>& bytes) {
    // ponytail: leaked on purpose, the push moves the handle away
    auto* st = new nxsvc::Session(creator.sub(creator.call(10, nxsvc::Args().i64(static_cast<int64_t>(bytes.size())))));
    nxsvc::Session acc = st->sub(st->call(0));
    acc.call(10, nxsvc::Args().i64(0).buf_a(bytes.data(), bytes.size()));
    return st->handle();
}
}  // namespace

// The controller screen: as many players as there are controllers, within what the game asks for, and cancelled when they are too few.
NXTEST(am_controller_applet_counts_the_players) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    nxsvc::Session creator = proxy.sub(proxy.call(11));
    REQUIRE(creator.valid());
    auto pads = std::make_shared<nxrt::hid::ManualInputSource>();
    nxrt::hid::set_input_source(pads);
    struct Case { uint32_t connected; uint8_t least, most, single; uint8_t players; uint32_t chosen, result; };
    for (const Case& k : {Case{1, 1, 4, 0, 1, 0, 0}, Case{1, 2, 4, 0, 1, 0, 2}, Case{3, 2, 4, 0, 3, 0, 0}, Case{3, 1, 2, 0, 2, 0, 0}, Case{3, 2, 4, 1, 1, 0, 0},
                          Case{0, 0, 1, 0, 1, 0, 0}}) {
        nxrt::hid::InputSnapshot snap;
        for (uint32_t i = 0; i < k.connected; ++i) snap.npad[i].connected = true;
        pads->set(snap);
        nxsvc::Session a = creator.sub(creator.call(0, nxsvc::Args().u32(0x100000C).u32(0)));
        REQUIRE(a.valid());
        std::vector<uint8_t> common(0x20), priv(0x14), arg(0x21C);
        common[0] = 1, common[4] = 0x20;
        priv[0] = 0x14;
        arg[0] = k.least, arg[1] = k.most, arg[5] = k.single;
        for (const auto& bytes : {common, priv, arg}) CHECK_EQ(a.call(100, nxsvc::Args().hmove(make_storage(creator, bytes))).result, 0u);
        CHECK_EQ(a.call(10).result, 0u);
        nxsvc::Session st = a.sub(a.call(101));
        REQUIRE(st.valid());
        nxsvc::Session acc = st.sub(st.call(0));
        uint8_t out[0xC] = {};
        CHECK_EQ(acc.call(11, nxsvc::Args().i64(0).buf_b(out, sizeof out)).result, 0u);
        uint32_t chosen, result;
        std::memcpy(&chosen, out + 4, 4);
        std::memcpy(&result, out + 8, 4);
        CHECK_EQ(out[0], k.players);
        CHECK_EQ(chosen, k.chosen);
        CHECK_EQ(result, k.result);
    }
    nxrt::hid::set_input_source(nullptr);
}

// The 0x530-byte keyboard config of library version 0x140010 (Pokopia's name entry) keeps use_utf8 at 0x3AA, not at the 0x3BD of the
// older layout: the answer must come back as UTF-8, or the game reads "Josh" as "J" (fork issue #6).
NXTEST(am_swkbd_packed_config_utf8) {
    nxsvc::Env env;
    config_set("applet", "swkbd_text", "Josh");
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session creator = proxy.sub(proxy.call(11));
    REQUIRE(creator.valid());
    nxsvc::Session kb = creator.sub(creator.call(0, nxsvc::Args().u32(0x11).u32(0)));
    REQUIRE(kb.valid());
    std::vector<uint8_t> common(0x20, 0), cfg(0x530, 0);
    const uint32_t version = 0x140010, max_len = 12;
    std::memcpy(common.data() + 8, &version, 4);
    std::memcpy(cfg.data() + 0x3AC, &max_len, 4);
    cfg[0x3AA] = 1;                                   // use_utf8
    CHECK_EQ(kb.call(100, nxsvc::Args().hmove(make_storage(creator, common))).result, 0u);
    CHECK_EQ(kb.call(100, nxsvc::Args().hmove(make_storage(creator, cfg))).result, 0u);
    CHECK_EQ(kb.call(10).result, 0u);
    nxsvc::Reply out = kb.call(101);
    REQUIRE(out.ok());
    nxsvc::Session os = kb.sub(out);
    nxsvc::Session acc = os.sub(os.call(0));
    uint8_t buf[12] = {0xEE};
    CHECK_EQ(acc.call(11, nxsvc::Args().i64(0).buf_b(buf, sizeof buf)).result, 0u);
    const uint8_t want[12] = {0, 0, 0, 0, 'J', 'o', 's', 'h', 0, 0, 0, 0};   // SwkbdResult Ok, then UTF-8 with its NUL
    CHECK(std::memcmp(buf, want, sizeof want) == 0);
    clear_config();
}

// A length limit in the middle of an emoji (two UTF-16 units) leaves all of it out, not one half.
NXTEST(am_swkbd_cut_keeps_whole_characters) {
    nxsvc::Env env;
    config_set("applet", "swkbd_text", "Jos\xF0\x9F\x98\x80");
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session creator = proxy.sub(proxy.call(11));
    REQUIRE(creator.valid());
    nxsvc::Session kb = creator.sub(creator.call(0, nxsvc::Args().u32(0x11).u32(0)));
    REQUIRE(kb.valid());
    std::vector<uint8_t> common(0x20, 0), cfg(0x530, 0);
    const uint32_t version = 0x140010, max_len = 4;
    std::memcpy(common.data() + 8, &version, 4);
    std::memcpy(cfg.data() + 0x3AC, &max_len, 4);
    cfg[0x3AA] = 1;                                   // use_utf8
    CHECK_EQ(kb.call(100, nxsvc::Args().hmove(make_storage(creator, common))).result, 0u);
    CHECK_EQ(kb.call(100, nxsvc::Args().hmove(make_storage(creator, cfg))).result, 0u);
    CHECK_EQ(kb.call(10).result, 0u);
    nxsvc::Reply out = kb.call(101);
    REQUIRE(out.ok());
    nxsvc::Session os = kb.sub(out);
    nxsvc::Session acc = os.sub(os.call(0));
    uint8_t buf[12] = {0xEE};
    CHECK_EQ(acc.call(11, nxsvc::Args().i64(0).buf_b(buf, sizeof buf)).result, 0u);
    const uint8_t want[12] = {0, 0, 0, 0, 'J', 'o', 's', 0, 0, 0, 0, 0};
    CHECK(std::memcmp(buf, want, sizeof want) == 0);
    clear_config();
}

// With use_text_check on (0x48D of the 0x530 config), the text goes to the game's check first, in the config's encoding: UTF-8 "Josh"
// with its byte size (NUL included). Before this, UTF-16 here made the game read "J" and refuse the name (fork issue #6).
NXTEST(am_swkbd_text_check_utf8) {
    nxsvc::Env env;
    config_set("applet", "swkbd_text", "Josh");
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session creator = proxy.sub(proxy.call(11));
    REQUIRE(creator.valid());
    nxsvc::Session kb = creator.sub(creator.call(0, nxsvc::Args().u32(0x11).u32(0)));
    REQUIRE(kb.valid());
    std::vector<uint8_t> common(0x20, 0), cfg(0x530, 0);
    const uint32_t version = 0x140010, max_len = 12;
    std::memcpy(common.data() + 8, &version, 4);
    std::memcpy(cfg.data() + 0x3AC, &max_len, 4);
    cfg[0x3AA] = 1;                                   // use_utf8
    cfg[0x48D] = 1;                                   // use_text_check
    CHECK_EQ(kb.call(100, nxsvc::Args().hmove(make_storage(creator, common))).result, 0u);
    CHECK_EQ(kb.call(100, nxsvc::Args().hmove(make_storage(creator, cfg))).result, 0u);
    CHECK_EQ(kb.call(10).result, 0u);
    {
        nxsvc::Reply check = kb.call(104);           // PopInteractiveOutData: the text check request
        REQUIRE(check.ok());
        nxsvc::Session cs = kb.sub(check);
        nxsvc::Session acc = cs.sub(cs.call(0));
        uint8_t buf[16] = {0xEE};
        CHECK_EQ(acc.call(11, nxsvc::Args().i64(0).buf_b(buf, sizeof buf)).result, 0u);
        const uint8_t want[16] = {5, 0, 0, 0, 0, 0, 0, 0, 'J', 'o', 's', 'h', 0, 0, 0, 0};   // u64 size 5, then UTF-8 with its NUL
        CHECK(std::memcmp(buf, want, sizeof want) == 0);
    }
    std::vector<uint8_t> verdict(0x7D8, 0);           // SwkbdTextCheck: Success
    CHECK_EQ(kb.call(103, nxsvc::Args().hmove(make_storage(creator, verdict))).result, 0u);
    nxsvc::Reply out = kb.call(101);
    REQUIRE(out.ok());
    nxsvc::Session os = kb.sub(out);
    nxsvc::Session acc = os.sub(os.call(0));
    uint8_t buf[12] = {0xEE};
    CHECK_EQ(acc.call(11, nxsvc::Args().i64(0).buf_b(buf, sizeof buf)).result, 0u);
    const uint8_t want[12] = {0, 0, 0, 0, 'J', 'o', 's', 'h', 0, 0, 0, 0};   // SwkbdResult Ok, then UTF-8
    CHECK(std::memcmp(buf, want, sizeof want) == 0);
    clear_config();
}

// The same library version with the shorter config: the result is UTF-8, the text to check is UTF-16.
NXTEST(am_swkbd_text_check_of_the_short_config) {
    nxsvc::Env env;
    config_set("applet", "swkbd_text", "Jo");
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session creator = proxy.sub(proxy.call(11));
    nxsvc::Session kb = creator.sub(creator.call(0, nxsvc::Args().u32(0x11).u32(0)));
    REQUIRE(kb.valid());
    std::vector<uint8_t> common(0x20, 0), cfg(0x4C8, 0);
    const uint32_t version = 0x140010, max_len = 12;
    std::memcpy(common.data() + 8, &version, 4);
    std::memcpy(cfg.data() + 0x3AC, &max_len, 4);
    cfg[0x3BD] = 1;                                   // use_utf8
    cfg[0x3D0] = 1;                                   // use_text_check
    CHECK_EQ(kb.call(100, nxsvc::Args().hmove(make_storage(creator, common))).result, 0u);
    CHECK_EQ(kb.call(100, nxsvc::Args().hmove(make_storage(creator, cfg))).result, 0u);
    CHECK_EQ(kb.call(10).result, 0u);
    nxsvc::Reply check = kb.call(104);
    REQUIRE(check.ok());
    nxsvc::Session cs = kb.sub(check);
    nxsvc::Session acc = cs.sub(cs.call(0));
    uint8_t buf[14] = {0xEE};
    CHECK_EQ(acc.call(11, nxsvc::Args().i64(0).buf_b(buf, sizeof buf)).result, 0u);
    const uint8_t want[14] = {6, 0, 0, 0, 0, 0, 0, 0, 'J', 0, 'o', 0, 0, 0};
    CHECK(std::memcmp(buf, want, sizeof want) == 0);
    std::vector<uint8_t> verdict(0x7D8, 0);
    CHECK_EQ(kb.call(103, nxsvc::Args().hmove(make_storage(creator, verdict))).result, 0u);
    nxsvc::Reply out = kb.call(101);
    REQUIRE(out.ok());
    nxsvc::Session os = kb.sub(out);
    nxsvc::Session res = os.sub(os.call(0));
    uint8_t text[8] = {0xEE};
    CHECK_EQ(res.call(11, nxsvc::Args().i64(0).buf_b(text, sizeof text)).result, 0u);
    const uint8_t done[8] = {0, 0, 0, 0, 'J', 'o', 0, 0};
    CHECK(std::memcmp(text, done, sizeof done) == 0);
    clear_config();
}

// The on-screen keyboard's handoff (swkbd_prompt.cpp): ask() waits on its own thread, pending() shows the open question to the keyboard,
// answer() with that id returns the text; a stale id changes nothing; a cancel returns false and leaves the text alone.
NXTEST(swkbdui_ask_answer) {
    namespace sk = services::swkbdui;
    CHECK(sk::pending(nullptr) == 0);
    auto wait_open = [] {
        uint64_t id = 0;
        for (int i = 0; i < 5000 && !(id = sk::pending(nullptr)); ++i) Sleep(1);
        return id;
    };
    struct Asked {   // shared with the thread: a question that never opens leaves the thread behind when the test returns
        sk::Request req;
        std::string got;
        std::atomic<bool> done{false};
        bool ok = false;
    };
    auto first = std::make_shared<Asked>();
    first->req.header = "Your name?";
    first->req.initial = "Jo";
    first->req.max_len = 10;
    std::thread t([first] { first->ok = sk::ask(first->req, &first->got); first->done = true; });
    const uint64_t id = wait_open();
    CHECK(id != 0);
    if (!id) { t.detach(); return; }
    sk::Request seen;
    CHECK(sk::pending(&seen) == id);
    CHECK(seen.header == "Your name?");
    CHECK(seen.initial == "Jo");
    CHECK(seen.max_len == 10u);
    sk::answer(id + 1, true, "wrong");               // not the open question: ignored
    Sleep(30);
    CHECK(!first->done.load());
    CHECK(sk::pending(nullptr) == id);
    sk::answer(id, true, "Josh");
    t.join();
    CHECK(first->ok);
    CHECK(first->got == "Josh");
    CHECK(sk::pending(nullptr) == 0);

    auto second = std::make_shared<Asked>();
    second->req = first->req;
    second->got = "unchanged";
    second->ok = true;
    std::thread t2([second] { second->ok = sk::ask(second->req, &second->got); });
    const uint64_t id2 = wait_open();
    CHECK(id2 > id);
    if (!id2) { t2.detach(); return; }
    sk::answer(id2, false, "ignored");
    t2.join();
    CHECK(!second->ok);
    CHECK(second->got == "unchanged");
    sk::answer(id2, true, "late");                   // already answered: no effect
    CHECK(sk::pending(nullptr) == 0);
}

// The game closes its keyboard while the question is open, and while it still waits behind another one.
NXTEST(swkbdui_cancel) {
    namespace sk = services::swkbdui;
    auto wait_open = [] {
        uint64_t id = 0;
        for (int i = 0; i < 5000 && !(id = sk::pending(nullptr)); ++i) Sleep(1);
        return id;
    };
    sk::Request a, b;
    a.header = "a";
    b.header = "b";
    a.cancelled = std::make_shared<std::atomic<bool>>(false);
    b.cancelled = std::make_shared<std::atomic<bool>>(false);
    std::string ta = "a", tb = "b";
    bool oka = true, okb = true;
    std::thread first([&] { oka = sk::ask(a, &ta); });
    const uint64_t id = wait_open();
    CHECK(id != 0);
    std::thread second([&] { okb = sk::ask(b, &tb); });
    Sleep(20);
    sk::cancel(b);                                   // still behind the first one
    second.join();
    CHECK(!okb);
    CHECK(sk::pending(nullptr) == id);
    sk::cancel(a);
    first.join();
    CHECK(!oka);
    CHECK(sk::pending(nullptr) == 0);
    sk::answer(id, true, "late");
    CHECK(ta == "a");
    CHECK(tb == "b");
    CHECK(!sk::ask(a, &ta));                         // cancelled before it was asked
    CHECK(sk::pending(nullptr) == 0);
}

NXTEST(am_desired_language) {
    nxsvc::Env env;
    clear_config();
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session app = proxy.sub(proxy.call(20));
    REQUIRE(app.valid());
    // The default language is AmericanEnglish: "en-US" as the little-endian u64 of its eight bytes (65 6E 2D 55 53 ...).
    CHECK_EQ(app.call(21).get<uint64_t>(0), 0x53552d6e65ull);

    // Japanese ("ja") when the game supports it.
    config_set("system", "language", "Japanese");
    config_set("title", "supported_languages", "Japanese,AmericanEnglish");
    services::profile_reload();
    CHECK_EQ(app.call(21).get<uint64_t>(0), 0x616aull);

    // Japanese is not supported by the game: the first language it does support, AmericanEnglish.
    config_set("title", "supported_languages", "AmericanEnglish");
    services::profile_reload();
    CHECK_EQ(app.call(21).get<uint64_t>(0), 0x53552d6e65ull);

    // Dutch, in a game with Japanese and British English: English, not the first of the list ("en-GB").
    config_set("system", "language", "Dutch");
    config_set("title", "supported_languages", "Japanese,French,BritishEnglish");
    services::profile_reload();
    CHECK_EQ(app.call(21).get<uint64_t>(0), 0x42472d6e65ull);
    config_set("title", "supported_languages", "Korean,French");      // no English at all: one the game has
    services::profile_reload();
    CHECK_EQ(app.call(21).get<uint64_t>(0), 0x7266ull);
    clear_config();
}

NXTEST(am_application_functions_fixed_replies) {
    nxsvc::Env env;
    clear_config();
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session app = proxy.sub(proxy.call(20));
    REQUIRE(app.valid());

    // GetDisplayVersion: "1.0.0", NUL-terminated, 16 bytes.
    nxsvc::Reply dv = app.call(23);
    CHECK_EQ(dv.result, 0u);
    REQUIRE(dv.out.size() >= 16);
    uint8_t want_dv[16] = {};   // the registered game's display version, NUL padded
    std::memcpy(want_dv, services::profile().display_version.c_str(), std::min<size_t>(services::profile().display_version.size(), 15));
    CHECK(std::memcmp(dv.out.data(), want_dv, 16) == 0);

    // NotifyRunning returns 1.
    CHECK_EQ(app.call(40).get<uint8_t>(0), 1u);

    // GetPseudoDeviceId: the fixed 16 bytes "NXRT-DEVICE-0001".
    nxsvc::Reply pd = app.call(50);
    CHECK_EQ(pd.result, 0u);
    REQUIRE(pd.out.size() >= 16);
    CHECK(std::memcmp(pd.out.data(), "NXRT-DEVICE-0001", 16) == 0);

    // GetPreviousProgramIndex: -1, launched by the system.
    CHECK_EQ(app.call(123).get<int32_t>(0), -1);

    // The events that never fire hand out a handle that is not signalled.
    nxsvc::Reply ne = app.call(150);
    REQUIRE(ne.copy.size() == 1);
    CHECK(!signalled(ne.copy[0]));
    kernel::handle_close(ne.copy[0]);

    // TryPop on the notification channel: no data, 128-2 = 0x480.
    CHECK_EQ(app.call(151).result, 0x480u);
    CHECK_EQ(app.call(141).result, 0x480u);

    // Accepted commands answer success.
    CHECK_EQ(app.call(22, nxsvc::Args().u32(0x2A2)).result, 0u);
    CHECK_EQ(app.call(33).result, 0u);
    CHECK_EQ(app.call(90, nxsvc::Args().u8(1)).result, 0u);
}

NXTEST(am_save_data_extend_and_size) {
    nxsvc::Env env;
    const std::string dir = (std::filesystem::temp_directory_path() / ("nxrt_am_extend_" + std::to_string(GetCurrentProcessId()))).string();
    std::filesystem::remove_all(dir);
    config_set("fs", "save_dir", dir.c_str());
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session app = proxy.sub(proxy.call(20));
    REQUIRE(app.valid());
    // Uid (lo 2, hi 1) at offset 8 after the u8 type; the sizes follow the uid: normal at 24, journal at 32.
    const uint64_t lo = 2, hi = 1;
    CHECK_EQ(app.call(25, nxsvc::Args().u8(1).pad(7).u64(lo).u64(hi).i64(0x1000).i64(0x200)).get<int64_t>(0), 0ll);
    nxsvc::Reply sz = app.call(26, nxsvc::Args().u8(1).pad(7).u64(lo).u64(hi));
    CHECK_EQ(sz.result, 0u);
    CHECK_EQ(sz.get<int64_t>(0), 0x1000ll);
    CHECK_EQ(sz.get<int64_t>(8), 0x200ll);
    // With a save there, the new sizes are kept in it: the next start (am without its state) still sees them.
    int64_t size = 0, journal = 0;
    CHECK_EQ(services::fsapi::ensure_account_save(2, 1, nullptr), 0u);
    CHECK_EQ(services::fsapi::account_save_size(2, 1, &size, &journal), 0u);
    const int64_t more = size + 0x10000, more_journal = journal + 0x4000;
    CHECK_EQ(app.call(25, nxsvc::Args().u8(1).pad(7).u64(lo).u64(hi).i64(more).i64(more_journal)).result, 0u);
    CHECK_EQ(services::fsapi::account_save_size(2, 1, &size, &journal), 0u);
    CHECK_EQ(size, more);
    CHECK_EQ(journal, more_journal);
    std::filesystem::remove_all(dir);
    clear_config();
}

NXTEST(am_ensure_save_data) {
    nxsvc::Env env;
    const std::string dir = (std::filesystem::temp_directory_path() / ("nxrt_am_save_" + std::to_string(GetCurrentProcessId()))).string();
    std::filesystem::remove_all(dir);
    config_set("fs", "save_dir", dir.c_str());
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session app = proxy.sub(proxy.call(20));
    REQUIRE(app.valid());
    int64_t size = 0, journal = 0;
    CHECK(services::fsapi::account_save_size(1, 2, &size, &journal) != 0);          // nothing there yet
    // EnsureSaveData(Uid: first u64 = hi 1, second = lo 2): creates the account save data, nothing missing.
    nxsvc::Reply r = app.call(20, nxsvc::Args().u64(1).u64(2));
    CHECK_EQ(r.result, 0u);
    CHECK_EQ(r.get<uint64_t>(0), 0ull);
    CHECK_EQ(services::fsapi::account_save_size(1, 2, &size, &journal), 0u);
    const int64_t want_size = static_cast<int64_t>(services::profile().account_save_size);
    const int64_t want_journal = static_cast<int64_t>(services::profile().account_save_journal);
    CHECK_EQ(size, want_size);
    // GetSaveDataSize(type 1 = account, Uid) -> normal, journal
    r = app.call(26, nxsvc::Args().u8(1).align(8).u64(1).u64(2));
    CHECK_EQ(r.result, 0u);
    CHECK_EQ(r.get<int64_t>(0), want_size);
    CHECK_EQ(r.get<int64_t>(8), want_journal);
    std::filesystem::remove_all(dir);
    clear_config();
}

NXTEST(am_common_stubs_accepted) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session common = proxy.sub(proxy.call(0));
    REQUIRE(common.valid());
    // GetThisAppletKind (u64) and GetBootMode (u8) are accepted and answer zeros.
    nxsvc::Reply k = common.call(2);
    CHECK_EQ(k.result, 0u);
    CHECK_EQ(k.get<uint64_t>(0), 0ull);
    CHECK_EQ(common.call(12).result, 0u);
    CHECK_EQ(common.call(52, nxsvc::Args().u8(1)).result, 0u);
    CHECK_EQ(common.call(900, nxsvc::Args().u8(1)).result, 0u);
    // VR mode is real state: it reports what was set.
    CHECK_EQ(common.call(50).get<uint8_t>(0), 0u);
    CHECK_EQ(common.call(51, nxsvc::Args().u8(1)).result, 0u);
    CHECK_EQ(common.call(50).get<uint8_t>(0), 1u);
    CHECK_EQ(common.call(54).result, 0u);
    CHECK_EQ(common.call(50).get<uint8_t>(0), 0u);
}

NXTEST(am_resolution_follows_mode_and_override) {
    nxsvc::Env env;
    clear_config();
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session common = proxy.sub(proxy.call(0));
    REQUIRE(common.valid());
    // Handheld: 1280 x 720, and the performance mode reads Handheld (0).
    amctl::set_docked(false);
    CHECK_EQ(common.call(60).get<int32_t>(0), 1280);
    CHECK_EQ(common.call(60).get<int32_t>(4), 720);
    CHECK_EQ(common.call(6).get<uint32_t>(0), 0u);
    amctl::set_docked(true);
    // [am] resolution = WxH overrides the default.
    config_set("am", "resolution", "2560x1440");
    CHECK_EQ(common.call(60).get<int32_t>(0), 2560);
    CHECK_EQ(common.call(60).get<int32_t>(4), 1440);
    clear_config();
}

// GetCurrentPerformanceConfiguration (91) answers apm's configuration of the mode: Boost in the dock, Normal without.
NXTEST(am_performance_configuration) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session getter = proxy.sub(proxy.call(0));
    REQUIRE(getter.valid());
    amctl::set_docked(false);
    CHECK_EQ(getter.call(91).get<uint32_t>(0), 0x00020003u);
    amctl::set_docked(true);
    CHECK_EQ(getter.call(91).get<uint32_t>(0), 0x00020004u);
}

// CreateHandleStorage (12) keeps its transfer memory: OpenTransferStorage (1) gives the size and a handle to it. Another storage has none.
NXTEST(am_transfer_storage) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session creator = proxy.sub(proxy.call(11));
    REQUIRE(creator.valid());
    std::vector<uint8_t> bytes(0x2000, 7);
    auto tm = std::make_shared<kernel::KTransferMemory>();
    tm->addr = reinterpret_cast<uint64_t>(bytes.data());
    tm->size = bytes.size();
    const uint32_t h = kernel::handle_add(tm);
    nxsvc::Session storage = creator.sub(creator.call(12, nxsvc::Args().i64(0x1800).hcopy(h)));
    REQUIRE(storage.valid());
    nxsvc::Session acc = storage.sub(storage.call(1));
    REQUIRE(acc.valid());
    CHECK_EQ(acc.call(0).get<int64_t>(0), 0x1800ll);
    nxsvc::Reply r = acc.call(1);
    CHECK_EQ(r.result, 0u);
    CHECK_EQ(r.get<int64_t>(0), 0x1800ll);
    REQUIRE(r.copy.size() == 1);
    CHECK(kernel::handle_as<kernel::KTransferMemory>(r.copy[0]) == tm);
    // ResultInvalidStorageType, 128-511 = 0x3FE80
    nxsvc::Session plain = creator.sub(creator.call(10, nxsvc::Args().i64(0x20)));
    REQUIRE(plain.valid());
    CHECK_EQ(plain.call(1).result, 0x3FE80u);
}

// A browser applet answers that the player closed the page, in the form the caller's library version reads (nn::web).
NXTEST(am_web_applet_output) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session creator = proxy.sub(proxy.call(11));
    REQUIRE(creator.valid());
    const auto run = [&](uint32_t id, uint32_t version, uint32_t shim) {
        std::vector<uint8_t> common(0x20, 0), arg(0x2000, 0);
        std::memcpy(&common[8], &version, 4);
        std::memcpy(&arg[4], &shim, 4);
        nxsvc::Session a = creator.sub(creator.call(0, nxsvc::Args().u32(id).u32(0)));
        a.call(100, nxsvc::Args().hmove(make_storage(creator, common)));
        a.call(100, nxsvc::Args().hmove(make_storage(creator, arg)));
        a.call(10);
        CHECK_EQ(a.call(30).result, 0u);
        nxsvc::Session out = a.sub(a.call(101));
        std::vector<uint8_t> data;
        if (!out.valid()) return data;
        nxsvc::Session acc = out.sub(out.call(0));
        data.resize(static_cast<size_t>(acc.call(0).get<int64_t>(0)));
        acc.call(11, nxsvc::Args().i64(0).buf_b(data.data(), data.size()));
        return data;
    };
    std::vector<uint8_t> d = run(0x13, 0x80000, 5);            // ShowWebPage of SDK 8: a header of one entry, the exit reason 0
    REQUIRE(d.size() == 0x2000);
    const uint8_t want[20] = {1, 0, 0, 0, 5, 0, 0, 0, 1, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(std::memcmp(d.data(), want, sizeof want) == 0);
    CHECK_EQ(run(0x1000018, 0x30000, 4).size(), size_t{0x2000});   // the share page
    CHECK_EQ(run(0x13, 0x30000, 5).size(), size_t{0x1010});        // an older ShowWebPage: WebCommonReturnValue
    d = run(0x17, 0x80000, 3);                                     // an offline page
    REQUIRE(d.size() == 0x1010);
    CHECK(std::all_of(d.begin(), d.end(), [](uint8_t v) { return v == 0; }));
}

// CreateMovieMaker (1000): the interfaces nn::album::InitializeMovieMaker opens are there, a recording is refused (capsrv 206-1023).
NXTEST(am_movie_maker_refuses_recording) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session app = proxy.sub(proxy.call(20));
    REQUIRE(app.valid());
    CHECK_EQ(app.call(1000, nxsvc::Args().u64(0x1000)).result, kernel::kInvalidHandle);   // no transfer memory
    const uint32_t h = kernel::handle_add(std::make_shared<kernel::KTransferMemory>());
    nxsvc::Session maker = app.sub(app.call(1000, nxsvc::Args().u64(0x1000).hcopy(h)));
    REQUIRE(maker.valid());
    const uint64_t layer = maker.call(1).get<uint64_t>(0);
    CHECK(layer != 0);
    nxsvc::Session grc = maker.sub(maker.call(0));
    REQUIRE(grc.valid());
    nxsvc::Session binder = grc.sub(grc.call(2));
    CHECK(binder.valid());
    CHECK_EQ(grc.call(9, nxsvc::Args().u64(0x80000)).result, 0u);
    nxsvc::Reply r = grc.call(10, nxsvc::Args().u64(layer));
    CHECK_EQ(r.result, 0u);
    CHECK(r.get<int32_t>(0) > 0);
    CHECK_EQ(binder.call(2, nxsvc::Args().i32(r.get<int32_t>(0)).u32(0)).result, 0u);     // the layer is there: its event
    CHECK_EQ(grc.call(50, nxsvc::Args().u64(layer)).copy.size(), size_t{1});
    CHECK_EQ(grc.call(20, nxsvc::Args().u64(layer)).result, 206u | (1023u << 9));
    CHECK_EQ(grc.call(30, nxsvc::Args().u64(layer)).result, 0u);
    CHECK_EQ(grc.call(11, nxsvc::Args().u64(layer)).result, 0u);
}

// [am] follow_focus: a lost focus reaches the game after half a second, the return at once, and nothing happens with the setting off.
NXTEST(am_follows_the_window_focus_when_asked) {
    nxsvc::Env env;
    amctl::follow_window_focus(false, 1000);
    amctl::follow_window_focus(false, 9000);
    CHECK(amctl::in_focus());
    nxrt::config_set("am", "follow_focus", "1");
    amctl::follow_window_focus(true, 10000);
    amctl::follow_window_focus(false, 10010);
    amctl::follow_window_focus(false, 10400);
    CHECK(amctl::in_focus());
    amctl::follow_window_focus(true, 10410);                 // it was only a moment
    amctl::follow_window_focus(false, 10420);
    amctl::follow_window_focus(false, 10900);
    CHECK(amctl::in_focus());
    amctl::follow_window_focus(false, 10920);
    CHECK(!amctl::in_focus());
    amctl::follow_window_focus(true, 10921);
    CHECK(amctl::in_focus());
    nxrt::config_set("am", "follow_focus", "0");
}

// The game hears that it has the focus again once an applet has ended and its answer was taken; not after one without a screen, and not when it
// asked not to be told.
NXTEST(am_focus_comes_back_after_an_applet) {
    nxsvc::Env env;
    nxsvc::Session proxy = open_proxy();
    REQUIRE(proxy.valid());
    nxsvc::Session common = proxy.sub(proxy.call(0)), self = proxy.sub(proxy.call(1)), creator = proxy.sub(proxy.call(11));
    REQUIRE(common.valid() && self.valid() && creator.valid());
    while (common.call(1).ok()) {}
    const auto start = [&](uint32_t id, uint32_t mode) {
        nxsvc::Session a = creator.sub(creator.call(0, nxsvc::Args().u32(id).u32(mode)));
        a.call(10);
        return a;
    };
    {
        nxsvc::Session a = start(0x1000014, 0);                 // the shop: nothing to take
        CHECK_EQ(common.call(1).get<uint32_t>(0), 15u);
        CHECK(!common.call(1).ok());
    }
    {
        nxsvc::Session a = start(0x1000032, 4);                 // Switch 2's browser, hidden at first
        CHECK(!common.call(1).ok());
        nxsvc::Session out = a.sub(a.call(101));
        REQUIRE(out.valid());
        nxsvc::Session acc = out.sub(out.call(0));
        CHECK_EQ(acc.call(0).get<int64_t>(0), int64_t{0x1010});
        CHECK_EQ(common.call(1).get<uint32_t>(0), 15u);
        CHECK(!a.call(101).ok());
        CHECK(!common.call(1).ok());                           // once
    }
    start(0x1000014, 2);
    CHECK(!common.call(1).ok());
    CHECK(self.call(13, nxsvc::Args().u8(0).u8(0).u8(1)).ok());
    start(0x1000014, 0);
    CHECK(!common.call(1).ok());
    CHECK(common.call(600).ok() && common.call(600).out.size() >= 12);
}
