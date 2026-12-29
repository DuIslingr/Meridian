// SPDX-License-Identifier: GPL-3.0-or-later
// Port of Ryujinx.Audio/Integration/IHardwareDevice.cs (Ryubing fork, MIT): the output device a DeviceSinkCommand writes PCM16 to.
#pragma once
#include "../Constants.h"
#include "../Dsp/OutputLimiter.h"
#include "../audren_common.h"

namespace nxrt::audren {

class IHardwareDevice {
  public:
    // Not in the Ryujinx interface: whether DeviceSinkCommand limits a mix that is too loud, and the gain it keeps from one frame to the next.
    bool Limit = false;
    OutputLimiter Limiter;

    virtual ~IHardwareDevice() = default;
    virtual void SetVolume(float volume) = 0;
    virtual float GetVolume() = 0;
    virtual uint32_t GetSampleRate() = 0;
    virtual uint32_t GetChannelCount() = 0;
    // Appends new PCM16 samples (interleaved, `channelCount` channels).
    virtual void AppendBuffer(Span<const int16_t> data, uint32_t channelCount) = 0;
    // Nanoseconds of audio the device holds queued, measured on the device's own clock; -1 when the device has no clock (the renderer
    // then paces itself by the host clock). Not in the Ryujinx interface: the C# devices block in AppendBuffer instead.
    virtual int64_t GetQueuedNanoseconds() { return -1; }

    // How often the device ran out of queued audio so far (0: not known).
    virtual uint64_t GetUnderrunCount() { return 0; }
    // True if the audio renderer must downmix to this device's channel count (anything but 6 channels).
    bool NeedDownmixing() {
        const uint32_t channelCount = GetChannelCount();
        NXAUDREN_ASSERT(channelCount > 0 && channelCount <= static_cast<uint32_t>(Constants::ChannelCountMax));
        return channelCount != static_cast<uint32_t>(Constants::ChannelCountMax);
    }
};

}  // namespace nxrt::audren
