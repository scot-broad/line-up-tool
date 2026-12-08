// Backend-neutral scheduled playback. The device pulls video frames and audio samples
// from an IPlaybackSource by index on a shared timebase: frame n is displayed at
// stream time n, and audio sample k at 48 kHz sample index k, so sample n x 1920
// is the first sample of frame n (1080i50). No operating-system timers are involved.
#pragma once

#include <cstdint>
#include <string>

namespace avsync::hal {

class IPlaybackSource {
public:
    virtual ~IPlaybackSource() = default;

    // Fill one 8-bit UYVY frame. Called from the device's video thread.
    virtual void renderVideo(uint64_t frameIndex, uint8_t* uyvy, int rowBytes) = 0;

    // Fill `frames` sample frames of interleaved 32-bit PCM, starting at absolute
    // sample index `firstSample`, with audioChannels() channels. Called from the
    // device's audio thread. Must depend only on the indices, so it can be called
    // with any chunking.
    virtual void renderAudio(uint64_t firstSample, uint32_t frames, int32_t* interleaved) = 0;

    virtual int audioChannels() const = 0;
};

struct PlaybackStats {
    uint64_t framesScheduled = 0;
    uint64_t framesCompleted = 0;
    uint64_t framesLate = 0;
    uint64_t framesDropped = 0;
    uint64_t audioSamplesScheduled = 0;
    // Diagnostics: the most recently completed frame and its hardware completion time
    // (backend reference clock, ns; 0 if the backend cannot say).
    int64_t lastCompletedFrame = -1;
    int64_t lastCompletedHwNs = 0;
};

class IPlaybackDevice {
public:
    virtual ~IPlaybackDevice() = default;

    // Starts 1080i50 playback from `source`. Returns false and sets `error` on failure.
    // `source` must outlive playback.
    virtual bool start(IPlaybackSource& source, std::string& error) = 0;
    virtual void stop() = 0;
    virtual PlaybackStats stats() const = 0;
    virtual std::string name() const = 0;
};

}  // namespace avsync::hal
