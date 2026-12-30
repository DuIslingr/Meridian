// SPDX-License-Identifier: GPL-3.0-or-later
// Native Linux SDL3 AudioSink (PipeWire / PulseAudio / ALSA) for audout & audren.
#ifndef _WIN32
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_device_pick.h"
#include "nxrt/audio_sink.h"
#include "nxrt/config.h"
#include "nxrt/log.h"

namespace nxrt::audio {

using LinuxSinkFactory = std::shared_ptr<AudioSink> (*)();
void register_linux_audio_sink(LinuxSinkFactory fn);
void register_linux_device_list(std::vector<OutputDevice> (*fn)());

namespace {

constexpr const char* kTag = "audio.sdl";

// The sink's thread and the settings page both come here.
bool ensure_sdl_audio() {
    static std::mutex mu;
    std::lock_guard<std::mutex> lk(mu);
    if (SDL_WasInit(SDL_INIT_AUDIO)) return true;
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) return true;
    NXLOG_W(kTag, "SDL_InitSubSystem(AUDIO) failed: %s", SDL_GetError());
    return false;
}

struct Playback {
    std::vector<SDL_AudioDeviceID> ids;
    std::vector<std::string> names;
};

Playback playback_devices() {
    Playback p;
    int n = 0;
    SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&n);
    for (int i = 0; ids && i < n; ++i) {
        const char* name = SDL_GetAudioDeviceName(ids[i]);
        if (!name || !*name) continue;
        p.ids.push_back(ids[i]);
        p.names.emplace_back(name);
    }
    SDL_free(ids);
    return p;
}

std::vector<OutputDevice> list_sdl_devices() {
    std::vector<OutputDevice> out;
    if (!ensure_sdl_audio()) return out;
    for (std::string& name : playback_devices().names) {
        OutputDevice d;
        d.name = std::move(name);
        out.push_back(std::move(d));
    }
    return out;
}

// [audio] device: "default" or a device's name (the settings page writes it). A device that is not there now: the system's default, and
// *stand_in says so.
SDL_AudioDeviceID chosen_device(bool* stand_in) {
    *stand_in = false;
    const std::string want = config_get_str("audio", "device", "default");
    if (is_default_device(want)) return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    const Playback p = playback_devices();
    const int i = pick_device(p.names, want);
    if (i < 0) {
        NXLOG_W(kTag, "output device \"%s\" not found: using the system default", want.c_str());
        *stand_in = true;
        return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    }
    NXLOG_I(kTag, "output device: %s", p.names[static_cast<size_t>(i)].c_str());
    return p.ids[static_cast<size_t>(i)];
}

class SdlAudioSink final : public AudioSink {
public:
    ~SdlAudioSink() override { close(); if (reopen_.joinable()) reopen_.join(); }

    bool open(uint32_t sample_rate, uint32_t channels) override {
        std::lock_guard<std::mutex> lk(mu_);
        close_locked();
        if (!sample_rate || !channels) return false;
        if (!ensure_sdl_audio()) return false;
        stream_ = open_stream(sample_rate, channels, &where_);
        next_look_ = Clock::now() + kLookAgain;
        if (!stream_) {
            NXLOG_W(kTag, "SDL_OpenAudioDeviceStream(%u Hz, %u ch) failed: %s", sample_rate, channels, SDL_GetError());
            return false;
        }
        rate_ = sample_rate;
        channels_ = channels;
        started_ = false;
        drained_at_ = Clock::now();
        stall_wait_ = kStallFirst;
        SDL_SetAudioStreamGain(stream_, effective_volume());
        SDL_ResumeAudioStreamDevice(stream_);
        return true;
    }

    void close() override {
        std::lock_guard<std::mutex> lk(mu_);
        close_locked();
    }

    uint32_t write(const int16_t* pcm, uint32_t frames) override {
        if (!pcm || !frames) return 0;
        std::lock_guard<std::mutex> lk(mu_);
        if (!stream_ || !channels_) return 0;
        frames_written_.fetch_add(frames, std::memory_order_relaxed);
        SDL_SetAudioStreamGain(stream_, effective_volume());
        const uint32_t q_before = queued_frames_locked();
        if (started_ && q_before == 0) underruns_.fetch_add(1, std::memory_order_relaxed);
        // Cap host queue at ~250 ms so latency never runs away if guest submits bursts.
        const uint32_t max_q = std::max<uint32_t>(rate_ / 4, 4096u);
        if (q_before < last_q_) {
            drained_at_ = Clock::now();
            if (!reopening_) stall_wait_ = kStallFirst;
        }
        last_q_ = q_before;
        if (q_before >= max_q) {
            reopen_if_stalled_locked();
            frames_dropped_.fetch_add(frames, std::memory_order_relaxed);
            return 0;
        }
        const uint32_t take = std::min(frames, max_q - q_before);
        const int bytes = static_cast<int>(take * channels_ * sizeof(int16_t));
        if (!SDL_PutAudioStreamData(stream_, pcm, bytes)) {
            frames_dropped_.fetch_add(frames, std::memory_order_relaxed);
            return 0;
        }
        started_ = true;
        frames_accepted_.fetch_add(take, std::memory_order_relaxed);
        if (take < frames) frames_dropped_.fetch_add(frames - take, std::memory_order_relaxed);
        const uint32_t q_after = q_before + take;
        last_q_ = q_after;   // what the device plays until the next write shows, also when it plays all of it
        update_bounds(q_after);
        return take;
    }

    uint32_t queued_frames() override {
        std::lock_guard<std::mutex> lk(mu_);
        return queued_frames_locked();
    }

    void drop_queued() override {
        std::lock_guard<std::mutex> lk(mu_);
        if (stream_) SDL_ClearAudioStream(stream_);
        started_ = false;                 // an empty queue is meant now, no underrun
        last_q_ = 0;
        drained_at_ = Clock::now();
    }

    bool has_device_clock() const override { return true; }

    // SDL moves a stream on the system's default device along when that changes. One opened on a named device stays with it: once the device
    // is gone the samples are thrown away.
    bool lost() override {
        std::lock_guard<std::mutex> lk(mu_);
        if (!stream_ || reopening_ || (where_.dev == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK && !where_.stand_in)) return false;
        if (Clock::now() < next_look_) return false;
        next_look_ = Clock::now() + kLookAgain;
        const Playback p = playback_devices();
        return chosen_device_moved(p.names, config_get_str("audio", "device", "default"), where_.stand_in,
                                   std::find(p.ids.begin(), p.ids.end(), where_.dev) != p.ids.end());
    }
    const char* name() const override { return "sdl3"; }

    SinkStats stats() override {
        SinkStats s;
        s.frames_written = frames_written_.load(std::memory_order_relaxed);
        s.frames_accepted = frames_accepted_.load(std::memory_order_relaxed);
        s.frames_dropped = frames_dropped_.load(std::memory_order_relaxed);
        s.underruns = underruns_.load(std::memory_order_relaxed);
        s.queued_peak_frames = queue_peak_.load(std::memory_order_relaxed);
        const uint32_t low = queue_low_.load(std::memory_order_relaxed);
        s.queued_low_frames = low == 0xffffffffu ? 0 : low;
        s.sample_rate = rate_;
        return s;
    }

private:
    using Clock = std::chrono::steady_clock;
    static constexpr auto kStallFirst = std::chrono::seconds(3), kStallMost = std::chrono::seconds(60);

    static constexpr auto kLookAgain = std::chrono::seconds(2);
    struct Where {
        SDL_AudioDeviceID dev = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
        bool stand_in = false;        // the default device plays because the chosen one was not there
    };

    static SDL_AudioStream* open_stream(uint32_t rate, uint32_t channels, Where* where) {
        SDL_AudioSpec spec{};
        spec.format = SDL_AUDIO_S16;
        spec.channels = static_cast<int>(channels);
        spec.freq = static_cast<int>(rate);
        const SDL_AudioDeviceID dev = where->dev = chosen_device(&where->stand_in);
        SDL_AudioStream* s = SDL_OpenAudioDeviceStream(dev, &spec, nullptr, nullptr);
        if (!s && dev != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) {
            NXLOG_W(kTag, "the chosen output device does not open (%s): using the system default", SDL_GetError());
            s = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
            *where = {};              // it is there but does not open: no use looking for it
        }
        return s;
    }

    // The queue is full and has not shrunk for seconds: the device stopped taking samples (a screen that went to sleep takes its HDMI sound
    // along), and the game would stay silent for good. Opened anew on a thread of its own, since that can take seconds; mu_ held.
    void reopen_if_stalled_locked() {
        if (reopening_ || Clock::now() - drained_at_ < stall_wait_) return;
        if (reopen_.joinable()) reopen_.join();              // it has ended: reopening_ is its last word
        NXLOG_W(kTag, "the output device takes no samples: opening it again");
        drained_at_ = Clock::now();
        stall_wait_ = std::min<Clock::duration>(stall_wait_ * 2, kStallMost);
        reopening_ = true;
        reopen_ = std::thread([this, old = stream_, rate = rate_, channels = channels_] {
            Where where;
            SDL_AudioStream* fresh = open_stream(rate, channels, &where);
            SDL_AudioStream* gone = fresh;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (fresh && old && stream_ == old && rate_ == rate && channels_ == channels) {        // not closed or opened by the game meanwhile
                    gone = old;
                    stream_ = fresh;
                    where_ = where;
                    started_ = false;
                    last_q_ = 0;
                    SDL_SetAudioStreamGain(stream_, effective_volume());
                    SDL_ResumeAudioStreamDevice(stream_);
                }
                drained_at_ = Clock::now();
                reopening_ = false;
            }
            if (gone) SDL_DestroyAudioStream(gone);
        });
    }

    void close_locked() {
        if (stream_) {
            SDL_DestroyAudioStream(stream_);
            stream_ = nullptr;
        }
        started_ = false;
    }

    uint32_t queued_frames_locked() const {
        if (!stream_ || !channels_) return 0;
        const int bytes = SDL_GetAudioStreamQueued(stream_);
        if (bytes <= 0) return 0;
        return static_cast<uint32_t>(bytes) / (channels_ * sizeof(int16_t));
    }

    void update_bounds(uint32_t q) {
        uint32_t p = queue_peak_.load(std::memory_order_relaxed);
        while (q > p && !queue_peak_.compare_exchange_weak(p, q, std::memory_order_relaxed)) {}
        uint32_t l = queue_low_.load(std::memory_order_relaxed);
        while (q < l && !queue_low_.compare_exchange_weak(l, q, std::memory_order_relaxed)) {}
    }

    std::mutex mu_;
    SDL_AudioStream* stream_ = nullptr;
    uint32_t rate_ = 0;
    uint32_t channels_ = 0;
    bool started_ = false;
    Where where_;
    Clock::time_point next_look_{};
    std::thread reopen_;
    bool reopening_ = false;
    uint32_t last_q_ = 0;
    Clock::time_point drained_at_{};
    Clock::duration stall_wait_ = kStallFirst;
    std::atomic<uint64_t> frames_written_{0};
    std::atomic<uint64_t> frames_accepted_{0};
    std::atomic<uint64_t> frames_dropped_{0};
    std::atomic<uint64_t> underruns_{0};
    std::atomic<uint32_t> queue_peak_{0};
    std::atomic<uint32_t> queue_low_{0xffffffffu};
};

std::shared_ptr<AudioSink> make_sdl_audio_sink() {
    return std::make_shared<SdlAudioSink>();
}

}  // namespace

void ensure_sdl_audio_sink_registered() {
    register_linux_audio_sink(&make_sdl_audio_sink);
    register_linux_device_list(&list_sdl_devices);
}

}  // namespace nxrt::audio
#endif
