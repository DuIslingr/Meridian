// SPDX-License-Identifier: GPL-3.0-or-later
// nn::audio's OutputStream on the host (src/services/audio_stream.cpp): lost and missing devices, several streams, formats and gain. No real
// output device is opened.
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include "nxrt/audio_sink.h"
#include "nxrt/audio_stream.h"
#include "nxrt/config.h"
#include "test_framework.h"

NXTEST_GROUP(svc_audio_stream)

using nxrt::audio::OutputStream;

namespace {
bool g_plugged = true, g_stereo_only = false;

struct Device : nxrt::audio::NullSink {
    bool open(uint32_t r, uint32_t c) override {
        ++opened;
        return g_plugged && !(g_stereo_only && c != 2) && NullSink::open(r, c);
    }
    bool lost() override { return !g_plugged; }
    uint32_t write(const int16_t* pcm, uint32_t frames) override {
        got.insert(got.end(), pcm, pcm + static_cast<size_t>(frames) * channels);
        return NullSink::write(pcm, frames);
    }
    const char* name() const override { return "test device"; }
    int opened = 0;
    std::vector<int16_t> got;
};
std::vector<std::shared_ptr<Device>> g_devices;

struct Setup {
    Setup() {
        g_plugged = true, g_stereo_only = false;
        g_devices.clear();
        nxrt::config_clear();
        nxrt::audio::set_sink(nullptr);
        nxrt::audio::set_device_retry_for_test(0);
        nxrt::audio::set_device_sink_factory([]() -> std::shared_ptr<nxrt::audio::AudioSink> {
            g_devices.push_back(std::make_shared<Device>());
            return g_devices.back();
        });
    }
    ~Setup() {
        nxrt::audio::set_device_sink_factory(nullptr);
        nxrt::audio::set_device_retry_for_test(3000);
        nxrt::audio::set_sink(nullptr);
        nxrt::config_clear();
    }
};
}  // namespace

NXTEST(the_stream_goes_on_after_its_device_was_lost) {
    for (const bool shared : {true, false}) {
        Setup setup;
        OutputStream s(48000, 2, 2048, shared);
        const std::vector<int16_t> pcm(480 * 2, 100);
        CHECK_EQ(s.write(pcm.data(), 480), 480u);
        REQUIRE(g_devices.size() == 1);
        CHECK_EQ(g_devices[0]->got.size(), pcm.size());
        g_plugged = false;
        CHECK_EQ(s.write(pcm.data(), 480), 480u);        // taken, for nobody to hear
        CHECK_EQ(g_devices[0]->got.size(), pcm.size());
        g_plugged = true;
        if (!shared) std::this_thread::sleep_for(std::chrono::milliseconds(2050));      // the stream's own handle is asked again every 2 s
        CHECK_EQ(s.write(pcm.data(), 480), 480u);
        CHECK_EQ(g_devices.back()->got.size(), pcm.size() * (shared ? 1 : 2));
    }
}

// The game must neither wait for ever nor write in a loop without a pause.
NXTEST(without_a_device_the_stream_keeps_time) {
    Setup setup;
    g_plugged = false;
    OutputStream s(48000, 2, 2048, false);
    const std::vector<int16_t> pcm(2048 * 2);
    CHECK_EQ(s.free_frames(), 2048u);
    CHECK_EQ(s.write(pcm.data(), 2048), 2048u);
    CHECK(s.free_frames() < 1500);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    CHECK_EQ(s.free_frames(), 2048u);
    CHECK_EQ(g_devices[0]->opened, 1);                 // not at every call
}

// A pause does not count as played: after one the frames written are queued like before it.
NXTEST(time_with_nothing_queued_plays_nothing) {
    Setup setup;
    g_plugged = false;
    OutputStream s(48000, 2, 4096, false);
    const std::vector<int16_t> pcm(4096 * 2);
    s.write(pcm.data(), 480);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK_EQ(s.queued_frames(), 0u);
    s.write(pcm.data(), 4096);                         // 85 ms
    CHECK(s.queued_frames() > 1000u);
}

NXTEST(what_is_queued_can_be_dropped) {
    for (const char* kind : {"auto", "paced", "null"}) {
        Setup setup;
        nxrt::config_set("audio", "sink", kind);
        OutputStream s(48000, 2, 48000, false);
        const std::vector<int16_t> pcm(4096 * 2);
        s.write(pcm.data(), 4096);
        CHECK(s.queued_frames() > 1000u);
        s.drop_queued();
        CHECK_EQ(s.queued_frames(), 0u);
        s.write(pcm.data(), 4096);
        CHECK(s.queued_frames() > 1000u);
    }
}

NXTEST(a_second_stream_has_a_device_of_its_own) {
    Setup setup;
    OutputStream a(48000, 2, 4096, true), b(32000, 2, 4096, false);
    const std::vector<int16_t> pa(960 * 2, 1), pb(480 * 2, 2);
    a.write(pa.data(), 960);
    b.write(pb.data(), 480);
    REQUIRE(g_devices.size() == 2);
    CHECK_EQ(g_devices[0]->rate, 48000u);
    CHECK_EQ(g_devices[1]->rate, 32000u);
    CHECK(g_devices[0]->got == pa);
    CHECK(g_devices[1]->got == pb);
    CHECK(a.queued_frames() > 480u);                   // the other one's frames are not in it
    CHECK(b.queued_frames() <= 480u);
}

NXTEST(formats_become_what_the_device_takes) {
    Setup setup;
    const float mono[4] = {0.5f, -2.0f, 2.0f, 0.0f};
    OutputStream m(48000, 1, 1024, false);
    CHECK_EQ(m.write(mono, 4), 4u);
    CHECK(g_devices[0]->got == (std::vector<int16_t>{16383, 16383, -32768, -32768, 32767, 32767, 0, 0}));
    const int16_t six[6] = {1000, 2000, 100, 0, 10, 20};
    OutputStream w(48000, 6, 1024, false);
    w.write(six, 1);
    CHECK(g_devices[1]->got == std::vector<int16_t>(six, six + 6));
    g_stereo_only = true;
    OutputStream d(48000, 6, 1024, false);
    d.write(six, 1);
    CHECK(g_devices[2]->got == (std::vector<int16_t>{1077, 2084}));      // left + 0.707 centre + 0.707 its rear
}

NXTEST(the_gain_fades) {
    Setup setup;
    OutputStream s(48000, 2, 1024, false);
    const std::vector<int16_t> pcm(10 * 2, 1000);
    s.write(pcm.data(), 1);
    CHECK_EQ(g_devices[0]->got[0], 1000);
    s.set_gain(0.5f, 5);
    s.write(pcm.data(), 10);
    const auto& got = g_devices[0]->got;
    CHECK(got[2] > 850 && got[2] < 950);
    CHECK_EQ(got[2 * 5], 500);
    CHECK_EQ(got[2 * 10], 500);
    s.set_gain(0.0f / 0.0f, 0);                        // not a number: nothing changes
    s.set_gain(-1.0f, 0);
    s.write(pcm.data(), 1);
    CHECK_EQ(got.back(), 500);
    s.set_gain(1.0f, 0);
    s.write(pcm.data(), 1);
    CHECK_EQ(got.back(), 1000);
}
