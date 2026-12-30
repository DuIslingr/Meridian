// SPDX-License-Identifier: GPL-3.0-or-later
// Small services of the title's Service Access Control list (S3c): csrng, ldr:ro, mm:u, hwopus, aoc:u, caps:u, mii:u, irs,
// nfc:user, nfp:user, ectx:aw, banana, htc, htcs. Request bytes and expected results are written out from Switchbrew (command tables
// and the Error_codes page), not read from the implementation.
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif
#include "nxrt/game.h"

#include "svc_test_util.h"

#include "nxrt/config.h"
#include "../src/services/amiibo.h"
#include "../src/services/services_internal.h"

NXTEST_GROUP(svc_misc)

using namespace nxrt;

// Switchbrew Error_codes: ro module 22, description 1028 (NotLoaded) = (1028 << 9) | 22.
// Switchbrew Error_codes: Sf_Hipc module 11, description 1 (NotSupported) = (1 << 9) | 11.
static constexpr uint32_t kNotSupported = 0x20Bu;

NXTEST(misc_csrng_generates_bytes) {
    nxsvc::Env env;
    nxsvc::Session s = nxsvc::connect("csrng");
    REQUIRE(s.valid());
    uint8_t a[32] = {};
    uint8_t b[32] = {};
    // IRandomInterface::GenerateRandomBytes (cmd 0) takes one output buffer.
    nxsvc::Reply r1 = s.call(0, nxsvc::Args().buf_b(a, sizeof a));
    CHECK(r1.ok());
    nxsvc::Reply r2 = s.call(0, nxsvc::Args().buf_b(b, sizeof b));
    CHECK(r2.ok());
    bool any = false;
    for (uint8_t v : a) any = any || v != 0;
    CHECK(any);                                    // 32 zero bytes from a CSPRNG would be a 2^-256 event
    CHECK(std::memcmp(a, b, sizeof a) != 0);
}

NXTEST(misc_mm_request_keeps_rate) {
    nxsvc::Env env;
    nxsvc::Session s = nxsvc::connect("mm:u");
    REQUIRE(s.valid());
    // Initialize (cmd 4): module, priority, event clear mode -> request id.
    nxsvc::Reply init = s.call(4, nxsvc::Args().u32(1).u32(0).u32(0));
    REQUIRE(init.ok());
    const uint32_t id = init.get<uint32_t>(0);
    CHECK(id != 0);
    // SetAndWait (cmd 6): request id, min, max. Get (cmd 7): request id -> current.
    CHECK(s.call(6, nxsvc::Args().u32(id).u32(1000).u32(2000)).ok());
    nxsvc::Reply got = s.call(7, nxsvc::Args().u32(id));
    REQUIRE(got.ok());
    CHECK_EQ(got.get<uint32_t>(0), 1000u);
    // The old forms key by module: InitializeOld (cmd 0) module, priority, event clear mode; SetAndWaitOld (cmd 2) module, min, max;
    // GetOld (cmd 3) -> current.
    CHECK(s.call(0, nxsvc::Args().u32(3).u32(0).u32(0)).ok());
    CHECK(s.call(2, nxsvc::Args().u32(3).u32(500).u32(600)).ok());
    nxsvc::Reply old = s.call(3, nxsvc::Args().u32(3));
    REQUIRE(old.ok());
    CHECK_EQ(old.get<uint32_t>(0), 500u);
    CHECK(s.call(5, nxsvc::Args().u32(id)).ok());   // Finalize
}

NXTEST(misc_hwopus_size_and_refusal) {
    nxsvc::Env env;
    nxsvc::Session s = nxsvc::connect("hwopus");
    REQUIRE(s.valid());
    // GetWorkBufferSize (cmd 1): SampleRate (s32) and ChannelCount (s32) packed as one u64.
    const uint64_t packed = (uint64_t(2) << 32) | 48000u;
    nxsvc::Reply sz = s.call(1, nxsvc::Args().u64(packed));
    REQUIRE(sz.ok());
    const uint32_t size = sz.get<uint32_t>(0);
    CHECK_EQ(size, 0xBF74u + 0x600u + 2 * 1920u);    // decoder state, stream buffer, one frame of 40 ms
    CHECK_EQ(s.call(1, nxsvc::Args().u64((uint64_t(1) << 32) | 24000u)).get<uint32_t>(0), 0x9564u + 0x600u + 960u);
    CHECK_EQ(s.call(1, nxsvc::Args().u64((uint64_t(3) << 32) | 48000u)).result, 111u | 1002u << 9);
    CHECK_EQ(s.call(1, nxsvc::Args().u64((uint64_t(2) << 32) | 44100u)).result, 111u | 1001u << 9);
    CHECK_EQ(s.call(5, nxsvc::Args().u32(48000).u32(2).u32(1)).get<uint32_t>(0), 0xBF74u + 0x600u + 2 * 5760u);      // frames of 120 ms
    // the multistream ExEx command: what a Switch 2 game sizes its sound memory with
    struct { uint32_t rate, channels, streams, stereo, flags; uint8_t map[256]; } ms{48000, 2, 1, 1, 0, {}};
    CHECK_EQ(s.call(9, nxsvc::Args().buf_a(&ms, sizeof ms)).get<uint32_t>(0), 0x1500u);
    ms.streams = 2, ms.stereo = 0;
    CHECK_EQ(s.call(9, nxsvc::Args().buf_a(&ms, sizeof ms)).get<uint32_t>(0), 0x1AC0u);
    CHECK_EQ(s.call(7, nxsvc::Args().buf_a(&ms, sizeof ms)).get<uint32_t>(0), 2 * 0x4564u + 0xB920u + 0x1AC0u);
    ms.stereo = 1;                                  // three channels in two
    CHECK(s.call(9, nxsvc::Args().buf_a(&ms, sizeof ms)).result != 0u);
    // OpenHardwareOpusDecoder (cmd 0): packed rate/channels, u32 work buffer size, transfer memory handle. No decoder here.
    services::ServiceEvent ev;
    const uint32_t h = ev.new_handle();
    REQUIRE(h != 0);
    nxsvc::Reply open = s.call(0, nxsvc::Args().u64(packed).u32(size).hcopy(h));
    CHECK_EQ(open.result, 0u);                      // a decoder that decodes silence (misc.cpp make_hwopus), not a refusal
    {
        nxsvc::Session dec = s.sub(open);           // closed at the end
        REQUIRE(dec.valid());
        const auto decode = [&](std::vector<uint8_t> packet, uint32_t room) {
            static std::vector<int16_t> pcm(1920);      // not in the program itself: Windows loads that above the console's addresses
            return dec.call(8, nxsvc::Args().u8(0).buf_a(packet.data(), packet.size()).buf_b(pcm.data(), room));
        };
        nxsvc::Reply good = decode({0, 0, 0, 1, 0, 0, 0, 0, 0xFC}, 3840);      // an empty CELT frame of 20 ms, stereo
        CHECK_EQ(good.result, 0u);
        CHECK_EQ(good.get<uint32_t>(0), 9u);
        CHECK_EQ(good.get<uint32_t>(4), 960u);
        constexpr uint32_t kBad = 111u | 17u << 9;
        CHECK_EQ(decode({0, 0, 0, 1}, 3840).result, kBad);                     // no whole header
        CHECK_EQ(decode({0, 0, 0, 0, 0, 0, 0, 0, 0xFC}, 3840).result, kBad);   // no bytes
        CHECK_EQ(decode({0, 0, 0, 9, 0, 0, 0, 0, 0xFC}, 3840).result, kBad);   // more than there are
        CHECK_EQ(decode({0, 0, 0, 1, 0, 0, 0, 0, 0xFC}, 2).result, kBad);      // no room
    }
    kernel::handle_close(h);
}

NXTEST(misc_aoc_base_id_and_empty_list) {
    nxsvc::Env env;
    config_clear();
    services::profile_reload();
    nxsvc::Session s = nxsvc::connect("aoc:u");
    REQUIRE(s.valid());
    // GetAddOnContentBaseId (cmd 5): PID-descriptor -> u64, the program id + 0x1000 (Metroid Prime Remastered: 010012101468D000).
    nxsvc::Reply base = s.call(5, nxsvc::Args().with_pid());
    REQUIRE(base.ok());
    CHECK_EQ(base.get<uint64_t>(0), services::profile().program_id + 0x1000ull);
    // CountAddOnContent (cmd 2): PID-descriptor -> s32 count = 0.
    nxsvc::Reply cnt = s.call(2, nxsvc::Args().with_pid());
    REQUIRE(cnt.ok());
    CHECK_EQ(cnt.get<int32_t>(0), 0);
    // GetAddOnContentListChangedEvent (cmd 8) returns an event handle.
    nxsvc::Reply ev = s.call(8);
    CHECK(ev.ok());
    CHECK_EQ(ev.copy.size(), 1u);
    config_clear();
    services::profile_reload();
}

NXTEST(misc_aoc_skips_what_the_game_files_already_hold) {
    static constexpr uint64_t kMerged[] = {0x0100E95004039062ull};
    static game::Info with_merged;
    const game::Info* before = game::current();
    with_merged = game::info();
    with_merged.merged_addons = kMerged;
    with_merged.merged_addon_count = 1;
    game::set_current(&with_merged);
    nxsvc::Env env;
    config_clear();
    char tmp[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    const std::filesystem::path dir = std::filesystem::path(tmp) / "nxrt_aoc_98_test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "0100e95004039001" / "romfs", ec);
    std::filesystem::create_directories(dir / "0100e95004039062" / "romfs", ec);
    std::filesystem::create_directories(dir / "0100e95004039063" / "romfs", ec);
    config_set("process", "program_id", "0x0100E95004038000");
    config_set("aoc", "dir", dir.string().c_str());
    config_set("aoc", "list", "1");
    services::profile_reload();

    nxsvc::Session s = nxsvc::connect("aoc:u");
    REQUIRE(s.valid());
    nxsvc::Reply cnt = s.call(2, nxsvc::Args().with_pid());
    REQUIRE(cnt.ok());
    CHECK_EQ(cnt.get<int32_t>(0), 2);

    uint32_t listed[8]{};
    nxsvc::Reply lst = s.call(3, nxsvc::Args().u32(0).u32(8).buf_b(listed, sizeof listed));
    REQUIRE(lst.ok());
    CHECK_EQ(lst.get<int32_t>(0), 2);
    CHECK_EQ(listed[0], 1u);
    CHECK_EQ(listed[1], 99u);
    // In pages: one at a time from an offset, and nothing past the end.
    listed[0] = 0;
    lst = s.call(3, nxsvc::Args().u32(1).u32(1).buf_b(listed, sizeof listed));
    CHECK_EQ(lst.get<int32_t>(0), 1);
    CHECK_EQ(listed[0], 99u);
    lst = s.call(3, nxsvc::Args().u32(2).u32(8).buf_b(listed, sizeof listed));
    CHECK_EQ(lst.get<int32_t>(0), 0);

    game::set_current(before);
    std::filesystem::remove_all(dir, ec);
    config_clear();
    services::profile_reload();
}

NXTEST(misc_aoc_skips_non_hex_unicode_entries_without_throwing) {
    nxsvc::Env env;
    config_clear();
    char tmp[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    const std::filesystem::path dir = std::filesystem::path(tmp) / "nxrt_aoc_unicode_test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "0100e95004039001" / "romfs", ec);
    // Non-ASCII folder name and a folder name that is not encodable in the platform's path encoding (issue #25).
    std::filesystem::create_directories(dir / L"\u4e2d\u6587\u76ee\u5f55", ec);
#ifdef _WIN32
    // Windows paths are UTF-16: an unpaired surrogate is a name no conversion can represent.
    const std::wstring bad_utf16 = std::wstring(L"dlc_") + static_cast<wchar_t>(0xD800) + L"_folder";
    std::filesystem::create_directories(dir / bad_utf16, ec);
#else
    // POSIX wchar_t is 32 bits, so L"\uD800" is not even a character a path can hold (the path constructor
    // throws while building it). The same intent here is a name that is not valid UTF-8: a lone 0x80 byte.
    std::string bad_utf8 = "dlc_";
    bad_utf8 += static_cast<char>(0x80);
    bad_utf8 += "_folder";
    std::filesystem::create_directories(dir / bad_utf8, ec);
#endif
    config_set("process", "program_id", "0x0100E95004038000");
    config_set("aoc", "dir", dir.string().c_str());
    config_set("aoc", "list", "1");
    services::profile_reload();

    nxsvc::Session s = nxsvc::connect("aoc:u");
    REQUIRE(s.valid());
    uint32_t listed[8]{};
    nxsvc::Reply lst = s.call(3, nxsvc::Args().u32(0).u32(8).buf_b(listed, sizeof listed));
    REQUIRE(lst.ok());
    CHECK_EQ(lst.get<int32_t>(0), 1);
    CHECK_EQ(listed[0], 1u);

    std::filesystem::remove_all(dir, ec);
    config_clear();
    services::profile_reload();
}

NXTEST(misc_caps_album_is_empty) {
    nxsvc::Env env;
    nxsvc::Session s = nxsvc::connect("caps:u");
    REQUIRE(s.valid());
    // SetShimLibraryVersion (cmd 32): u64 version, u64 AppletResourceUserId, PID-descriptor.
    CHECK(s.call(32, nxsvc::Args().with_pid().u64(1).u64(0)).ok());
    // GetAlbumFileList3AaeAruid (cmd 142): PID-descriptor, u16 content type, u64 start, u64 end, u64 aruid; output buffer, count u64.
    uint8_t out[0x60];
    std::memset(out, 0xEE, sizeof out);
    nxsvc::Reply list = s.call(142, nxsvc::Args().with_pid().u16(0).align(8).u64(0).u64(0).u64(0).buf_b(out, sizeof out));
    REQUIRE(list.ok());
    CHECK_EQ(list.get<uint64_t>(0), 0u);
}

NXTEST(misc_caps_su_saves_png) {
    nxsvc::Env env;
    char tmp[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    const std::filesystem::path dir = std::filesystem::path(tmp) / "nxrt_album_test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    config_set("album", "dir", dir.string().c_str());
    nxsvc::Session s = nxsvc::connect("caps:su");
    REQUIRE(s.valid());
    // SaveScreenShotEx1 (cmd 205) as the Switch 2 sdk sends it: ScreenShotAttribute (0x40 bytes, ImageSize 0 = 1280x720), u32 report
    // option, u64 aruid; buffer 0 the 0x404-byte ApplicationData, buffer 1 the RGBA8 image.
    std::vector<uint8_t> img(1280 * 720 * 4, 0x80);
    std::vector<uint8_t> app(0x404, 0);
    nxsvc::Reply r = s.call(205, nxsvc::Args().u32(0).pad(0x3C).u32(0).align(8).u64(0).buf_a(app.data(), app.size()).buf_a(img.data(), img.size()));
    REQUIRE(r.ok());
    // ApplicationAlbumEntry: u64 file size first, the last byte 1.
    CHECK(r.get<uint64_t>(0) > 0);
    CHECK_EQ(r.get<uint8_t>(0x1F), 1u);
    size_t pngs = 0;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec))
        if (e.path().extension() == ".png") ++pngs;
    CHECK_EQ(pngs, 1u);
    std::filesystem::remove_all(dir, ec);
    config_clear();
}

#ifndef _WIN32
// The colours of a screenshot, read back from the file (deflate's fixed codes, literals only, as album.cpp writes them).
NXTEST(misc_album_png_colours) {
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "nxrt_album_colours.png";
    const uint8_t rgba[8] = {200, 100, 50, 255, 1, 2, 3, 0};
    std::string err;
    REQUIRE(services::album_write_png(file, rgba, 2, 1, &err));
    std::ifstream in(file, std::ios::binary);
    const std::vector<uint8_t> png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::filesystem::remove(file);
    size_t at = 8, bit = 0;
    while (at + 8 <= png.size() && std::memcmp(&png[at + 4], "IDAT", 4) != 0)
        at += 12 + ((size_t{png[at]} << 24) | (size_t{png[at + 1]} << 16) | (size_t{png[at + 2]} << 8) | png[at + 3]);
    REQUIRE(at + 10 < png.size());
    at += 10;                                        // length, name and the two bytes of zlib's header
    auto bits = [&](uint32_t code, int n) {          // Huffman codes come highest bit first
        for (; n > 0; --n, ++bit) code = code * 2 + (at + bit / 8 < png.size() ? (png[at + bit / 8] >> (bit % 8)) & 1u : 0u);
        return code;
    };
    bits(0, 3);                                      // the block's header
    std::vector<uint32_t> got;
    for (int i = 0; i < 7; ++i) {
        const uint32_t c = bits(0, 8);
        got.push_back(c < 0xC0 ? c - 0x30 : bits(c, 1) - 0x190 + 144);
    }
    CHECK(got == std::vector<uint32_t>({0, 200, 100, 50, 1, 2, 3}));   // filter None, then R, G, B
}
#endif

NXTEST(misc_mii_empty_database) {
    nxsvc::Env env;
    nxsvc::Session s = nxsvc::connect("mii:u");
    REQUIRE(s.valid());
    // GetDatabaseService (cmd 0): i32 key code -> IDatabaseService (a move handle outside a domain).
    nxsvc::Reply db = s.call(0, nxsvc::Args().i32(0));
    REQUIRE(db.ok());
    nxsvc::Session d = s.sub(db);
    REQUIRE(d.valid());
    // GetCount (cmd 2): i32 source flag -> i32 count = 0.
    nxsvc::Reply cnt = d.call(2, nxsvc::Args().i32(0));
    REQUIRE(cnt.ok());
    CHECK_EQ(cnt.get<int32_t>(0), 0);
    // BuildDefault (cmd 7): u32 index. Index 6 is outside the six defaults and is refused (result value not checked here: it is
    // ScarletNX's, not Switchbrew's). Index 0 succeeds and returns one CharInfo (0x58 bytes).
    CHECK(d.call(7, nxsvc::Args().u32(6)).result != 0u);
    nxsvc::Reply def = d.call(7, nxsvc::Args().u32(0));
    REQUIRE(def.ok());
    CHECK(def.out.size() >= 0x58u);                // the reply is padded to 16 bytes; the CharInfo is the first 0x58
    // Without the game's SDK here: an id, a name and a size, which nn::mii's checks ask for.
    CHECK_EQ(def.out[6] >> 4, 4u);
    CHECK_EQ(def.out[8] >> 6, 2u);
    CHECK_EQ(def.out[0x10], static_cast<uint8_t>('n'));
    CHECK(def.out[0x29] != 0 && def.out[0x2A] != 0);
}

NXTEST(misc_nfc_user_no_device) {
    nxsvc::Env env;
    nxsvc::Session s = nxsvc::connect("nfc:user");
    REQUIRE(s.valid());
    // CreateUserInterface (cmd 0): no input, returns an IUser.
    nxsvc::Reply user = s.call(0);
    REQUIRE(user.ok());
    nxsvc::Session u = s.sub(user);
    REQUIRE(u.valid());
    // GetState (cmd 402): no input, u32 state. NFC is off: NonInitialized (0).
    nxsvc::Reply st = u.call(402);
    REQUIRE(st.ok());
    CHECK_EQ(st.get<uint32_t>(0), 0u);
    CHECK_EQ(u.call(400, nxsvc::Args().u64(0).u64(0)).result, 0u);      // Initialize: 1 until Finalize
    CHECK_EQ(u.call(402).get<uint32_t>(0), 1u);
    CHECK_EQ(u.call(401).result, 0u);
    CHECK_EQ(u.call(402).get<uint32_t>(0), 0u);
    // ListDevices (cmd 404): output array of device handles, s32 count = 0.
    uint8_t arr[0x40];
    std::memset(arr, 0xEE, sizeof arr);
    nxsvc::Reply list = u.call(404, nxsvc::Args().buf_b(arr, sizeof arr));
    REQUIRE(list.ok());
    CHECK_EQ(list.get<int32_t>(0), 0);
}

NXTEST(misc_nfp_user_no_device) {
    nxsvc::Env env;
    nxsvc::Session s = nxsvc::connect("nfp:user");
    REQUIRE(s.valid());
    nxsvc::Reply user = s.call(0);
    REQUIRE(user.ok());
    nxsvc::Session u = s.sub(user);
    REQUIRE(u.valid());
    uint8_t arr[0x40];
    nxsvc::Reply list = u.call(2, nxsvc::Args().buf_b(arr, sizeof arr));
    REQUIRE(list.ok());
    CHECK_EQ(list.get<int32_t>(0), 0);
    // StartDetection (cmd 3): device handle (8 bytes). No device: an error result (its value is ScarletNX's, not checked here).
    nxsvc::Reply det = u.call(3, nxsvc::Args().u64(0));
    CHECK(det.result != 0u);
}

namespace {

namespace amiibo = services::amiibo;
using namespace std::chrono_literals;

struct NfpClient {
    std::shared_ptr<ipc::Service> service;
    uint64_t handle = 0;
    ipc::Response reply;

    uint32_t call(uint32_t command, std::span<uint8_t> output = {}, uint32_t target = 0) {
        const std::array<uint64_t, 2> args{handle, static_cast<uint64_t>(target) << 32};
        ipc::Request request{};
        request.cmd = command;
        request.in = reinterpret_cast<const uint8_t*>(args.data());
        request.in_size = sizeof(args);
        if (!output.empty()) request.b.push_back({reinterpret_cast<uint64_t>(output.data()), output.size()});
        reply = {};
        return service->handle(request, reply);
    }

    uint32_t value() const {
        uint32_t result = UINT32_MAX;
        if (reply.out.size() >= sizeof(result)) std::memcpy(&result, reply.out.data(), sizeof(result));
        return result;
    }

    uint32_t list() {
        std::array<uint8_t, 8> buffer{};
        if (call(2, buffer) != 0) return UINT32_MAX;
        std::memcpy(&handle, buffer.data(), sizeof(handle));
        return value();
    }

    std::shared_ptr<kernel::KEvent> event(uint32_t command) {
        if (call(command) != 0 || reply.out_copy.size() != 1) return {};
        auto event = kernel::handle_as<kernel::KEvent>(reply.out_copy.front());
        kernel::handle_close(reply.out_copy.front());
        return event;
    }

    bool wait_for_state(uint32_t state) {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        do {
            if (call(20) == 0 && value() == state) return true;
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }
};

} // namespace

NXTEST(misc_nfp_cached_no_controller) {
    int probes = 0;
    NfpClient nfp{amiibo::make_nfp_user([&] {
        ++probes;
        return std::wstring{};
    }, [](const std::wstring&, std::stop_token) -> std::optional<amiibo::Tag> { return {}; })};

    CHECK_EQ(nfp.list(), 0u);
    CHECK_EQ(probes, 0);
    REQUIRE(nfp.call(0) == 0);
    CHECK_EQ(nfp.list(), 0u);
    CHECK_EQ(nfp.list(), 0u);
    CHECK_EQ(probes, 1);
}

NXTEST(misc_nfp_scan_mount_unmount) {
    nxsvc::Env env;
    constexpr uint32_t kWrongDeviceState = (73u << 9) | 115u;
    constexpr std::array<uint8_t, 7> uid{1, 2, 3, 4, 5, 6, 7};
    constexpr std::array<uint8_t, 7> raw_model{0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
    amiibo::Tag tag{};
    std::copy_n(uid.begin(), 3, tag.begin());
    std::copy_n(uid.begin() + 3, 4, tag.begin() + 4);
    std::copy(raw_model.begin(), raw_model.end(), tag.begin() + 0x54);

    std::mutex mutex;
    std::condition_variable_any gate;
    bool read_ready = false;
    int probes = 0;
    NfpClient nfp{amiibo::make_nfp_user([&] {
        ++probes;
        return std::wstring(L"test controller");
    }, [&](const std::wstring& path, std::stop_token stop) -> std::optional<amiibo::Tag> {
        std::unique_lock lock(mutex);
        if (path != L"test controller" || !gate.wait(lock, stop, [&] { return read_ready; })) return {};
        return tag;
    })};

    REQUIRE(nfp.call(0) == 0);
    REQUIRE(nfp.list() == 1);
    REQUIRE(nfp.handle != 0);
    const auto activate = nfp.event(17);
    const auto deactivate = nfp.event(18);
    REQUIRE(activate && deactivate);
    REQUIRE(nfp.call(3) == 0);
    CHECK_EQ(probes, 1);
    CHECK(nfp.wait_for_state(1));
    CHECK(!activate->signaled());
    CHECK_EQ(nfp.call(5, {}, 1), kWrongDeviceState);
    // Stop a pending scan, then start again with the same device.
    REQUIRE(nfp.call(4) == 0);
    CHECK(nfp.wait_for_state(0));
    CHECK(!activate->signaled());
    REQUIRE(nfp.call(3) == 0);
    {
        std::lock_guard lock(mutex);
        read_ready = true;
    }
    gate.notify_all();
    REQUIRE(nfp.wait_for_state(2));
    CHECK(activate->signaled());

    std::array<uint8_t, 0x58> tag_info{};
    REQUIRE(nfp.call(13, tag_info) == 0);
    CHECK(std::equal(uid.begin(), uid.end(), tag_info.begin()));
    CHECK_EQ(tag_info[0xa], 7u);
    CHECK_EQ(tag_info[0x20], 1u);
    CHECK_EQ(tag_info[0x24], 2u);
    CHECK_EQ(nfp.call(5, {}, 2), kWrongDeviceState);
    REQUIRE(nfp.call(5, {}, 1) == 0);
    CHECK(nfp.wait_for_state(4));
    std::array<uint8_t, 0x40> model_info{};
    REQUIRE(nfp.call(16, model_info) == 0);
    constexpr std::array<uint8_t, 7> expected_model{0x11, 0x22, 0x33, 0x44, 0x66, 0x55, 0x77};
    CHECK(std::equal(expected_model.begin(), expected_model.end(), model_info.begin()));
    REQUIRE(nfp.call(6) == 0);
    CHECK(nfp.wait_for_state(2));
    REQUIRE(nfp.call(4) == 0);
    CHECK(deactivate->signaled());
    CHECK(!activate->signaled());
    REQUIRE(nfp.call(1) == 0);
    CHECK(!deactivate->signaled());
    REQUIRE(nfp.call(19) == 0);
    CHECK_EQ(nfp.value(), 0u);
}

NXTEST(misc_ectx_accepts_context) {
    nxsvc::Env env;
    nxsvc::Session s = nxsvc::connect("ectx:aw");
    REQUIRE(s.valid());
    // CreateContextRegistrar (cmd 0) -> IContextRegistrar.
    nxsvc::Reply reg = s.call(0);
    REQUIRE(reg.ok());
    nxsvc::Session r = s.sub(reg);
    REQUIRE(r.valid());
    // Complete (cmd 0): s32 result, input buffer of the raw context -> s32 context_descriptor.
    uint8_t raw[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    nxsvc::Reply c = r.call(0, nxsvc::Args().i32(0).buf_a(raw, sizeof raw));
    REQUIRE(c.ok());
    CHECK_EQ(c.get<int32_t>(0), 0);
}

NXTEST(misc_irs_no_camera) {
    nxsvc::Env env;
    nxsvc::Session s = nxsvc::connect("irs");
    REQUIRE(s.valid());
    // ActivateIrsensor (cmd 302): aruid -> accepted.
    CHECK(s.call(302, nxsvc::Args().u64(1)).ok());
    // GetNpadIrCameraHandle (cmd 311): u32 npad id -> IrCameraHandle (4 bytes). No camera: 0.
    nxsvc::Reply h = s.call(311, nxsvc::Args().u32(0));
    REQUIRE(h.ok());
    CHECK_EQ(h.get<uint32_t>(0), 0u);
    // GetIrsensorSharedMemoryHandle (cmd 304): 0x8000 bytes, the same ones at every call.
    std::shared_ptr<kernel::KSharedMemory> mem[2];
    for (auto& m : mem) {
        nxsvc::Reply r = s.call(304, nxsvc::Args().u64(1));
        REQUIRE(r.copy.size() == 1);
        m = kernel::handle_as<kernel::KSharedMemory>(r.copy[0]);
        kernel::handle_close(r.copy[0]);
    }
    REQUIRE(mem[0] && mem[0] == mem[1]);
    CHECK_EQ(mem[0]->size, uint64_t{0x8000});
}

NXTEST(misc_banana_is_a_stub) {
    nxsvc::Env env;
    nxsvc::Session s = nxsvc::connect("banana");
    REQUIRE(s.valid());
    nxsvc::Reply r = s.call(0);
    CHECK_EQ(r.result, kernel::kStubService);
}

NXTEST(misc_htc_tma_refuses) {
    nxsvc::Env env;
    nxsvc::Session h = nxsvc::connect("htc");
    REQUIRE(h.valid());
    // GetEnvironmentVariable (cmd 0): absent on retail, answered with NotSupported.
    CHECK_EQ(h.call(0).result, kNotSupported);
    nxsvc::Session hs = nxsvc::connect("htcs");
    REQUIRE(hs.valid());
    // RegisterProcessId (cmd 100): as above.
    CHECK_EQ(hs.call(100, nxsvc::Args().u64(0)).result, kNotSupported);
}

// 24 Opus decoders at once, as on the console; a closed one makes room. A rate or a number of channels that Opus does not have is refused.
// hwopus command 100, the Switch 2 SDK's session: packets and samples in the game's memory, a list of tasks, a ring of reports.
NXTEST(misc_hwopus_client_session) {
    nxsvc::Env env;
    nxsvc::Session hw = nxsvc::connect("hwopus");
    nxsvc::Session client = hw.sub(hw.call(100));
    REQUIRE(client.valid());
    uint8_t par[0x120] = {};
    const uint64_t kind = 1;
    const int32_t rate = 48000, channels = 2;
    const int64_t ns = 20000000;
    std::memcpy(par, &kind, 8);
    std::memcpy(par + 8, &rate, 4);
    std::memcpy(par + 12, &channels, 4);
    std::memcpy(par + 16, &ns, 8);
    nxsvc::Reply r = client.call(0, nxsvc::Args().buf_x(par, sizeof par));
    CHECK_EQ(r.result, 0u);
    const uint32_t instance = r.get<uint32_t>(0);
    CHECK(instance > 0x9000 && instance % 64 == 0);
    CHECK_EQ(client.call(2, nxsvc::Args().u32(1).buf_x(par, sizeof par)).get<uint32_t>(0), instance);
    CHECK_EQ(client.call(1, nxsvc::Args().u32(2)).get<uint32_t>(0), 128u);
    CHECK_EQ(client.call(3, nxsvc::Args().u32(2).u32(1)).get<uint32_t>(0), 128u);
    CHECK_EQ(client.call(1, nxsvc::Args().u32(0)).result, 153u | 900u << 9);

    const auto align4k = [](uint32_t v) { return (v + 4095) & ~4095u; };
    uint32_t l[24] = {};
    enum { Version, ManagerSize, ManagerOff, InstSize, InstOff, QueueSize, QueueOff, TransferSize, IoSize, IoOff, DoneSize, DoneOff, ProcSize, InstStride, InstCount, InStride, OutStride, IoCount };
    l[Version] = 1; l[ManagerSize] = 128; l[InstOff] = 128; l[InstStride] = instance; l[InstCount] = 1; l[InstSize] = instance;
    l[QueueOff] = align4k(128 + instance); l[QueueSize] = 4096; l[TransferSize] = l[QueueOff] + 4096;
    l[IoCount] = 2; l[InStride] = 0x600; l[OutStride] = 3840; l[IoSize] = 2 * (0x600 + 3840);
    l[DoneOff] = 12288; l[DoneSize] = 4096; l[ProcSize] = 16384;
    const uint64_t mem = nxrt::mem::alloc_kernel(l[TransferSize] + l[ProcSize], 4096);
    REQUIRE(mem != 0);
    const uint64_t proc = mem + l[TransferSize];
    auto tm = std::make_shared<nxrt::kernel::KTransferMemory>();
    tm->addr = mem;
    tm->size = l[TransferSize];
    const uint32_t th = nxrt::kernel::handle_add(tm);
    const auto open = [&](uint64_t properties) {
        return client.call(10, nxsvc::Args().bytes(l, sizeof l).u64(l[TransferSize]).u64(proc).u64(l[ProcSize]).u64(properties).hcopy(th).hcopy(0xFFFF8001u));
    };
    CHECK_EQ(open(0).result, 153u | 900u << 9);
    l[DoneOff] = 0;                                   // over the slots
    CHECK_EQ(open(1).result, 153u | 42u << 9);
    l[DoneOff] = 12288;
    r = open(1);
    CHECK_EQ(r.result, 0u);
    REQUIRE(r.ok() && r.copy.size() == 1u);
    const uint32_t tag = r.get<uint32_t>(0);
    uint32_t done = r.copy[0];
    nxsvc::Session m = client.sub(r);
    REQUIRE(m.valid());

    struct Task { uint16_t tag, instance, io, seq; uint32_t bytes; uint8_t reset, notify; uint16_t zero; };
    struct Report { uint16_t tag, instance, io, seq; int64_t ns; uint32_t bytes, result; uint8_t rest[40]; };
    // a packet of one empty CELT frame of 20 ms, stereo (its TOC byte alone), which is silence
    uint8_t* const slot0 = reinterpret_cast<uint8_t*>(proc);
    uint8_t* const slot1 = slot0 + 0x600 + 3840;
    const uint8_t packet[9] = {0, 0, 0, 1, 0, 0, 0, 0, 0xFC};
    std::memcpy(slot0, packet, sizeof packet);
    std::memset(slot0 + 0x600, 0xAA, 3840);
    std::memset(slot1, 0, 9);                         // a packet of no bytes: an error in the report, not of the call
    Task t[2] = {{static_cast<uint16_t>(tag), 0, 0, 7, 9, 0, 0, 0}, {static_cast<uint16_t>(tag), 0, 1, 8, 9, 0, 1, 0}};
    CHECK_EQ(m.call(10, nxsvc::Args().buf_a(t, sizeof t)).result, 153u | 900u << 9);      // no decoder yet
    CHECK_EQ(m.call(0, nxsvc::Args().u32(0).buf_x(par, sizeof par)).result, 0u);
    int32_t idx = -1;
    CHECK(nxrt::kernel::wait_synchronization(&done, 1, 0, &idx) != 0u);
    CHECK_EQ(m.call(10, nxsvc::Args().buf_a(t, sizeof t)).result, 0u);
    CHECK_EQ(nxrt::kernel::wait_synchronization(&done, 1, 0, &idx), 0u);
    const uint8_t* ring = slot0 + 12288;
    uint32_t producer;
    std::memcpy(&producer, ring + 4, 4);
    CHECK_EQ(producer, 2u);
    Report rep[2];
    std::memcpy(rep, ring + 0x80, sizeof rep);
    CHECK_EQ(rep[0].seq, 7u);
    CHECK_EQ(rep[0].result, 0u);
    CHECK_EQ(rep[0].bytes, 3840u);
    CHECK(std::all_of(slot0 + 0x600, slot0 + 0x600 + 3840, [](uint8_t b) { return b == 0; }));
    CHECK_EQ(rep[1].seq, 8u);
    CHECK_EQ(rep[1].result, 111u | 17u << 9);
    CHECK_EQ(m.call(10, nxsvc::Args().buf_a(t, sizeof(Task))).result, 153u | 8u << 9);   // the reports are not read yet
    CHECK_EQ(m.call(1, nxsvc::Args().u32(0)).result, 153u | 8u << 9);
    const uint32_t consumer = 2;
    std::memcpy(slot0 + 12288 + 0x44, &consumer, 4);
    CHECK_EQ(m.call(10, nxsvc::Args().buf_a(t, sizeof(Task))).result, 0u);
    std::memcpy(&producer, ring + 4, 4);
    CHECK_EQ(producer, 0u);                           // round the ring of three
    std::memcpy(slot0 + 12288 + 0x44, &producer, 4);
    CHECK_EQ(m.call(1, nxsvc::Args().u32(0)).result, 0u);
    nxrt::kernel::handle_close(th);
}

NXTEST(misc_btm_user) {
    nxsvc::Env env;
    nxsvc::Session s = nxsvc::connect("btm:u");
    nxsvc::Session core = s.sub(s.call(0));
    REQUIRE(core.valid());
    for (uint32_t id : {0u, 17u, 26u, 33u}) {
        nxsvc::Reply r = core.call(id);
        CHECK_EQ(r.result, 0u);
        CHECK_EQ(r.copy.size(), size_t{1});
        CHECK_EQ(r.get<uint8_t>(0), 1u);
    }
    CHECK(nxsvc::connect("bt").valid());
}

NXTEST(misc_hwopus_24_decoders) {
    nxsvc::Env env;
    nxsvc::Session s = nxsvc::connect("hwopus");
    REQUIRE(s.valid());
    const auto open = [&](uint32_t rate, uint32_t channels) { return s.call(0, nxsvc::Args().u32(rate).u32(channels).u32(0)); };
    CHECK_EQ(open(44100, 2).result, 111u | 1001u << 9);
    CHECK_EQ(open(48000, 3).result, 111u | 1002u << 9);
    std::vector<nxsvc::Session> decoders;
    for (int i = 0; i < 24; ++i) {
        nxsvc::Reply r = open(48000, 2);
        CHECK_EQ(r.result, 0u);
        REQUIRE(r.ok());
        decoders.push_back(s.sub(r));
    }
    CHECK_EQ(open(48000, 2).result, 111u | 385u << 9);
    decoders.back().close();
    nxsvc::Reply last = open(24000, 1);
    CHECK(last.ok());
    s.sub(last);
}
