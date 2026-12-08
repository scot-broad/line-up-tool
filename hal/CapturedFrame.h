// What a capture backend hands the measurement engine for each captured frame.
// No vendor types: DeckLink, DekTec and the simulator all produce this.
#pragma once

#include <array>
#include <cstdint>

namespace avsync::hal {

// Per-field picture statistics over the central region of the picture,
// computed cheaply in the capture callback (see engine/FieldAnalyser.h).
struct FieldStats {
    float meanLuma = 0;       // 8-bit code values
    float whiteFraction = 0;  // share of sampled pixels at or above the white threshold
};

struct CapturedFrame {
    static constexpr int kMaxChannels = 16;
    static constexpr int kMaxSamples = 2048;

    uint64_t sequence = 0;   // increments for every frame the backend delivers
    bool dropped = false;    // frames were lost before this one (e.g. ring buffer overflow)
    bool noInput = false;    // card reports no input signal
    bool formatOk = true;    // input is the expected format (1080i50)

    // Video. Times are on the 48 kHz sample timebase (video stream time).
    bool hasVideo = false;
    int64_t videoTime = 0;      // start of the frame
    int64_t videoDuration = 0;  // 1920 for 1080i50
    FieldStats field[2];        // [0] = field 1 (upper, even lines), [1] = field 2
    int64_t frameCode = -1;     // frame index decoded from our own frame-code strip, -1 if absent
    int64_t hwTimeNs = 0;       // backend hardware reference time of the frame (diagnostics), 0 if unknown

    // Audio: interleaved 32-bit PCM.
    bool hasAudio = false;
    // Absolute sample index of the first sample, on the video stream timebase. Backends
    // anchor this to the video frame the packet arrived with, not to the driver's audio
    // packet time, which DeckLink sometimes offsets at random (see docs/loopback-baseline.md).
    int64_t audioTime = 0;
    int64_t audioPacketTime = 0;  // the driver's own packet time, kept for diagnostics
    uint32_t audioFrames = 0;
    int channels = 0;
    std::array<int32_t, kMaxSamples * kMaxChannels> audio{};
};

}  // namespace avsync::hal
