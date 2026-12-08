// Plays a decoded test clip in a loop (1080i50).
//
// The clip is prepared once with scripts/prepare_clip.sh, which writes
//   PREFIX.uyvy : raw 8-bit 4:2:2 UYVY frames, 1920x1080, interleaved fields
//   PREFIX.s16  : interleaved signed 16-bit 48 kHz PCM, `fileChannels` channels
// Both are loaded into memory. Frame k of the output is clip frame k mod N, and output
// sample n is clip sample (n - offset) mod (N * 1920), so the clip's own A/V relationship
// is kept exactly, shifted by the intentional offset. The clip's channels are copied to
// each requested output pair (pair 1 = channels 1/2 ... pair 8 = channels 15/16).
#pragma once

#include "hal/IPlaybackDevice.h"

#include <cstdint>
#include <string>
#include <vector>

namespace avsync::engine {

struct ClipConfig {
    std::string prefix;            // path without the .uyvy / .s16 extension
    int fileChannels = 2;
    std::vector<int> pairs{1, 2, 3, 4, 5, 6, 7, 8};  // output pairs that carry the clip audio
    double offsetMs = 0;           // intentional audio offset; positive = audio late
};

class ClipSource final : public hal::IPlaybackSource {
public:
    // Throws std::runtime_error if the files are missing or inconsistent.
    explicit ClipSource(ClipConfig cfg);

    int frames() const { return frames_; }
    double appliedOffsetMs() const { return offsetSamples_ * 1000.0 / 48000.0; }

    void renderVideo(uint64_t frameIndex, uint8_t* uyvy, int rowBytes) override;
    void renderAudio(uint64_t firstSample, uint32_t frames, int32_t* interleaved) override;
    int audioChannels() const override { return 16; }

private:
    ClipConfig cfg_;
    int frames_ = 0;
    int64_t offsetSamples_ = 0;
    std::vector<uint8_t> video_;
    std::vector<int16_t> audio_;
};

}  // namespace avsync::engine
