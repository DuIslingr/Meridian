// SPDX-License-Identifier: GPL-3.0-or-later
// hid service (S3c): IPC replies and the shared-memory contents after activation and sampling.
// Every request byte and every shared-memory offset in this file is written out by hand from the Ryujinx struct layouts
// (refs ryubing Types/SharedMemory: SharedMemory.cs, Common/RingLifo.cs, Npad/NpadInternalState.cs, Npad/NpadCommonState.cs,
// TouchScreen/*.cs) and from the Switchbrew "HID services" argument tables. None of them is read from the service's own code.
#include <chrono>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include "../src/services/hid_shm.h"
#include "nxrt/config.h"
#include "nxrt/input_source.h"
#include "nxrt/jc2_mouse.h"
#include "svc_test_util.h"

NXTEST_GROUP(svc_hid)

using namespace nxrt;

namespace {

// ---- layout, written by hand --------------------------------------------------------------------------------------------------------
constexpr uint64_t kShmSize = 0x40000;               // Switchbrew HID Shared Memory size; Ryujinx SharedMemory StructLayout Size
constexpr uint64_t kTouchScreen = 0x400;             // Ryujinx SharedMemory.TouchScreen FieldOffset
constexpr uint64_t kNpads = 0x9A00;                  // Ryujinx SharedMemory.Npads FieldOffset (player 1 entry)
constexpr uint64_t kNpadStride = 0x5000;             // Ryujinx NpadState Size
constexpr uint64_t kHandheldEntry = 8;               // Ryujinx PlayerIndex.Handheld
constexpr uint64_t kFullKeyLifo = 0x28;              // Ryujinx NpadInternalState.FullKey (after StyleSet, JoyAssignmentMode, colours)
constexpr uint64_t kHandheldLifo = 0x378;            // Ryujinx NpadInternalState.Handheld (FullKey + 0x350)
constexpr uint64_t kStyleSet = 0x0;                  // Ryujinx NpadInternalState.StyleSet (u32)
constexpr uint64_t kRingIndex = 0x10;                // RingLifo: {unused, bufferCount, index, count}, u64 each
constexpr uint64_t kRingCount = 0x18;
constexpr uint64_t kRingEntries = 0x20;              // first AtomicStorage<T>
constexpr uint64_t kCommonStorage = 0x30;            // AtomicStorage<NpadCommonState>: u64 sampling + 0x28 state
constexpr uint64_t kTouchStorage = 0x298;            // AtomicStorage<TouchScreenState>: u64 sampling + 0x290 state
constexpr uint64_t kEntrySampling = 0x8;             // the state's sampling number (AtomicStorage's own is a sequence lock: 2n)
constexpr uint64_t kEntrySeqLock = 0x0;              // AtomicStorage.SamplingNumber: even when stable
constexpr uint64_t kEntryButtons = 0x10;             // NpadCommonState.Buttons at state + 0x8
constexpr uint64_t kEntryStickL = 0x18;              // NpadCommonState.AnalogStickL at state + 0x10 (int32 x, int32 y)
constexpr uint64_t kEntryAttributes = 0x28;          // NpadCommonState.Attributes at state + 0x20
constexpr uint64_t kTouchCount = 0x10;               // TouchScreenState.TouchesCount at state + 0x8
constexpr uint64_t kTouch0Finger = 0x24;             // TouchState.FingerId at touch + 0xC; touch 0 starts at state + 0x10
constexpr uint64_t kTouch0X = 0x28;                  // TouchState.X at touch + 0x10
constexpr uint64_t kTouch0Y = 0x2C;                  // TouchState.Y at touch + 0x14
// NpadStyleTag and NpadButton bits (Ryujinx NpadStyleTag.cs, NpadButton.cs; Switchbrew NpadStyleTag / NpadButton).
constexpr uint32_t kTagFullKey = 1u << 0;
constexpr uint32_t kTagHandheld = 1u << 1;
constexpr uint32_t kTagJoyDual = 1u << 2;
constexpr uint64_t kButtonA = 1ull << 0;
constexpr uint64_t kButtonB = 1ull << 1;
constexpr uint64_t kButtonStickLDown = 1ull << 19;
// NpadAttribute: IsConnected 1 << 0, IsWired 1 << 1.
constexpr uint32_t kAttrConnected = 1u << 0;
constexpr uint32_t kAttrWired = 1u << 1;
// Argument layouts (Switchbrew HID services): SetSupportedNpadStyleSet takes a u32 style and a u64 AppletResourceUserId (at 8).
constexpr uint64_t kAruid = 0x1234;

uint64_t rd64(const uint8_t* p, uint64_t off) {
    uint64_t v = 0;
    std::memcpy(&v, p + off, 8);
    return v;
}
uint32_t rd32(const uint8_t* p, uint64_t off) {
    uint32_t v = 0;
    std::memcpy(&v, p + off, 4);
    return v;
}
int32_t rd32s(const uint8_t* p, uint64_t off) {
    int32_t v = 0;
    std::memcpy(&v, p + off, 4);
    return v;
}

// Address of the latest entry of a ring whose entries are `stride` bytes apart.
const uint8_t* latest_entry(const uint8_t* ring, uint64_t stride) {
    return ring + kRingEntries + rd64(ring, kRingIndex) * stride;
}
// Address of the entry `back` samples before the latest one.
const uint8_t* entry_back(const uint8_t* ring, uint64_t stride, uint64_t back) {
    const uint64_t idx = (rd64(ring, kRingIndex) + 17 - back) % 17;
    return ring + kRingEntries + idx * stride;
}

// Ties a test to one input source and clears it afterwards, also when a REQUIRE returns early.
struct SourceGuard {
    ~SourceGuard() { hid::set_input_source(nullptr); }
};

struct Hid {
    nxsvc::Session service;   // nn::hid::IHidServer
    nxsvc::Session resource;  // nn::hid::IAppletResource
    uint32_t shm_handle = 0;
    uint8_t* shm = nullptr;   // host view of the shared memory
};

// CreateAppletResource (cmd 0, PID + u64 aruid), then GetSharedMemoryHandle (IAppletResource cmd 0).
bool open_hid(Hid& out) {
    out.service = nxsvc::connect("hid");
    if (!out.service.valid()) return false;
    nxsvc::Reply r = out.service.call(0, nxsvc::Args().with_pid().u64(kAruid));
    if (!r.ok() || r.move.size() != 1) return false;
    out.resource = out.service.sub(r);
    nxsvc::Reply m = out.resource.call(0);
    if (!m.ok() || m.copy.size() != 1) return false;
    out.shm_handle = m.copy[0];
    auto obj = kernel::handle_as<kernel::KSharedMemory>(out.shm_handle);
    if (!obj) return false;
    out.shm = reinterpret_cast<uint8_t*>(obj->host);
    return out.shm != nullptr;
}

// ActivateNpad (cmd 103) and SetSupportedNpadStyleSet (cmd 100, u32 style, aruid at 8).
bool activate_npad(Hid& h, uint32_t styles) {
    if (!h.service.call(103, nxsvc::Args().with_pid().u64(kAruid)).ok()) return false;
    return h.service.call(100, nxsvc::Args().with_pid().u32(styles).align(8).u64(kAruid)).ok();
}

}  // namespace

NXTEST(hid_shared_memory_handle) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    Hid h;
    REQUIRE(open_hid(h));
    auto obj = kernel::handle_as<kernel::KSharedMemory>(h.shm_handle);
    REQUIRE(obj != nullptr);
    CHECK_EQ(obj->size, kShmSize);
}

NXTEST(hid_fullkey_pad_sample) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    SourceGuard guard;
    auto src = std::make_shared<hid::ManualInputSource>();
    hid::set_input_source(src);
    Hid h;
    REQUIRE(open_hid(h));
    REQUIRE(activate_npad(h, kTagFullKey | kTagHandheld | kTagJoyDual));
    nxsvc::Reply g = h.service.call(101, nxsvc::Args().with_pid().u64(kAruid));
    REQUIRE(g.ok());
    CHECK_EQ(g.get<uint32_t>(0), kTagFullKey | kTagHandheld | kTagJoyDual);

    // Player 1 as a FullKey pad, left stick pushed hard down (y = -20000 is past half range), A pressed.
    src->connect(0, hid::NpadStyle::FullKey);
    hid::InputSnapshot s = src->get();
    s.npad[0].left.x = 1000;
    s.npad[0].left.y = -20000;
    src->set(s);
    src->press(0, hid::btn(hid::kBtnA));

    services::hid_sample_once();
    services::hid_sample_once();

    const uint8_t* player1 = h.shm + kNpads;
    CHECK_EQ(rd32(player1, kStyleSet), kTagFullKey);
    const uint8_t* lifo = player1 + kFullKeyLifo;
    CHECK_EQ(rd64(lifo, kRingCount), 2u);
    const uint8_t* last = latest_entry(lifo, kCommonStorage);
    CHECK_EQ(rd64(last, kEntrySampling), 2u);
    CHECK_EQ(rd64(last, kEntrySeqLock), 4u);
    CHECK((rd64(last, kEntryButtons) & kButtonA) != 0);
    CHECK((rd64(last, kEntryButtons) & kButtonStickLDown) != 0);
    CHECK_EQ(rd32s(last, kEntryStickL), 1000);
    CHECK_EQ(rd32s(last, kEntryStickL + 4), -20000);
    CHECK_EQ(rd32(last, kEntryAttributes) & (kAttrConnected | kAttrWired), kAttrConnected | kAttrWired);
    // The sample before it carries sampling number 1 and the same press.
    const uint8_t* before = entry_back(lifo, kCommonStorage, 1);
    CHECK_EQ(rd64(before, kEntrySampling), 1u);
    CHECK((rd64(before, kEntryButtons) & kButtonA) != 0);
}

NXTEST(hid_disconnect_clears_attributes) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    SourceGuard guard;
    auto src = std::make_shared<hid::ManualInputSource>();
    hid::set_input_source(src);
    Hid h;
    REQUIRE(open_hid(h));
    REQUIRE(activate_npad(h, kTagFullKey));
    src->connect(0, hid::NpadStyle::FullKey);
    services::hid_sample_once();

    hid::InputSnapshot s = src->get();
    s.npad[0].connected = false;
    src->set(s);
    services::hid_sample_once();
    const uint8_t* player1 = h.shm + kNpads;
    CHECK_EQ(rd32(player1, kStyleSet), 0u);
    const uint8_t* last = latest_entry(player1 + kFullKeyLifo, kCommonStorage);
    CHECK_EQ(rd32(last, kEntryAttributes), 0u);
    CHECK_EQ(rd64(last, kEntrySampling), 2u);
}

NXTEST(hid_default_pad_without_source) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    SourceGuard guard;
    config_clear();
    services::profile_reload();   // docked by default: no handheld pad
    Hid h;
    REQUIRE(open_hid(h));
    REQUIRE(activate_npad(h, kTagFullKey));
    services::hid_sample_once();
    const uint8_t* player1 = h.shm + kNpads;
    CHECK_EQ(rd32(player1, kStyleSet), kTagFullKey);
    CHECK_EQ(rd64(latest_entry(player1 + kFullKeyLifo, kCommonStorage), kEntrySampling), 1u);
    CHECK_EQ(rd32(h.shm + kNpads + kHandheldEntry * kNpadStride, kStyleSet), 0u);
}

NXTEST(hid_handheld_entry_in_handheld_mode) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    SourceGuard guard;
    config_clear();
    config_set("am", "operation_mode", "handheld");
    services::profile_reload();
    auto src = std::make_shared<hid::ManualInputSource>();
    hid::set_input_source(src);
    Hid h;
    REQUIRE(open_hid(h));
    REQUIRE(activate_npad(h, kTagFullKey | kTagHandheld));
    src->connect(hid::kNpadSlotHandheld, hid::NpadStyle::Handheld);
    src->press(hid::kNpadSlotHandheld, hid::btn(hid::kBtnB));
    services::hid_sample_once();

    const uint8_t* handheld = h.shm + kNpads + kHandheldEntry * kNpadStride;
    CHECK_EQ(rd32(handheld, kStyleSet), kTagHandheld);
    const uint8_t* last = latest_entry(handheld + kHandheldLifo, kCommonStorage);
    CHECK_EQ(rd64(last, kEntrySampling), 1u);
    CHECK((rd64(last, kEntryButtons) & kButtonB) != 0);

    config_clear();
    services::profile_reload();
}

NXTEST(hid_touch_screen_entry) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    SourceGuard guard;
    auto src = std::make_shared<hid::ManualInputSource>();
    hid::set_input_source(src);
    Hid h;
    REQUIRE(open_hid(h));
    // ActivateTouchScreen (cmd 11): PID and the aruid.
    REQUIRE(h.service.call(11, nxsvc::Args().with_pid().u64(kAruid)).ok());

    hid::InputSnapshot s = src->get();
    s.touch.count = 1;
    s.touch.fingers[0].id = 3;
    s.touch.fingers[0].x = 640;
    s.touch.fingers[0].y = 360;
    src->set(s);
    services::hid_sample_once();

    const uint8_t* touch = h.shm + kTouchScreen;
    CHECK_EQ(rd64(touch, kRingCount), 1u);
    const uint8_t* last = latest_entry(touch, kTouchStorage);
    CHECK_EQ(rd64(last, kEntrySampling), 1u);
    CHECK_EQ(rd32(last, kTouchCount), 1u);
    CHECK_EQ(rd32(last, kTouch0Finger), 3u);
    CHECK_EQ(rd32(last, kTouch0X), 640u);
    CHECK_EQ(rd32(last, kTouch0Y), 360u);
    // The first sample is the finger's start, the one after its last its end, at the same place.
    constexpr uint64_t kTouch0Attributes = kTouch0Finger - 4, kTouchSize = 0x28;
    CHECK_EQ(rd32(last, kTouch0Attributes), 1u);
    services::hid_sample_once();
    CHECK_EQ(rd32(latest_entry(touch, kTouchStorage), kTouch0Attributes), 0u);
    s.touch.fingers[0].id = 4;                        // another finger at once: one ends, one starts
    s.touch.fingers[0].x = 10;
    src->set(s);
    services::hid_sample_once();
    last = latest_entry(touch, kTouchStorage);
    CHECK_EQ(rd32(last, kTouchCount), 2u);
    CHECK_EQ(rd32(last, kTouch0Finger), 4u);
    CHECK_EQ(rd32(last, kTouch0Attributes), 1u);
    CHECK_EQ(rd32(last, kTouch0Finger + kTouchSize), 3u);
    CHECK_EQ(rd32(last, kTouch0Attributes + kTouchSize), 2u);
    CHECK_EQ(rd32(last, kTouch0X + kTouchSize), 640u);
    s.touch.count = 0;
    src->set(s);
    services::hid_sample_once();
    last = latest_entry(touch, kTouchStorage);
    CHECK_EQ(rd32(last, kTouchCount), 1u);
    CHECK_EQ(rd32(last, kTouch0Attributes), 2u);
    services::hid_sample_once();
    CHECK_EQ(rd32(latest_entry(touch, kTouchStorage), kTouchCount), 0u);
}

NXTEST(hid_hold_type_is_in_the_shared_memory) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    Hid h;
    REQUIRE(open_hid(h));
    constexpr uint64_t kHoldType = 0x3E208;
    CHECK_EQ(rd32(h.shm, kHoldType), 0u);             // vertical
    CHECK(h.service.call(120, nxsvc::Args().with_pid().u64(kAruid).u64(1)).ok());
    CHECK_EQ(rd32(h.shm, kHoldType), 1u);
    CHECK_EQ(rd32(h.shm, kHoldType + 4), 1u);
}

// ---- vibration sink: SendVibrationValue (cmd 201) forwards the value to nxrt::hid::set_vibration_sink ---------------------------------
namespace {

struct VibrationSeen {
    int calls = 0;
    uint32_t slot = 0;
    int hand = -1;
    hid::VibrationValue v;
};
void record_vibration(uint32_t slot, int hand, const hid::VibrationValue& v, void* user) {
    auto* seen = static_cast<VibrationSeen*>(user);
    seen->calls++;
    seen->slot = slot;
    seen->hand = hand;
    seen->v = v;
}
// Removes the vibration sink when a REQUIRE returns early.
struct VibrationSinkGuard {
    ~VibrationSinkGuard() { hid::set_vibration_sink(nullptr); }
};

}  // namespace

NXTEST(hid_send_vibration_value_reaches_sink) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    VibrationSinkGuard guard;
    VibrationSeen seen;
    hid::set_vibration_sink(&record_vibration, &seen);
    Hid h;
    REQUIRE(open_hid(h));
    // Handle (u32): device type 3 (FullKey / LRA), npad id 0 (player 1), position 0 (left). Then the VibrationValue (amp_low, freq_low,
    // amp_high, freq_high) and the aruid, which the service does not use.
    constexpr uint32_t kHandleP1Left = 0x3;
    auto send = [&]() {
        return h.service.call(201, nxsvc::Args().with_pid().u32(kHandleP1Left).f32(0.5f).f32(160.0f).f32(0.25f).f32(320.0f).align(8).u64(kAruid));
    };
    REQUIRE(send().ok());
    CHECK_EQ(seen.calls, 1);
    CHECK_EQ(seen.slot, 0u);
    CHECK_EQ(seen.hand, 0);
    CHECK_EQ(seen.v.amp_low, 0.5f);
    CHECK_EQ(seen.v.freq_low, 160.0f);
    CHECK_EQ(seen.v.amp_high, 0.25f);
    CHECK_EQ(seen.v.freq_high, 320.0f);

    // Sink removed: the command is still accepted and nothing is delivered.
    hid::set_vibration_sink(nullptr);
    REQUIRE(send().ok());
    CHECK_EQ(seen.calls, 1);
}

// The sink is told which amplitudes were made for a Switch 2 controller: command 214, and 213 with a mode other than 0.
NXTEST(hid_vibration_says_which_console_it_was_made_for) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    VibrationSinkGuard guard;
    VibrationSeen seen;
    hid::set_vibration_sink(&record_vibration, &seen);
    Hid h;
    REQUIRE(open_hid(h));
    const uint32_t handle = 0x3;
    const float value[4] = {0.5f, 160.0f, 0.25f, 320.0f};
    REQUIRE(h.service.call(206, nxsvc::Args().u64(kAruid).u64(0).buf_a(&handle, sizeof handle).buf_a(value, sizeof value)).ok());
    CHECK(!seen.v.switch2);
    REQUIRE(h.service.call(214, nxsvc::Args().u64(kAruid).u64(2).buf_a(&handle, sizeof handle).buf_a(value, sizeof value)).ok());
    CHECK(seen.v.switch2);
    for (uint64_t mode : {0ull, 2ull}) {
        REQUIRE(h.service.call(213, nxsvc::Args().with_pid().u32(handle).align(8).u64(mode).bytes(value, sizeof value).u64(kAruid)).ok());
        CHECK_EQ(seen.v.switch2, mode != 0);
        CHECK_EQ(seen.v.amp_low, 0.5f);
        CHECK_EQ(seen.v.freq_high, 320.0f);
    }
    CHECK_EQ(seen.calls, 4);
    CHECK_EQ(h.service.call(220, nxsvc::Args().u32(handle)).get<uint8_t>(0), uint8_t{1});
}

// SetNpadCaptureButtonAssignment (135) and ClearNpadCaptureButtonAssignment (136): accepted, no output.
NXTEST(hid_capture_button_assignment) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    Hid h;
    REQUIRE(open_hid(h));
    CHECK_EQ(h.service.call(135, nxsvc::Args().with_pid().u32(1).align(8).u64(kAruid).u64(1)).result, 0u);
    CHECK_EQ(h.service.call(136, nxsvc::Args().with_pid().u64(kAruid)).result, 0u);
}

// PermitVibration (204) with false: the pad is stopped, and later values are kept but not sent.
NXTEST(hid_vibration_not_permitted) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    VibrationSinkGuard guard;
    VibrationSeen seen;
    hid::set_vibration_sink(&record_vibration, &seen);
    Hid h;
    REQUIRE(open_hid(h));
    const uint32_t handle = 0x3;
    const float value[4] = {0.5f, 160.0f, 0.25f, 320.0f};
    auto send = [&] {
        CHECK(h.service.call(201, nxsvc::Args().with_pid().u32(handle).bytes(value, sizeof value).align(8).u64(kAruid)).ok());
        for (uint32_t cmd : {206u, 214u})
            CHECK(h.service.call(cmd, nxsvc::Args().u64(kAruid).u64(2).buf_a(&handle, sizeof handle).buf_a(value, sizeof value)).ok());
    };
    send();
    CHECK_EQ(seen.calls, 3);
    REQUIRE(h.service.call(204, nxsvc::Args().u8(0)).ok());
    CHECK_EQ(seen.calls, 4);
    CHECK_EQ(seen.v.amp_low, 0.0f);
    CHECK_EQ(seen.v.amp_high, 0.0f);
    send();
    CHECK_EQ(seen.calls, 4);
    REQUIRE(h.service.call(204, nxsvc::Args().u8(1)).ok());
    CHECK_EQ(seen.calls, 4);
    send();
    CHECK_EQ(seen.calls, 7);
    CHECK_EQ(seen.v.amp_low, 0.5f);
}

// What a game sets for a six-axis sensor handle is what it reads back; another handle and a reset one answer zeros.
NXTEST(hid_six_axis_settings_are_kept) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    Hid h;
    REQUIRE(open_hid(h));
    const uint32_t a = 0x10003, b = 0x20003;
    auto read = [&](uint32_t cmd, uint32_t handle) { return h.service.call(cmd, nxsvc::Args().with_pid().u32(handle).align(8).u64(kAruid)); };
    for (uint32_t cmd : {70u, 73u}) {                    // two floats
        CHECK_EQ(read(cmd + 1, a).get<uint64_t>(0), 0ull);
        REQUIRE(h.service.call(cmd, nxsvc::Args().with_pid().u32(a).f32(0.75f).f32(0.5f).align(8).u64(kAruid)).ok());
        CHECK_EQ(read(cmd + 1, a).get<float>(0), 0.75f);
        CHECK_EQ(read(cmd + 1, a).get<float>(4), 0.5f);
        CHECK_EQ(read(cmd + 1, b).get<uint64_t>(0), 0ull);
    }
    for (uint32_t cmd : {76u, 79u}) {                    // a mode
        REQUIRE(h.service.call(cmd, nxsvc::Args().with_pid().u32(a).u32(cmd).align(8).u64(kAruid)).ok());
        CHECK_EQ(read(cmd + 1, a).get<uint32_t>(0), cmd);
        CHECK_EQ(read(cmd + 1, b).get<uint32_t>(0), 0u);
    }
    REQUIRE(read(81, a).ok());                           // ResetGyroscopeZeroDriftMode leaves the rest alone
    CHECK_EQ(read(80, a).get<uint32_t>(0), 0u);
    CHECK_EQ(read(77, a).get<uint32_t>(0), 76u);
    CHECK_EQ(read(71, a).get<float>(0), 0.75f);
}

// SetNpadCommunicationMode (1000): the aruid, then the mode.
NXTEST(hid_communication_mode) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    Hid h;
    REQUIRE(open_hid(h));
    REQUIRE(h.service.call(1000, nxsvc::Args().with_pid().u64(kAruid).i64(2)).ok());
    CHECK_EQ(h.service.call(1001).get<int64_t>(0), 2ll);
}

// GetMouseState (3150) answers the last sample, and zeros without a mouse.
NXTEST(hid_mouse_state) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    SourceGuard guard;
    auto src = std::make_shared<hid::ManualInputSource>();
    hid::set_input_source(src);
    Hid h;
    REQUIRE(open_hid(h));
    hid::InputSnapshot s = src->get();
    s.mouse.x = 300;
    s.mouse.y = 200;
    s.mouse.buttons = 1;
    s.mouse.connected = true;
    src->set(s);
    services::hid_sample_once();
    nxsvc::Reply r = h.service.call(3150, nxsvc::Args().u64(kAruid).pad(12));
    REQUIRE(r.ok());
    CHECK_EQ(r.get<int32_t>(0x8), 300);
    CHECK_EQ(r.get<int32_t>(0xC), 200);
    CHECK_EQ(r.get<uint32_t>(0x20), 1u);
    CHECK_EQ(r.get<uint32_t>(0x24), 2u);                 // connected
    s.mouse.connected = false;
    src->set(s);
    services::hid_sample_once();
    r = h.service.call(3150, nxsvc::Args().u64(kAruid).pad(12));
    REQUIRE(r.ok());
    CHECK_EQ(r.get<int32_t>(0x8), 0);
    CHECK_EQ(r.get<uint32_t>(0x24), 0u);
}

// The time in a motion sample: the real one when a sample is a little late, one step (5 ms) after a pause.
NXTEST(hid_motion_sample_time) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    Hid h;
    REQUIRE(open_hid(h));
    REQUIRE(activate_npad(h, kTagFullKey));
    constexpr uint64_t kSixAxisLifo = 0x1758, kSixAxisStorage = 0x68;   // Ryujinx NpadInternalState.FullKeySixAxisSensor
    auto delta = [&] { return rd64(latest_entry(h.shm + kNpads + kSixAxisLifo, kSixAxisStorage), 8); };
    using Clock = std::chrono::steady_clock;
    services::hid_sample_once();
    CHECK_EQ(delta(), 5000000ull);
    bool late = false;
    int tries = 0;
    uint64_t waited = 0, told = 0;
    for (const Clock::time_point start = Clock::now(); !late && Clock::now() - start < std::chrono::seconds(5); ++tries) {
        services::hid_sample_once();
        const Clock::time_point after = Clock::now();
        // Neither asleep (Windows does that in steps of 15.6 ms) nor giving way (a busy Windows server may not come back for 100 ms).
        while (Clock::now() - after < std::chrono::milliseconds(9)) {}
        const uint64_t least = static_cast<uint64_t>(std::chrono::nanoseconds(Clock::now() - after).count());
        services::hid_sample_once();
        waited = least, told = delta();
        if (least > 15000000ull || delta() == 5000000ull) continue;
        late = true;
        CHECK(delta() >= least && delta() <= 20000000ull);
    }
    CHECK_MSG(late, std::to_string(tries) + " tries; the last one waited " + std::to_string(waited) + " ns, the sample says " + std::to_string(told));
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    services::hid_sample_once();
    CHECK_EQ(delta(), 5000000ull);
}

namespace {
struct MouseModeGuard {
    hid::Jc2MouseMode was = hid::jc2_mouse_mode();
    ~MouseModeGuard() { hid::jc2_mouse_set_mode(was); }
};
}  // namespace

// The Joy-Con 2 mouse: a wheel turned while the camera holds the mouse is not mouse use later, and a second InitializeNmouse without a
// usable block leaves no device behind.
NXTEST(hid_nmouse_wheel_and_second_setup) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    MouseModeGuard mode;
    hid::jc2_mouse_set_mode(hid::Jc2MouseMode::On);
    SourceGuard guard;
    hid::set_input_source(std::make_shared<hid::ManualInputSource>());
    Hid h;
    REQUIRE(open_hid(h));
    alignas(0x1000) static uint8_t block[0xC000];
    auto tm = std::make_shared<kernel::KTransferMemory>();
    tm->addr = reinterpret_cast<uint64_t>(block);
    tm->size = sizeof block;
    const uint32_t th = kernel::handle_add(tm);
    auto args = [] { return nxsvc::Args().u32(0).i32(1920).i32(1080).u32(1).u64(kAruid).u64(sizeof block); };
    REQUIRE(h.service.call(3139, args().hcopy(th)).ok());
    const uint8_t* ring = block + 0x220;                 // the first device's ring, 0x78 bytes per entry
    auto attributes = [&] { return rd32(latest_entry(ring, 0x78), 8 + 0x2C); };
    hid::HostMouse m;
    m.u = m.v = 0.5f;
    m.focused = true;
    m.captured = true;
    m.wheel_y = 3;
    hid::jc2_mouse_feed(m);
    services::hid_sample_once();
    CHECK_EQ(attributes(), 0u);
    m.captured = false;
    m.wheel_y = 0;
    hid::jc2_mouse_feed(m);
    CHECK(hid::jc2_mouse_active());
    services::hid_sample_once();
    CHECK_EQ(attributes(), 0u);
    m.wheel_y = 1;
    hid::jc2_mouse_feed(m);
    services::hid_sample_once();
    CHECK(attributes() != 0);
    CHECK_EQ(rd32s(latest_entry(ring, 0x78), 8 + 0x30), 120);

    REQUIRE(h.service.call(3139, args()).ok());          // no transfer memory
    CHECK(!hid::jc2_mouse_active());
    kernel::handle_close(th);
}

// A game that does not take the pad's own style gets it as the nearest one it knows. The two styles of Joy-Con 2 use the buffers of the first
// Joy-Con; only the style field tells them apart.
NXTEST(hid_pad_shown_as_a_style_the_game_takes) {
    nxsvc::Env env;
    services::hid_set_background_sampling(false);
    SourceGuard guard;
    auto src = std::make_shared<hid::ManualInputSource>();
    hid::set_input_source(src);
    Hid h;
    REQUIRE(open_hid(h));
    src->connect(0, hid::NpadStyle::FullKey);
    src->press(0, hid::btn(hid::kBtnA));
    const uint8_t* player1 = h.shm + kNpads;
    const struct { uint32_t takes, style; uint64_t lifo; } cases[] = {
        {kTagFullKey | kTagJoyDual, kTagFullKey, kFullKeyLifo}, {kTagHandheld | kTagJoyDual, kTagJoyDual, services::hidshm::kJoyDualLifo}, {0x3000, 0x1000, services::hidshm::kJoyDualLifo},
        {0x2000, 0x2000, services::hidshm::kJoyLeftLifo}};
    for (const auto& c : cases) {
        REQUIRE(activate_npad(h, c.takes));
        services::hid_sample_once();
        CHECK_EQ(rd32(player1, kStyleSet), c.style);
        const uint8_t* last = latest_entry(player1 + c.lifo, kCommonStorage);
        CHECK((rd64(last, kEntryButtons) & kButtonA) != 0);
        CHECK((rd32(last, kEntryAttributes) & kAttrConnected) != 0);
    }
    REQUIRE(activate_npad(h, kTagHandheld));                    // nothing that a pad in the hand could be
    services::hid_sample_once();
    CHECK_EQ(rd32(player1, kStyleSet), 0u);
    src->connect(0, hid::NpadStyle::JoyDual);
    REQUIRE(activate_npad(h, kTagFullKey));
    services::hid_sample_once();
    CHECK_EQ(rd32(player1, kStyleSet), kTagFullKey);
}
