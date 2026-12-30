// SPDX-License-Identifier: GPL-3.0-or-later
// See nxrt/audio_stream.h. The entry points are replaced as nxnative does it (hle_audio.c, "SDK 21's OutputStream"): there is no auddmg:u
// here, and the SDK would read a list of devices that is not there.
#include "nxrt/audio_stream.h"

#include <algorithm>
#include <cstring>
#include <thread>
#include <unordered_map>

#include "nxrt/abi.h"
#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/nxmodule.h"

namespace nxrt::audio {
namespace {
constexpr const char* kTag = "audio.stream";
constexpr auto kTryAgain = std::chrono::seconds(2);

float as_float(int16_t v) { return v; }
float as_float(float v) { return v == v ? v * 32767.0f : 0.0f; }
int16_t saturate(float v) { return static_cast<int16_t>(std::clamp(v, -32768.0f, 32767.0f)); }
int64_t now_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}  // namespace

OutputStream::OutputStream(uint32_t rate, uint32_t channels, uint32_t capacity, bool shared)
    : rate_(rate), channels_(std::max(1u, channels)), capacity_(capacity), shared_(shared) {}

OutputStream::~OutputStream() {
    std::lock_guard lk(mu_);
    if (open_ && (!shared_ || open_ == sink())) open_->close();
}

void OutputStream::open() {
    std::lock_guard lk(mu_);
    device_locked();
}

AudioSink& OutputStream::device_locked() {
    if (!shared_ && !own_) own_ = make_own_sink();
    const std::shared_ptr<AudioSink> s = shared_ ? sink() : own_;
    if (s == open_ && (shared_ || !s->lost())) return *s;      // sink() looks after the shared one itself
    const auto now = std::chrono::steady_clock::now();
    if (s != refused_ || now >= try_again_) {
        if (s == open_) s->close();
        open_.reset();
        device_channels_ = channels_ >= 6 ? 6 : 2;
        bool ok = s->open(rate_, device_channels_);
        if (!ok && device_channels_ == 6) ok = s->open(rate_, device_channels_ = 2);
        if (ok) {
            open_ = s;
            refused_.reset();
            clock_on_ = false;
            pacing_.reset(now_ns(), s->stats().underruns);
            NXLOG_I(kTag, "%s open: %u Hz, %u of the game's %u channels", s->name(), rate_, device_channels_, channels_);
            return *s;
        }
        if (s != refused_) NXLOG_W(kTag, "%s would not open (%u Hz, %u channels): no sound, tried again every 2 s", s->name(), rate_, channels_);
        refused_ = s;
        try_again_ = now + kTryAgain;
    }
    if (!clock_on_) {
        clock_on_ = true;
        clock_.open(rate_, 2);
    }
    return clock_;
}

template <class T> uint32_t OutputStream::write_any(const T* pcm, uint32_t frames) {
    if (!pcm || !frames) return 0;
    std::lock_guard lk(mu_);
    AudioSink& out = device_locked();
    const uint32_t to = clock_on_ ? 2 : device_channels_;
    pcm_.resize(static_cast<size_t>(frames) * to);
    const float gain = gain_;
    for (uint32_t i = 0; i < frames; ++i) {
        const T* f = pcm + static_cast<size_t>(i) * channels_;
        int16_t* o = &pcm_[static_cast<size_t>(i) * to];
        if (gain_ != gain_to_) {
            gain_ += gain_step_;
            if (gain_step_ == 0.0f || (gain_step_ > 0) == (gain_ >= gain_to_)) gain_ = gain_to_;
        }
        if (channels_ >= 6 && to == 2) {        // the console's own weights
            const float centre = as_float(f[2]) * 0.707f + as_float(f[3]) * 0.251f;
            o[0] = saturate((as_float(f[0]) + centre + as_float(f[4]) * 0.707f) * gain_);
            o[1] = saturate((as_float(f[1]) + centre + as_float(f[5]) * 0.707f) * gain_);
        } else {
            for (uint32_t c = 0; c < to; ++c) o[c] = saturate(as_float(f[channels_ == 1 ? 0 : c]) * gain_);
        }
    }
    const uint32_t wrote = std::min(out.write(pcm_.data(), frames), frames);
    if (wrote < frames && gain != gain_) {      // the rest comes again
        gain_ = gain + gain_step_ * static_cast<float>(wrote);
        if (gain_step_ == 0.0f || (gain_step_ > 0) == (gain_ >= gain_to_)) gain_ = gain_to_;
    }
    if (!clock_on_) pacing_.observe(out.stats().underruns, now_ns());
    return wrote;
}
uint32_t OutputStream::write(const int16_t* pcm, uint32_t frames) { return write_any(pcm, frames); }
uint32_t OutputStream::write(const float* pcm, uint32_t frames) { return write_any(pcm, frames); }

uint32_t OutputStream::queued_frames() {
    std::lock_guard lk(mu_);
    return device_locked().queued_frames();
}

void OutputStream::drop_queued() {
    std::lock_guard lk(mu_);
    device_locked().drop_queued();              // also the shared sink's: it was opened for this stream alone
}

// A game fills the 40 ms or so it asked for, and a frame that takes longer is a click. After one the stream has room for 20 ms more, 40 at most,
// and goes back after half a minute without one.
uint32_t OutputStream::free_frames() {
    std::lock_guard lk(mu_);
    const uint32_t queued = device_locked().queued_frames();
    const uint64_t cap = capacity_ + static_cast<uint64_t>(pacing_.target_ns() - AudioQueuePacing::kBaseTargetNs) * rate_ / 1000000000u;
    return cap > queued ? static_cast<uint32_t>(cap - queued) : 0;
}

void OutputStream::set_gain(float gain, uint32_t fade_frames) {
    if (!(gain >= 0.0f)) return;                // not a number, or below 0
    std::lock_guard lk(mu_);
    gain_to_ = std::min(gain, 16.0f);
    gain_step_ = fade_frames ? (gain_to_ - gain_) / static_cast<float>(fade_frames) : 0.0f;
    if (!fade_frames) gain_ = gain_to_;
}

// ---- the game's side ----------------------------------------------------------------------------------------------------------------
namespace {
constexpr int kFmtPcm16 = 2, kFmtFloat = 5;

struct Guest {
    std::unique_ptr<OutputStream> out;
    bool is_float = false;
    uint32_t rate = 48000;
    std::atomic<int> state{1};           // 1 open and stopped, 2 started
    uint64_t event = 0;                  // the game's SystemEventType
    uint32_t last_queued = 0;            // the watcher's
};
struct Streams {
    std::mutex mu;
    std::mutex signalling;               // held while the watcher signals: a stream that closes takes its event away. Taken before mu
    std::unordered_map<uint64_t, std::shared_ptr<Guest>> all;
};
Streams& streams() {
    static Streams* s = new Streams;     // the watcher runs until the process is gone
    return *s;
}

std::shared_ptr<Guest> of(uint64_t g) {
    std::lock_guard lk(streams().mu);
    const auto it = streams().all.find(g);
    return it == streams().all.end() ? nullptr : it->second;
}

template <class T> T* guest(uint64_t p, uint64_t bytes) { return p && mem::is_mapped(p, bytes) ? reinterpret_cast<T*>(static_cast<uintptr_t>(p)) : nullptr; }

// Calls a function of the game; the caller's registers are put back.
uint64_t call(Ctx* c, const char* name, std::initializer_list<uint64_t> args) {
    const uint64_t fn = nxmodule_find_export(name);
    if (!fn) return 0;
    const Ctx saved = *c;
    size_t i = 0;
    for (const uint64_t a : args) c->x[i++] = a;
    c->x[30] = 0;
    dispatch_call(c, fn);
    const uint64_t r = c->x[0];
    *c = saved;
    return r;
}

// Signals a stream's event whenever the device has played some of what it holds: the game waits on it for room. 5 ms is well under the 40 ms
// a buffer of 1920 frames lasts.
void watch() {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::vector<uint64_t> wake;
        std::lock_guard signalling(streams().signalling);
        {
            std::vector<std::shared_ptr<Guest>> all;
            {
                std::lock_guard lk(streams().mu);
                for (const auto& [g, s] : streams().all) all.push_back(s);
            }
            for (const auto& s : all) {
                if (!s->event || s->state != 2) continue;
                const uint32_t queued = s->out->queued_frames();
                if (queued < s->last_queued || !queued) wake.push_back(s->event);
                s->last_queued = queued;
            }
        }
        for (const uint64_t ev : wake)
            if (mem::is_mapped(ev, 4)) kernel::signal_system_event(ev);      // the waiters are parked on a futex inside the type
    }
}

void open_stream(Ctx* c, uint64_t g, uint64_t format, int64_t cap, uint64_t event) {
    int32_t f[3] = {kFmtPcm16, 2, 48000};                                    // {format, channels, sample rate}
    if (const auto* p = guest<const int32_t>(format, sizeof f)) std::memcpy(f, p, sizeof f);
    if (!f[2]) f[2] = 48000;
    const bool ok = (f[0] == kFmtFloat || f[0] == kFmtPcm16) && f[1] > 0 && f[1] <= 16 && f[2] >= 8000 && f[2] <= 192000 && cap > 0 && cap < (1 << 24);
    NXLOG_W(kTag, "OpenOutputStream(format %d, %d channels, %d Hz, %lld frames)%s", f[0], f[1], f[2], static_cast<long long>(cap), ok ? "" : ": not a format this knows, no sound");
    if (ok) {
        auto s = std::make_shared<Guest>();
        s->is_float = f[0] == kFmtFloat;
        s->rate = static_cast<uint32_t>(f[2]);
        s->event = event;
        {
            std::lock_guard lk(streams().mu);
            const bool first = std::none_of(streams().all.begin(), streams().all.end(), [](const auto& kv) { return kv.second->out->shared(); });
            s->out = std::make_unique<OutputStream>(s->rate, static_cast<uint32_t>(f[1]), static_cast<uint32_t>(cap), first);
            streams().all[g] = s;
        }
        s->out->open();
        static std::once_flag once;
        std::call_once(once, [] { std::thread(watch).detach(); });
    }
    // The console makes the event in the storage the caller passed. The game's first wait on one that is not there would assert.
    if (event) call(c, "_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb", {event, 1 /* auto clear */, 0});
    c->x[0] = 0;
}
void open_with_event(Ctx* c) { open_stream(c, c->x[0], c->x[5], static_cast<int32_t>(c->x[6]), c->x[1]); }      // (g, event, buf, size, name, format, cap, ...)
void open_no_event(Ctx* c) { open_stream(c, c->x[0], c->x[4], static_cast<int32_t>(c->x[5]), 0); }              // (g, buf, size, name, format, cap, ...)

void close_stream(Ctx* c) {
    std::shared_ptr<Guest> s;
    {
        std::scoped_lock lk(streams().signalling, streams().mu);
        if (const auto it = streams().all.find(c->x[0]); it != streams().all.end()) {
            s = std::move(it->second);
            streams().all.erase(it);
        }
    }
    if (s && s->event) call(c, "_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE", {s->event});
    c->x[0] = 0;
}

void set_state(Ctx* c, int state) {
    if (const auto s = of(c->x[0])) s->state = state;
    c->x[0] = 0;
}
void start_stream(Ctx* c) { set_state(c, 2); }
void stop_stream(Ctx* c) { set_state(c, 1); }
void purge_stream(Ctx* c) {
    if (const auto s = of(c->x[0])) s->out->drop_queued();
    c->x[0] = 0;
}
void stream_state(Ctx* c) {
    const auto s = of(c->x[0]);
    c->x[0] = s ? static_cast<uint64_t>(s->state.load()) : 0;
}
void stream_free(Ctx* c) {
    const auto s = of(c->x[0]);
    c->x[0] = s ? s->out->free_frames() : 0;
}
void set_gain(Ctx* c) {      // (g, float gain, TimeSpan fade)
    const float gain = c->v[0].f32[0];
    const int64_t fade = std::clamp<int64_t>(static_cast<int64_t>(c->x[1]), 0, 60'000'000'000);
    if (const auto s = of(c->x[0])) {
        s->out->set_gain(gain, static_cast<uint32_t>(fade * s->rate / 1'000'000'000));
        static std::atomic<int> said{0};
        if (said++ < 4) NXLOG_I(kTag, "SetOutputStreamGain(%g in %lld ms)", static_cast<double>(gain), static_cast<long long>(fade / 1'000'000));
    }
    c->x[0] = 0;
}
void stats(Ctx* c) {         // (g, reset); the 0x18 bytes of the result go to x8, not 0 would be frames lost
    if (void* out = guest<void>(c->x[8], 0x18)) std::memset(out, 0, 0x18);
}
void write_stream(Ctx* c) {  // (g, data, frames)
    const auto s = of(c->x[0]);
    const int64_t frames = static_cast<int32_t>(c->x[2]);
    uint32_t wrote = 0;
    if (s && frames > 0) {
        const uint64_t samples = static_cast<uint64_t>(frames) * s->out->channels();
        if (s->is_float) wrote = s->out->write(guest<const float>(c->x[1], samples * 4), static_cast<uint32_t>(frames));
        else wrote = s->out->write(guest<const int16_t>(c->x[1], samples * 2), static_cast<uint32_t>(frames));
    }
    c->x[0] = wrote;
}
void default_device(Ctx* c) {   // (AudioDeviceName*)
    constexpr char kName[0x100] = "AudioVirtualOutput";
    if (void* name = guest<void>(c->x[0], sizeof kName)) std::memcpy(name, kName, sizeof kName);
    c->x[0] = 0;
}
}  // namespace

void install_output_streams() {
    const auto put = [](const char* name, HleFn fn) {
        hle_register(name, fn);
        module_override_symbol(name);
        const uint64_t at = nxmodule_find_export(name);
        if (at) fn_register(at, fn);
        else NXLOG_W(kTag, "the SDK has no %s", name);
    };
    put("_ZN2nn5audio29GetDefaultVirtualOutputDeviceEPNS0_15AudioDeviceNameE", default_device);
    put("_ZN2nn5audio16OpenOutputStreamEPNS0_16OutputStreamTypeEPNS_2os11SystemEventEPvmRKNS0_15AudioDeviceNameERKNS0_12StreamFormatEiiNS_4util10BitFlagSetILi32ENS0_16OutputStreamFlagEEE", open_with_event);
    put("_ZN2nn5audio16OpenOutputStreamEPNS0_16OutputStreamTypeEPvmRKNS0_15AudioDeviceNameERKNS0_12StreamFormatEiNS_4util10BitFlagSetILi32ENS0_16OutputStreamFlagEEE", open_no_event);
    put("_ZN2nn5audio17CloseOutputStreamEPNS0_16OutputStreamTypeE", close_stream);
    put("_ZN2nn5audio17StartOutputStreamEPNS0_16OutputStreamTypeE", start_stream);
    put("_ZN2nn5audio16StopOutputStreamEPNS0_16OutputStreamTypeE", stop_stream);
    put("_ZN2nn5audio17PurgeOutputStreamEPNS0_16OutputStreamTypeE", purge_stream);
    put("_ZN2nn5audio20GetOutputStreamStateEPKNS0_16OutputStreamTypeE", stream_state);
    put("_ZN2nn5audio29GetOutputStreamFreeFrameCountEPKNS0_16OutputStreamTypeE", stream_free);
    put("_ZN2nn5audio17WriteOutputStreamEPNS0_16OutputStreamTypeEPKvi", write_stream);
    put("_ZN2nn5audio19SetOutputStreamGainEPNS0_16OutputStreamTypeEfNS_8TimeSpanE", set_gain);
    put("_ZN2nn5audio25GetOutputStreamStatisticsEPNS0_16OutputStreamTypeEb", stats);
    NXLOG_I(kTag, "nn::audio OutputStream plays on the host");
}

}  // namespace nxrt::audio
