// SPDX-License-Identifier: GPL-3.0-or-later
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <thread>
#include <vector>

#include "../src/media/nv12_convert.h"
#include "../src/media/video_ffmpeg.h"
#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/game.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/movie_vdec.h"
#include "nxrt/video_codec.h"
#include "test_framework.h"

NXTEST_GROUP(media_vcodec)

namespace nxrt::media {
bool media_film_active();
bool packet_is_key(int codec, const uint8_t* p, size_t n);
void decode_clip_for_test(int codec, const std::vector<std::vector<uint8_t>>& packets, bool hardware, std::vector<FfDecPicture>* out);
}

using namespace nxrt;

namespace {

uint64_t call_hle(const char* name, std::initializer_list<uint64_t> args) {
    const uint64_t addr = hle_address(name);
    if (!addr) return 0;
    ::Ctx c{};
    static thread_local unsigned char stack[512];
    c.x[31] = reinterpret_cast<uint64_t>(stack + 256);
    c.x[30] = 0x7100000100ull;
    int i = 0;
    for (uint64_t a : args) c.x[i++] = a;
    dispatch_call(&c, addr);
    return c.x[0];
}

void scalar_i420_to_nv12(std::vector<uint8_t>& out, uint32_t dst_w, uint32_t dst_h,
                         uint32_t src_w, uint32_t src_h,
                         const uint8_t* py, ptrdiff_t sy,
                         const uint8_t* pu, ptrdiff_t su,
                         const uint8_t* pv, ptrdiff_t sv) {
    out.assign(static_cast<size_t>(dst_w) * dst_h + static_cast<size_t>((dst_w + 1) / 2) * 2 * ((dst_h + 1) / 2), 0);
    for (uint32_t r = 0; r < src_h; ++r) {
        std::memcpy(out.data() + static_cast<size_t>(r) * dst_w, py + static_cast<ptrdiff_t>(r) * sy, src_w);
    }
    uint8_t* uv = out.data() + static_cast<size_t>(dst_w) * dst_h;
    const uint32_t cw = (src_w + 1) / 2, ch = (src_h + 1) / 2;
    const uint32_t uv_stride = ((dst_w + 1) / 2) * 2;
    for (uint32_t r = 0; r < ch; ++r) {
        const uint8_t* u = pu + static_cast<ptrdiff_t>(r) * su;
        const uint8_t* v = pv + static_cast<ptrdiff_t>(r) * sv;
        uint8_t* o = uv + static_cast<size_t>(r) * uv_stride;
        for (uint32_t x = 0; x < cw; ++x) {
            o[2 * x] = u[x];
            o[2 * x + 1] = v[x];
        }
    }
}

void check_i420_case(uint32_t src_w, uint32_t src_h, ptrdiff_t sy, ptrdiff_t su, ptrdiff_t sv) {
    const uint32_t dst_w = (src_w + 1) & ~1u;
    const uint32_t dst_h = (src_h + 1) & ~1u;
    const uint32_t cw = (src_w + 1) / 2, ch = (src_h + 1) / 2;
    std::vector<uint8_t> y(static_cast<size_t>(sy) * src_h, 0xA5);
    std::vector<uint8_t> u(static_cast<size_t>(su) * ch, 0x5A);
    std::vector<uint8_t> v(static_cast<size_t>(sv) * ch, 0x3C);
    for (uint32_t r = 0; r < src_h; ++r)
        for (uint32_t c = 0; c < src_w; ++c)
            y[static_cast<size_t>(r) * sy + c] = static_cast<uint8_t>((r * 37 + c * 13) & 0xff);
    for (uint32_t r = 0; r < ch; ++r)
        for (uint32_t c = 0; c < cw; ++c) {
            u[static_cast<size_t>(r) * su + c] = static_cast<uint8_t>((r * 19 + c * 7 + 11) & 0xff);
            v[static_cast<size_t>(r) * sv + c] = static_cast<uint8_t>((r * 29 + c * 5 + 101) & 0xff);
        }
    std::vector<uint8_t> ref;
    scalar_i420_to_nv12(ref, dst_w, dst_h, src_w, src_h, y.data(), sy, u.data(), su, v.data(), sv);
    std::vector<uint8_t> got(ref.size(), 0xCC);
    media::i420_to_nv12(got.data(), dst_w, dst_h, src_w, src_h, y.data(), sy, u.data(), su, v.data(), sv);
    CHECK(got == ref);
}

}  // namespace

NXTEST(hwdec_ladder_keeps_the_known_good_path_first) {
    // NVIDIA keeps Vulkan Video first: that is what ships, and it decoded 4K AV1 on the RTX 4060 laptop we could test
    // (3da072e). CUDA follows as the rescue for the cards where the second Vulkan device takes the process down
    // (#142/#152/#160, all NVIDIA), and D3D11VA is the long-standing last resort.
    const std::vector<media::HwDecBackend> nv = media::hwdec_ladder(0x10DEu, true);
    REQUIRE(nv.size() == 3);
    CHECK(nv[0] == media::HwDecBackend::Vulkan);
    CHECK(nv[1] == media::HwDecBackend::Cuda);
    CHECK(nv[2] == media::HwDecBackend::D3D11VA);
    // AMD keeps Vulkan Video first too: D3D11VA hands back mosaic frames at 4K on an RX 6800 XT (2026-11-21).
    const std::vector<media::HwDecBackend> amd = media::hwdec_ladder(0x1002u, true);
    REQUIRE(amd.size() == 2);
    CHECK(amd[0] == media::HwDecBackend::Vulkan);
    CHECK(amd[1] == media::HwDecBackend::D3D11VA);
    // Intel and unknown vendors go straight to the long-standing path: Intel's Vulkan Video crashes (igvkMedia64, #63/#87).
    CHECK(media::hwdec_ladder(0x8086u, true) == std::vector<media::HwDecBackend>{media::HwDecBackend::D3D11VA});
    CHECK(media::hwdec_ladder(0x0u, true) == std::vector<media::HwDecBackend>{media::HwDecBackend::D3D11VA});
    CHECK(media::hwdec_ladder(0x13B5u, true) == std::vector<media::HwDecBackend>{media::HwDecBackend::D3D11VA});
    // Linux: never the Windows interface.
    for (const uint32_t vendor : {0x10DEu, 0x1002u, 0x8086u, 0u}) {
        const auto l = media::hwdec_ladder(vendor, false);
        CHECK(!l.empty() && l[0] == media::HwDecBackend::Vulkan);
        for (const auto b : l) CHECK(b != media::HwDecBackend::D3D11VA);
    }
}

NXTEST(i420_to_nv12_matches_scalar_even_and_odd) {
    // Unaligned width with padded strides and odd chroma tail
    check_i420_case(35, 23, 64, 40, 48);
    // Exact SIMD multiple + tail
    check_i420_case(66, 18, 66, 33, 33);
    // Tight 4K horizontal slice (fast path for y memcpy + SSE2 UV interleave)
    check_i420_case(3840, 8, 3840, 1920, 1920);
}

NXTEST(finalize_mid_film_joins_worker_and_ends_audio_decoder) {
    const game::Info* saved_info = &game::info();
    game::Info sw2 = *saved_info;
    sw2.platform = game::Platform::Switch2;
    sw2.movie_video_decoder = true;
    game::set_current(&sw2);

    if (!media::install_video_codec_hle()) { game::set_current(saved_info); nxtest::skip("built without a VP9 decoder"); return; }
    CHECK(media::install_audio_decoder_hle());

    const auto before = media::video_codec_stats();

    // Set up an AudioDecoder with registered frames and mark it gated/held behind video PTS
    alignas(16) uint8_t adec_obj[64]{};
    alignas(16) uint8_t af0[0x40]{};
    alignas(16) uint8_t abuf[0x40]{};
    std::vector<uint8_t> pcm_out(4096, 0);
    // AudioDecoder layout: AudioFrame +0x00 = Buffer*; Buffer +0x00 = data, +0x08 = cap, +0x10 = filled, +0x18 = time
    uint64_t p_buf = reinterpret_cast<uint64_t>(abuf);
    uint64_t p_data = reinterpret_cast<uint64_t>(pcm_out.data());
    uint64_t cap = pcm_out.size();
    std::memcpy(af0 + 0x00, &p_buf, 8);
    std::memcpy(abuf + 0x00, &p_data, 8);
    std::memcpy(abuf + 0x08, &cap, 8);
    uint64_t frame_list[1] = {reinterpret_cast<uint64_t>(af0)};

    call_hle("_ZN5movie12AudioDecoder10InitializeEPvmN2nn5movie13MediaMimeTypeENS_24AudioDecoderOutputFormatENS_14AudioCodecModeE",
             {reinterpret_cast<uint64_t>(adec_obj), 0, 0, 66, 2, 1});
    call_hle("_ZN5movie12AudioDecoder18RegisterAudioFrameEPPNS_10AudioFrameEi",
             {reinterpret_cast<uint64_t>(adec_obj), reinterpret_cast<uint64_t>(frame_list), 1});

    // Initialize an AV1 decoder, submit non-EOS packets while started, then finalize immediately with pending > 0
    alignas(16) uint8_t vdec_obj[64]{};
    call_hle("_ZN2nn5codec36InitializeAv1DecoderByTransferMemoryEPNS0_14Av1DecoderTypeEPvmmttjNS0_23VideoDecoderInputFormatENS0_24VideoDecoderOutputFormatENS0_22VideoDecoderOutputModeE",
             {reinterpret_cast<uint64_t>(vdec_obj), 0, 0, 0, 1280, 720, 1, 0, 3, 1});
    call_hle("_ZN2nn5codec15StartAv1DecoderEPNS0_14Av1DecoderTypeE", {reinterpret_cast<uint64_t>(vdec_obj)});

    const std::vector<uint8_t> pkt(256, 0);
    for (int i = 0; i < 4; ++i) {
        call_hle("_ZN2nn5codec27SubmitAv1DecoderInputBufferEPNS0_14Av1DecoderTypeEPKvmNS_8TimeSpanEb",
                 {reinterpret_cast<uint64_t>(vdec_obj), reinterpret_cast<uint64_t>(pkt.data()), pkt.size(),
                  static_cast<uint64_t>(i) * 33'000'000ull, 0});
    }

    // Finalizing while worker is busy / packets remain pending must join cleanly and mark audio EOS
    call_hle("_ZN2nn5codec18FinalizeAv1DecoderEPNS0_14Av1DecoderTypeE", {reinterpret_cast<uint64_t>(vdec_obj)});

    const auto after = media::video_codec_stats();
    CHECK_EQ(after.decoders_created, before.decoders_created + 1);
    CHECK_EQ(after.decoders_destroyed, before.decoders_destroyed + 1);
    CHECK(!media::media_film_active());

    // AudioDecoder must now deliver an EOS-flagged frame (byte +0x10 == 1) without hanging behind the gate
    uint64_t acquired = 0;
    int32_t rc_flag = -1;
    const uint64_t r = call_hle("_ZN5movie12AudioDecoder17AcquireAudioFrameEPPNS_10AudioFrameEPi",
                                {reinterpret_cast<uint64_t>(adec_obj), reinterpret_cast<uint64_t>(&acquired), reinterpret_cast<uint64_t>(&rc_flag)});
    CHECK_EQ(r, 0ull);
    CHECK_EQ(acquired, reinterpret_cast<uint64_t>(af0));
    CHECK_EQ(af0[0x10], 1);

    call_hle("_ZN5movie12AudioDecoder8FinalizeEv", {reinterpret_cast<uint64_t>(adec_obj)});
    game::set_current(saved_info);
}

// Handover 80 §368: the DLC's second CG froze for 35 s because a burst delivery left two frames in `ready` while the AutoClear
// output event can hold one signal. The client wakes once per AcquireAudioFrame, so the frame that carries the end flag - the
// audio track ends about 0.8 s before the picture - was never picked up and AllTracksEndOfStream waited out its timeout.
// The fix re-signals inside adec_acquire while `ready` still holds a frame; this asserts the wake, not just the delivery.
NXTEST(adec_resignals_so_the_end_frame_is_not_stranded) {
    const game::Info* saved_info = &game::info();
    game::Info sw2 = *saved_info;
    sw2.platform = game::Platform::Switch2;
    sw2.movie_video_decoder = true;
    game::set_current(&sw2);

    if (!media::install_video_codec_hle()) { game::set_current(saved_info); nxtest::skip("built without a VP9 decoder"); return; }
    CHECK(media::install_audio_decoder_hle());

    alignas(16) uint8_t adec_obj[64]{};
    alignas(16) uint8_t af0[0x40]{}, af1[0x40]{};
    alignas(16) uint8_t abuf0[0x40]{}, abuf1[0x40]{};
    std::vector<uint8_t> pcm0(4096, 0), pcm1(4096, 0);
    uint64_t b0 = reinterpret_cast<uint64_t>(abuf0), b1 = reinterpret_cast<uint64_t>(abuf1);
    uint64_t d0 = reinterpret_cast<uint64_t>(pcm0.data()), d1 = reinterpret_cast<uint64_t>(pcm1.data());
    uint64_t c0 = pcm0.size(), c1 = pcm1.size();
    std::memcpy(af0 + 0x00, &b0, 8);
    std::memcpy(abuf0 + 0x00, &d0, 8);
    std::memcpy(abuf0 + 0x08, &c0, 8);
    std::memcpy(af1 + 0x00, &b1, 8);
    std::memcpy(abuf1 + 0x00, &d1, 8);
    std::memcpy(abuf1 + 0x08, &c1, 8);

    uint64_t frame_list[2] = {reinterpret_cast<uint64_t>(af0), reinterpret_cast<uint64_t>(af1)};
    call_hle("_ZN5movie12AudioDecoder10InitializeEPvmN2nn5movie13MediaMimeTypeENS_24AudioDecoderOutputFormatENS_14AudioCodecModeE",
             {reinterpret_cast<uint64_t>(adec_obj), 0, 0, 66, 2, 1});
    call_hle("_ZN5movie12AudioDecoder18RegisterAudioFrameEPPNS_10AudioFrameEi",
             {reinterpret_cast<uint64_t>(adec_obj), reinterpret_cast<uint64_t>(frame_list), 2});

    // The burst: both frames land in `ready` and the event is signalled once, which is all an AutoClear event can hold.
    media::adec_test_seed_ready(reinterpret_cast<uint64_t>(adec_obj), 2);
    CHECK(media::adec_test_take_output_signal(reinterpret_cast<uint64_t>(adec_obj)));

    uint64_t got = 0;
    int32_t rc_flag = -1;
    call_hle("_ZN5movie12AudioDecoder17AcquireAudioFrameEPPNS_10AudioFrameEPi",
             {reinterpret_cast<uint64_t>(adec_obj), reinterpret_cast<uint64_t>(&got), reinterpret_cast<uint64_t>(&rc_flag)});
    const uint64_t first = got;
    CHECK(first == reinterpret_cast<uint64_t>(af0) || first == reinterpret_cast<uint64_t>(af1));
    // The frame still in `ready` is the one the burst left behind: it is the one that carries the end flag when the audio track
    // ends first, and the one §368 stranded.
    const uint64_t second = first == reinterpret_cast<uint64_t>(af0) ? reinterpret_cast<uint64_t>(af1) : reinterpret_cast<uint64_t>(af0);
    *reinterpret_cast<uint8_t*>(second + 0x10) = 1;
    // Without the re-signal the client never wakes again and the film stalls to its 35 s timeout.
    CHECK(media::adec_test_take_output_signal(reinterpret_cast<uint64_t>(adec_obj)));

    got = 0;
    rc_flag = -1;
    call_hle("_ZN5movie12AudioDecoder17AcquireAudioFrameEPPNS_10AudioFrameEPi",
             {reinterpret_cast<uint64_t>(adec_obj), reinterpret_cast<uint64_t>(&got), reinterpret_cast<uint64_t>(&rc_flag)});
    CHECK_EQ(got, second);
    CHECK_EQ(*reinterpret_cast<uint8_t*>(second + 0x10), 1);

    call_hle("_ZN5movie12AudioDecoder8FinalizeEv", {reinterpret_cast<uint64_t>(adec_obj)});
    game::set_current(saved_info);
}

// The end marker of a sound track whose frames were all taken already: the empty end frame is announced, or the player waits for ever.
NXTEST(adec_end_marker_with_empty_queues_signals_the_end_frame) {
    const game::Info* saved_info = &game::info();
    game::Info sw2 = *saved_info;
    sw2.platform = game::Platform::Switch2;
    sw2.movie_video_decoder = true;
    game::set_current(&sw2);

    if (!media::install_video_codec_hle()) { game::set_current(saved_info); nxtest::skip("built without a VP9 decoder"); return; }
    CHECK(media::install_audio_decoder_hle());

    alignas(16) uint8_t adec_obj[64]{}, af[0x40]{}, abuf[0x40]{}, packet[0x40]{};
    const uint64_t self = reinterpret_cast<uint64_t>(adec_obj), frame = reinterpret_cast<uint64_t>(af), buf = reinterpret_cast<uint64_t>(abuf);
    std::memcpy(af, &buf, 8);
    const uint64_t frame_list[1] = {frame};
    call_hle("_ZN5movie12AudioDecoder10InitializeEPvmN2nn5movie13MediaMimeTypeENS_24AudioDecoderOutputFormatENS_14AudioCodecModeE",
             {self, 0, 0, 66, 2, 1});
    call_hle("_ZN5movie12AudioDecoder18RegisterAudioFrameEPPNS_10AudioFrameEi", {self, reinterpret_cast<uint64_t>(frame_list), 1});
    CHECK(!media::adec_test_take_output_signal(self));
    call_hle("_ZN5movie12AudioDecoder11DecodeAsyncEPKN2nn5movie6BufferE", {self, reinterpret_cast<uint64_t>(packet)});
    CHECK(media::adec_test_take_output_signal(self));
    uint64_t got = 0;
    int32_t rc_flag = -1;
    call_hle("_ZN5movie12AudioDecoder17AcquireAudioFrameEPPNS_10AudioFrameEPi",
             {self, reinterpret_cast<uint64_t>(&got), reinterpret_cast<uint64_t>(&rc_flag)});
    CHECK_EQ(got, frame);
    CHECK_EQ(af[0x10], 1);
    call_hle("_ZN5movie12AudioDecoder8FinalizeEv", {self});
    game::set_current(saved_info);
}

// 40 pictures of 256x144, a key frame every 24: a colour test picture in AV1 and VP9, with 8 and with 10 bits.
std::vector<std::vector<uint8_t>> read_ivf(const char* name) {
    std::vector<std::vector<uint8_t>> out;
    FILE* f = std::fopen((std::string(NXRT_TEST_DATA_DIR) + "/" + name).c_str(), "rb");
    if (!f) return out;
    uint8_t head[32], frame[12];
    if (std::fread(head, 1, sizeof head, f) == sizeof head)
        while (std::fread(frame, 1, sizeof frame, f) == sizeof frame) {
            uint32_t n;
            std::memcpy(&n, frame, 4);
            if (n > (1u << 20)) break;
            out.emplace_back(n);
            if (std::fread(out.back().data(), 1, n, f) != n) break;
        }
    std::fclose(f);
    return out;
}

NXTEST(films_with_10_bits_show_what_8_bits_show) {
    for (const int codec : {10, 9}) {
        const auto p8 = read_ivf(codec == 10 ? "av1_8.ivf" : "vp9_8.ivf"), p10 = read_ivf(codec == 10 ? "av1_10.ivf" : "vp9_10.ivf");
        REQUIRE(p8.size() >= 40 && p10.size() >= 40);
        std::vector<media::FfDecPicture> a, b;
        media::decode_clip_for_test(codec, p8, false, &a);
        if (a.empty()) { nxtest::skip("built without this decoder"); return; }
        media::decode_clip_for_test(codec, p10, false, &b);
        CHECK_EQ(a.size(), size_t{40});
        REQUIRE(b.size() == a.size());
        for (const size_t i : {size_t{0}, size_t{39}}) {
            REQUIRE(a[i].nv12.size() == b[i].nv12.size() && a[i].w == 256 && a[i].h == 144);
            uint64_t off = 0;
            for (size_t k = 0; k < a[i].nv12.size(); ++k) off += static_cast<uint64_t>(std::abs(a[i].nv12[k] - b[i].nv12[k]));
            CHECK(off < a[i].nv12.size() * 8);           // coded apart, and hard: a few steps a sample (a wrong shift would be 60 and more)
        }
    }
}

NXTEST(key_packets_are_recognised) {
    for (const char* name : {"av1_8.ivf", "av1_10.ivf", "vp9_8.ivf", "vp9_10.ivf"}) {
        const auto p = read_ivf(name);
        REQUIRE(p.size() >= 40);
        std::vector<size_t> keys;
        for (size_t i = 0; i < p.size(); ++i)
            if (media::packet_is_key(name[0] == 'a' ? 10 : 9, p[i].data(), p[i].size())) keys.push_back(i);
        CHECK(keys == (std::vector<size_t>{0, 24}));
        CHECK(!media::packet_is_key(10, p[0].data(), 1));
    }
}

// The hardware decoder dies in the middle: the CPU decoder gets the packets since the last key frame, and every picture comes once.
NXTEST(the_cpu_decoder_takes_over_without_a_gap) {
    std::string why;
    media::FfDec* hw = media::ffdec_create(10, &why);
    if (!hw) { nxtest::skip(("no hardware decoder: " + why).c_str()); return; }
    media::ffdec_destroy(hw);
    const auto p = read_ivf("av1_8.ivf");
    REQUIRE(p.size() == 40);
    std::vector<media::FfDecPicture> cpu;
    media::decode_clip_for_test(10, p, false, &cpu);
    if (cpu.empty()) { nxtest::skip("built without this decoder"); return; }
    // A card without this codec gives a decoder too, which fails at the first picture: then the CPU has to show everything from there.
    media::ffdec_fail_after_for_test(39);
    std::vector<media::FfDecPicture> any;
    media::decode_clip_for_test(10, p, true, &any);
    const bool works = media::ffdec_fail_after_for_test(-1);
    for (const int fail : {-1, 0, 1, 10, 23, 24, 25, 39}) {
        media::ffdec_fail_after_for_test(fail);
        std::vector<media::FfDecPicture> got;
        media::decode_clip_for_test(10, p, true, &got);
        CHECK_EQ(media::ffdec_fail_after_for_test(-1), works ? fail >= 0 : fail == 0);
        CHECK_EQ(got.size(), cpu.size());
        size_t same = 0;
        for (size_t i = 0; i < got.size() && i < cpu.size(); ++i) same += got[i].nv12 == cpu[i].nv12;
        CHECK_EQ(same, cpu.size());
    }
}

NXTEST(av1_delayed_frames_drain_on_eos) {
    const char* path = std::getenv("NXRT_TEST_AV1_PKTS");
    if (!path || !*path) {
        nxtest::skip("NXRT_TEST_AV1_PKTS is not set");
        return;
    }
    FILE* f = std::fopen(path, "rb");
    CHECK(f != nullptr);
    if (!f) return;
    uint32_t count = 0;
    std::fread(&count, 4, 1, f);
    std::vector<std::vector<uint8_t>> pkts(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t sz = 0;
        std::fread(&sz, 4, 1, f);
        pkts[i].resize(sz);
        std::fread(pkts[i].data(), 1, sz, f);
    }
    std::fclose(f);

    const game::Info* saved_info = &game::info();
    game::Info sw2 = *saved_info;
    sw2.platform = game::Platform::Switch2;
    sw2.movie_video_decoder = true;
    game::set_current(&sw2);
    if (!media::install_video_codec_hle()) { game::set_current(saved_info); nxtest::skip("built without a VP9 decoder"); return; }

    const auto before = media::video_codec_stats();

    alignas(16) uint8_t pref[64]{};
    {
        ::Ctx c{};
        static thread_local unsigned char stack[512];
        c.x[31] = reinterpret_cast<uint64_t>(stack + 256);
        c.x[30] = 0x7100000100ull;
        c.x[8] = reinterpret_cast<uint64_t>(pref);
        c.x[0] = 3840;
        c.x[1] = 2160;
        c.x[2] = 3;
        c.x[3] = 0;
        dispatch_call(&c, hle_address("_ZN2nn5codec25MakeDecodeImagePreferenceEttNS0_24VideoDecoderOutputFormatENS0_15ImageTilingModeE"));
    }

    size_t pool_sz = 0, pool_align = 0;
    call_hle("_ZN2nn5codec31CalculateDecoderImagePoolBufferEPmS1_RKNS0_27VideoDecoderImagePreferenceEj",
             {reinterpret_cast<uint64_t>(&pool_sz), reinterpret_cast<uint64_t>(&pool_align), reinterpret_cast<uint64_t>(pref), 4});
    std::vector<uint8_t> pool_mem(pool_sz + 4096);
    alignas(16) uint8_t pool_obj[64]{};
    call_hle("_ZN2nn5codec26InitializeDecoderImagePoolEPNS0_25VideoDecoderImagePoolTypeEPvmRKNS0_27VideoDecoderImagePreferenceEj",
             {reinterpret_cast<uint64_t>(pool_obj), reinterpret_cast<uint64_t>(pool_mem.data()), pool_sz, reinterpret_cast<uint64_t>(pref), 4});

    alignas(16) uint8_t vdec_obj[64]{};
    call_hle("_ZN2nn5codec36InitializeAv1DecoderByTransferMemoryEPNS0_14Av1DecoderTypeEPvmmttjNS0_23VideoDecoderInputFormatENS0_24VideoDecoderOutputFormatENS0_22VideoDecoderOutputModeE",
             {reinterpret_cast<uint64_t>(vdec_obj), 0, 0, 0, 3840, 2160, 1, 0, 3, 1});
    for (uint32_t i = 0; i < 4; ++i) {
        call_hle("_ZN2nn5codec24RegisterAv1DecoderBufferEPNS0_14Av1DecoderTypeEjPNS0_25VideoDecoderImagePoolTypeEj",
                 {reinterpret_cast<uint64_t>(vdec_obj), i, reinterpret_cast<uint64_t>(pool_obj), i});
    }
    call_hle("_ZN2nn5codec15StartAv1DecoderEPNS0_14Av1DecoderTypeE", {reinterpret_cast<uint64_t>(vdec_obj)});

    const auto t0 = std::chrono::steady_clock::now();
    for (uint32_t i = 0; i < count; ++i) {
        call_hle("_ZN2nn5codec27SubmitAv1DecoderInputBufferEPNS0_14Av1DecoderTypeEPKvmNS_8TimeSpanEb",
                 {reinterpret_cast<uint64_t>(vdec_obj), reinterpret_cast<uint64_t>(pkts[i].data()), pkts[i].size(),
                  static_cast<uint64_t>(i) * 33'333'333ull, 0});
    }
    call_hle("_ZN2nn5codec27SubmitAv1DecoderInputBufferEPNS0_14Av1DecoderTypeEPKvmNS_8TimeSpanEb",
             {reinterpret_cast<uint64_t>(vdec_obj), 0, 0, 0, 1});

    uint32_t pictures = 0;
    bool got_eos = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!got_eos && std::chrono::steady_clock::now() < deadline) {
        uint32_t idx = 0;
        uint64_t fence[2]{};
        const uint64_t rc = call_hle("_ZN2nn5codec29AcquireAv1DecoderOutputBufferEPjPNS_2gs16NativeSyncHandleEPNS0_14Av1DecoderTypeE",
                                     {reinterpret_cast<uint64_t>(&idx), reinterpret_cast<uint64_t>(fence), reinterpret_cast<uint64_t>(vdec_obj)});
        if (rc != 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        while (!call_hle("_ZN2nn2gs17TryWaitNativeSyncERKNS0_16NativeSyncHandleE", {reinterpret_cast<uint64_t>(fence)})) {
            if (std::chrono::steady_clock::now() >= deadline) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (std::chrono::steady_clock::now() >= deadline) break;
        uint16_t pw = 0, ph = 0, dummy0 = 0, dummy1 = 0;
        int64_t pts = 0;
        uint8_t eos = 0;
        call_hle("_ZN2nn5codec35GetAv1DecoderOutputBufferPropertiesEPtS1_S1_S1_PNS_8TimeSpanEPbPNS0_14Av1DecoderTypeEj",
                 {reinterpret_cast<uint64_t>(&pw), reinterpret_cast<uint64_t>(&ph), reinterpret_cast<uint64_t>(&dummy0),
                  reinterpret_cast<uint64_t>(&dummy1), reinterpret_cast<uint64_t>(&pts), reinterpret_cast<uint64_t>(&eos),
                  reinterpret_cast<uint64_t>(vdec_obj), idx});
        if (eos) {
            got_eos = true;
            break;
        }
        if (pw == 3840 && ph == 2160) ++pictures;
        call_hle("_ZN2nn5codec29ReleaseAv1DecoderOutputBufferEPNS0_14Av1DecoderTypeEjNS_2gs16NativeSyncHandleE",
                 {reinterpret_cast<uint64_t>(vdec_obj), idx, 0, 0});
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  real 4K AV1 via video_codec: %u/%u pictures in %.1f ms (%.1f fps), eos=%d\n",
                pictures, count, ms, pictures * 1000.0 / ms, got_eos ? 1 : 0);

    call_hle("_ZN2nn5codec18FinalizeAv1DecoderEPNS0_14Av1DecoderTypeE", {reinterpret_cast<uint64_t>(vdec_obj)});
    call_hle("_ZN2nn5codec24FinalizeDecoderImagePoolEPNS0_25VideoDecoderImagePoolTypeE", {reinterpret_cast<uint64_t>(pool_obj)});

    const auto after = media::video_codec_stats();
    CHECK(got_eos);
    CHECK_EQ(pictures, count);
    CHECK_EQ(after.decode_errors, before.decode_errors);
    game::set_current(saved_info);
}

// A Flush has to rebuild the output queues rather than append to them, and drop the stream's end-of-stream bookkeeping.
// The old code pushed every registered buffer into pend/fifo again (one picture could land in the same buffer twice and
// the client could acquire it twice), and a latched eos_queued swallowed the next stream's end, leaving the player to
// wait out its ~35 s timeout. Both are what a loop / seek / stop-start on the same decoder hits ([media] audit A1/B3).
NXTEST(flush_rebuilds_queues_and_resets_the_end_of_stream) {
    const game::Info* saved_info = &game::info();
    game::Info sw2 = *saved_info;
    sw2.platform = game::Platform::Switch2;
    sw2.movie_video_decoder = true;
    game::set_current(&sw2);
    if (!media::install_video_codec_hle()) { game::set_current(saved_info); nxtest::skip("built without a VP9 decoder"); return; }

    alignas(16) uint8_t pref[64]{};
    {
        ::Ctx c{};
        static thread_local unsigned char stack[512];
        c.x[31] = reinterpret_cast<uint64_t>(stack + 256);
        c.x[30] = 0x7100000100ull;
        c.x[8] = reinterpret_cast<uint64_t>(pref);
        c.x[0] = 3840;
        c.x[1] = 2160;
        c.x[2] = 3;
        c.x[3] = 0;
        dispatch_call(&c, hle_address("_ZN2nn5codec25MakeDecodeImagePreferenceEttNS0_24VideoDecoderOutputFormatENS0_15ImageTilingModeE"));
    }
    size_t pool_sz = 0, pool_align = 0;
    call_hle("_ZN2nn5codec31CalculateDecoderImagePoolBufferEPmS1_RKNS0_27VideoDecoderImagePreferenceEj",
             {reinterpret_cast<uint64_t>(&pool_sz), reinterpret_cast<uint64_t>(&pool_align), reinterpret_cast<uint64_t>(pref), 2});
    std::vector<uint8_t> pool_mem(pool_sz + 4096);
    alignas(16) uint8_t pool_obj[64]{};
    call_hle("_ZN2nn5codec26InitializeDecoderImagePoolEPNS0_25VideoDecoderImagePoolTypeEPvmRKNS0_27VideoDecoderImagePreferenceEj",
             {reinterpret_cast<uint64_t>(pool_obj), reinterpret_cast<uint64_t>(pool_mem.data()), pool_sz, reinterpret_cast<uint64_t>(pref), 2});

    alignas(16) uint8_t vdec_obj[64]{};
    call_hle("_ZN2nn5codec36InitializeAv1DecoderByTransferMemoryEPNS0_14Av1DecoderTypeEPvmmttjNS0_23VideoDecoderInputFormatENS0_24VideoDecoderOutputFormatENS0_22VideoDecoderOutputModeE",
             {reinterpret_cast<uint64_t>(vdec_obj), 0, 0, 0, 3840, 2160, 1, 0, 3, 1});
    for (uint32_t i = 0; i < 2; ++i)
        call_hle("_ZN2nn5codec24RegisterAv1DecoderBufferEPNS0_14Av1DecoderTypeEjPNS0_25VideoDecoderImagePoolTypeEj",
                 {reinterpret_cast<uint64_t>(vdec_obj), i, reinterpret_cast<uint64_t>(pool_obj), i});
    call_hle("_ZN2nn5codec15StartAv1DecoderEPNS0_14Av1DecoderTypeE", {reinterpret_cast<uint64_t>(vdec_obj)});

    auto acquire = [&](uint32_t* idx) {
        uint64_t fence[2]{};
        return call_hle("_ZN2nn5codec29AcquireAv1DecoderOutputBufferEPjPNS_2gs16NativeSyncHandleEPNS0_14Av1DecoderTypeE",
                        {reinterpret_cast<uint64_t>(idx), reinterpret_cast<uint64_t>(fence), reinterpret_cast<uint64_t>(vdec_obj)});
    };
    auto flush = [&] { call_hle("_ZN2nn5codec15FlushAv1DecoderEPNS0_14Av1DecoderTypeE", {reinterpret_cast<uint64_t>(vdec_obj)}); };
    auto submit_eos = [&] {
        return call_hle("_ZN2nn5codec27SubmitAv1DecoderInputBufferEPNS0_14Av1DecoderTypeEPKvmNS_8TimeSpanEb",
                        {reinterpret_cast<uint64_t>(vdec_obj), 0, 0, 0, 1});
    };
    auto wait_for_eos = [&]() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline) {
            uint32_t i = 0;
            uint64_t fence[2]{};
            if (acquire(&i) != static_cast<uint64_t>(0)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            while (!call_hle("_ZN2nn2gs17TryWaitNativeSyncERKNS0_16NativeSyncHandleE", {reinterpret_cast<uint64_t>(fence)})) {
                if (std::chrono::steady_clock::now() >= deadline) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (std::chrono::steady_clock::now() >= deadline) break;
            uint16_t pw = 0, ph = 0, d0 = 0, d1 = 0;
            int64_t pts = 0;
            uint8_t eos = 0;
            call_hle("_ZN2nn5codec35GetAv1DecoderOutputBufferPropertiesEPtS1_S1_S1_PNS_8TimeSpanEPbPNS0_14Av1DecoderTypeEj",
                     {reinterpret_cast<uint64_t>(&pw), reinterpret_cast<uint64_t>(&ph), reinterpret_cast<uint64_t>(&d0),
                      reinterpret_cast<uint64_t>(&d1), reinterpret_cast<uint64_t>(&pts), reinterpret_cast<uint64_t>(&eos),
                      reinterpret_cast<uint64_t>(vdec_obj), i});
            if (eos) return true;
            call_hle("_ZN2nn5codec29ReleaseAv1DecoderOutputBufferEPNS0_14Av1DecoderTypeEjNS_2gs16NativeSyncHandleE",
                     {reinterpret_cast<uint64_t>(vdec_obj), i, 0, 0});
        }
        return false;
    };

    // 1) Flush while both registered buffers are still waiting: the queues must be rebuilt, not appended to. Appending
    //    leaves four fifo entries for two buffers, so the third Acquire would succeed instead of answering 3604.
    flush();
    uint32_t i0 = 0, i1 = 0, i2 = 0;
    const uint64_t a0 = acquire(&i0), a1 = acquire(&i1), a2 = acquire(&i2);
    CHECK_EQ(a0, static_cast<uint64_t>(0));
    CHECK_EQ(a1, static_cast<uint64_t>(0));
    CHECK(a2 != static_cast<uint64_t>(0));   // 3604: only two buffers exist

    // A flushed fence stays open, or the player would fetch a picture that is not there. Stop lets every fence go, and one given back afterwards
    // too; the properties say there is no picture. After the next Start they wait again.
    const auto take = [&](uint32_t* idx, uint64_t* fence) {
        return call_hle("_ZN2nn5codec29AcquireAv1DecoderOutputBufferEPjPNS_2gs16NativeSyncHandleEPNS0_14Av1DecoderTypeE",
                        {reinterpret_cast<uint64_t>(idx), reinterpret_cast<uint64_t>(fence), reinterpret_cast<uint64_t>(vdec_obj)});
    };
    const auto reached = [](const uint64_t* fence) { return call_hle("_ZN2nn2gs17TryWaitNativeSyncERKNS0_16NativeSyncHandleE", {reinterpret_cast<uint64_t>(fence)}) & 1; };
    const auto give = [&](uint32_t idx) {
        call_hle("_ZN2nn5codec29ReleaseAv1DecoderOutputBufferEPNS0_14Av1DecoderTypeEjNS_2gs16NativeSyncHandleE", {reinterpret_cast<uint64_t>(vdec_obj), idx, 0, 0});
    };
    flush();
    uint32_t held = 0;
    uint64_t f0[2]{}, f1[2]{}, f2[2]{};
    CHECK_EQ(take(&held, f0), static_cast<uint64_t>(0));
    CHECK(!reached(f0));
    flush();
    CHECK(!reached(f0));
    CHECK_EQ(take(&held, f1), static_cast<uint64_t>(0));
    call_hle("_ZN2nn5codec14StopAv1DecoderEPNS0_14Av1DecoderTypeE", {reinterpret_cast<uint64_t>(vdec_obj)});
    CHECK(reached(f1));
    give(held);
    CHECK(reached(f1));
    const uint32_t given = held;
    CHECK_EQ(take(&held, f2), static_cast<uint64_t>(0));
    CHECK(reached(f2));
    CHECK_EQ(take(&held, f2), static_cast<uint64_t>(0));
    CHECK_EQ(held, given);                      // the one that was given back
    CHECK(reached(f2));
    call_hle("_ZN2nn5codec15StartAv1DecoderEPNS0_14Av1DecoderTypeE", {reinterpret_cast<uint64_t>(vdec_obj)});
    give(held);
    CHECK_EQ(take(&held, f2), static_cast<uint64_t>(0));
    CHECK(held == given && !reached(f2));       // without a Flush too
    flush();
    CHECK_EQ(take(&held, f2), static_cast<uint64_t>(0));
    CHECK(!reached(f2));

    // 2) An end of stream after a Flush still reaches a buffer.
    flush();
    CHECK_EQ(submit_eos(), static_cast<uint64_t>(0));
    CHECK(wait_for_eos());

    // 3) ... and the Flush dropped the latch, so a second stream's end is delivered too (the old eos_queued swallowed it).
    flush();
    CHECK_EQ(submit_eos(), static_cast<uint64_t>(0));
    CHECK(wait_for_eos());

    call_hle("_ZN2nn5codec18FinalizeAv1DecoderEPNS0_14Av1DecoderTypeE", {reinterpret_cast<uint64_t>(vdec_obj)});
    call_hle("_ZN2nn5codec24FinalizeDecoderImagePoolEPNS0_25VideoDecoderImagePoolTypeE", {reinterpret_cast<uint64_t>(pool_obj)});
    game::set_current(saved_info);
}
