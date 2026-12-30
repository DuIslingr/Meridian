// SPDX-License-Identifier: GPL-3.0-or-later
// nn::audio's OutputStream (SDK 21 and later): a game that mixes its own sound writes it straight to a device, on the console through the
// device manager service auddmg:u. src/services/audio_stream.cpp.
#pragma once
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "nxrt/audio_queue_pacing.h"
#include "nxrt/audio_sink.h"

namespace nxrt::audio {

// One stream on the host. Any thread. The device is opened again when it is gone or another one was chosen; while there is none, the frames are
// taken at the pace a device would take them.
class OutputStream {
public:
    // `shared`: on the process's sink (sink()), so its counters show this stream; others get a device handle of their own and the system mixes.
    OutputStream(uint32_t rate, uint32_t channels, uint32_t capacity, bool shared);
    ~OutputStream();
    OutputStream(const OutputStream&) = delete;
    OutputStream& operator=(const OutputStream&) = delete;

    void open();                                              // the device now, not with the first frames
    uint32_t write(const int16_t* pcm, uint32_t frames);      // frames taken; interleaved, `channels` each
    uint32_t write(const float* pcm, uint32_t frames);
    uint32_t queued_frames();
    void drop_queued();                                       // what is not played yet is not played at all
    uint32_t free_frames();                                   // capacity less what is queued; more for a while after the sound ran dry
    void set_gain(float gain, uint32_t fade_frames);          // reached after so many written frames
    uint32_t channels() const { return channels_; }
    bool shared() const { return shared_; }

private:
    AudioSink& device_locked();
    template <class T> uint32_t write_any(const T* pcm, uint32_t frames);

    const uint32_t rate_, channels_, capacity_;
    const bool shared_;
    std::mutex mu_;
    std::shared_ptr<AudioSink> own_;            // not shared: this stream's handle
    std::shared_ptr<AudioSink> open_;           // the sink that is open, or null
    std::shared_ptr<AudioSink> refused_;        // the one that would not open; asked again at try_again_
    std::chrono::steady_clock::time_point try_again_{};
    NullSink clock_;                            // stands in while no device is open
    bool clock_on_ = false;
    uint32_t device_channels_ = 2;
    float gain_ = 1.0f, gain_to_ = 1.0f, gain_step_ = 0.0f;
    AudioQueuePacing pacing_;
    std::vector<int16_t> pcm_;
};

// Puts the module's nn::audio OutputStream functions on the host (call it once the modules are loaded). For games whose sound does not go
// through audren or audout.
void install_output_streams();

}  // namespace nxrt::audio
