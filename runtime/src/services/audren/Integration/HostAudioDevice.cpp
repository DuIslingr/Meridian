// SPDX-License-Identifier: GPL-3.0-or-later
// Implementation of HostAudioDevice / HostAudioDeviceDriver (see HostAudioDevice.h).
#include "HostAudioDevice.h"

#include <chrono>
#include <mutex>
#include <vector>

#include "../Dsp/PcmHelper.h"
#include "nxrt/audio_sink.h"
#include "nxrt/config.h"
#include "nxrt/log.h"

namespace nxrt::audren {

namespace {

// The sink this device last opened, with the parameters it was opened with. All HostAudioDevice instances share the host sink, so the
// open state is process wide. Guarded by gSinkMutex.
std::mutex gSinkMutex;
std::shared_ptr<::nxrt::audio::AudioSink> gOpenSink;
uint32_t gOpenRate = 0;
uint32_t gOpenChannels = 0;      // what the renderer makes
uint32_t gDeviceChannels = 0;    // what the device was opened with: 2 when it refused 6
std::shared_ptr<::nxrt::audio::AudioSink> gRefused;                  // the sink that opened no device the last time ...
std::chrono::steady_clock::time_point gTryAgain;                     // ... is asked again from here on

// The console's own weights for six channels on two speakers.
void DownMixSurroundToStereo(std::vector<int16_t>& pcm, size_t frames) {
    for (size_t i = 0; i < frames; i++) {
        const int16_t* const s = &pcm[i * 6];
        const float centre = s[2] * 0.707f + s[3] * 0.251f;
        const float left = s[0] + centre + s[4] * 0.707f, right = s[1] + centre + s[5] * 0.707f;
        pcm[i * 2] = PcmHelper::Saturate(left);
        pcm[i * 2 + 1] = PcmHelper::Saturate(right);
    }
    pcm.resize(frames * 2);
}

}  // namespace

HostAudioDevice::HostAudioDevice(uint32_t sampleRate, uint32_t channelCount) : _sampleRate(sampleRate), _channelCount(channelCount) {
    NXAUDREN_ASSERT(channelCount == 2 || channelCount == 6);
    Limit = ::nxrt::config_get_bool("audio", "limiter", true);
}

void HostAudioDevice::SetVolume(float volume) { _volume = volume; }

float HostAudioDevice::GetVolume() { return _volume; }

uint32_t HostAudioDevice::GetSampleRate() { return _sampleRate; }

uint32_t HostAudioDevice::GetChannelCount() { return _channelCount; }

void HostAudioDevice::AppendBuffer(Span<const int16_t> data, uint32_t channelCount) {
    const size_t frames = channelCount ? data.Length / channelCount : 0;

    if (frames == 0) {
        return;
    }

    // Interleaved, scaled, at this device's channel count.
    std::vector<int16_t> out(frames * _channelCount, 0);

    const float volume = _volume * ::nxrt::audio::device_volume();
    const uint32_t copyChannels = channelCount < _channelCount ? channelCount : _channelCount;

    for (size_t frame = 0; frame < frames; frame++) {
        for (uint32_t c = 0; c < copyChannels; c++) {
            const int16_t sample = data[frame * channelCount + c];

            // C# PcmHelper.Saturate(sample * volume) for the scaled case; the unit volume is a copy.
            out[frame * _channelCount + c] = volume == 1.0f ? sample : PcmHelper::Saturate(static_cast<float>(sample) * volume);
        }
    }

    std::lock_guard<std::mutex> guard(gSinkMutex);

    std::shared_ptr<::nxrt::audio::AudioSink> sink = ::nxrt::audio::sink();

    if (sink != gOpenSink || _sampleRate != gOpenRate || _channelCount != gOpenChannels) {
        // A new sink object was installed with set_sink (it closes the previous one), or the stream format changed: (re)open.
        if (gOpenSink != nullptr && sink == gOpenSink) {
            gOpenSink->close();
        }

        // A buffer comes every 5 ms: a device that refuses is left alone for a while.
        const auto now = std::chrono::steady_clock::now();
        if (sink == gRefused && now < gTryAgain) {
            gOpenSink.reset();
            return;
        }
        uint32_t channels = _channelCount;
        bool open = sink->open(_sampleRate, channels);
        if (!open && channels > 2) {
            channels = 2;
            open = sink->open(_sampleRate, channels);
            if (open) NXLOG_W("AudioRenderer", "the sound device takes no %u channels: they are mixed down to 2", _channelCount);
        }
        if (!open) {
            if (sink != gRefused) NXLOG_W("AudioRenderer", "host audio sink %s failed to open (%u Hz, %u channels): tried again every 2 s", sink->name(), _sampleRate, _channelCount);
            gOpenSink.reset();
            gRefused = sink;
            gTryAgain = now + std::chrono::seconds(2);
            return;
        }

        gRefused.reset();
        gDeviceChannels = channels;
        gOpenSink = sink;
        gOpenRate = _sampleRate;
        gOpenChannels = _channelCount;
    }

    if (_channelCount == 6 && gDeviceChannels == 2) DownMixSurroundToStereo(out, frames);
    sink->write(out.data(), static_cast<uint32_t>(frames));
}

int64_t HostAudioDevice::GetQueuedNanoseconds() {
    // Under the mutex AppendBuffer holds while it opens, closes and writes the sink: the sink cannot be reopened under this call.
    std::lock_guard<std::mutex> guard(gSinkMutex);

    if (gOpenSink == nullptr || !gOpenSink->has_device_clock() || _sampleRate == 0) {
        return -1;   // nothing written yet, or a sink without a clock (the renderer paces itself by the host clock)
    }

    return static_cast<int64_t>(gOpenSink->queued_frames()) * 1000000000ll / static_cast<int64_t>(_sampleRate);
}

uint64_t HostAudioDevice::GetUnderrunCount() {
    std::lock_guard<std::mutex> guard(gSinkMutex);

    return gOpenSink == nullptr ? 0 : gOpenSink->stats().underruns;
}

HostAudioDeviceDriver::HostAudioDeviceDriver()
    : _configuredChannels(::nxrt::config_get_int("audio", "channels", 2) == 6 ? 6u : 2u) {}

std::unique_ptr<IHardwareDevice> HostAudioDeviceDriver::OpenHardwareDevice(uint32_t sampleRate, uint32_t channelCount) {
    return std::make_unique<HostAudioDevice>(sampleRate, channelCount);
}

bool HostAudioDeviceDriver::SupportsChannelCount(uint32_t channelCount) const { return channelCount == _configuredChannels; }

}  // namespace nxrt::audren
