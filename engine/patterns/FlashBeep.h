// FlashBeep test pattern generator (1080i50).
//
// Video: black, with one 100% white frame (both fields) every `periodSeconds`.
// Audio: on the selected channels, a burst of exactly 1920 samples (one frame) of
// 1 kHz at `levelDbfs`, with symmetric 1 ms raised-cosine edges, starting on the first
// sample of the flash frame plus the intentional offset. Other channels are silent.
// Every frame also carries the machine-readable field counter strip (FrameCode) and
// burnt-in text: pattern name, offset, period, and a frame timecode.
//
// Burst timing. Burst sample i (0..1919) has envelope 1 except on the edges:
//   e(i) = 0.5 (1 - cos(pi i / 48))           for i <= 48
//   e(i) = 0.5 (1 - cos(pi (1919 - i) / 48))  for i >= 1871
// so the 50% points are samples 24 and 1895 and the burst is symmetric about
// sample 959.5. A detector should therefore take onset = midpoint - 959.5.
// The carrier is sin(2 pi i / 48), so the burst starts at zero phase, rising.
//
// Every output depends only on frame or sample index; the class is immutable after
// construction and safe to call from the video and audio threads at once.
#pragma once

#include "hal/IPlaybackDevice.h"

#include <cstdint>
#include <string>
#include <vector>

namespace avsync::engine {

struct FlashBeepConfig {
    double offsetMs = 0;        // intentional audio offset; positive = audio late
    double periodSeconds = 2.0; // flash repeat period; must be a whole number of frames
    double levelDbfs = -18.0;   // burst level, sine-peak referenced
    std::vector<int> burstChannels{1, 2};  // 1-based
    int firstFlashFrame = 25;   // frame index of the first flash (1 s in)
};

class FlashBeep final : public hal::IPlaybackSource {
public:
    static constexpr int kBurstSamples = 1920;
    static constexpr int kEdgeSamples = 48;  // 1 ms
    static constexpr int kCarrierPeriod = 48;  // 1 kHz at 48 kHz
    static constexpr double kBurstCentre = (kBurstSamples - 1) / 2.0;  // 959.5

    // Throws std::invalid_argument if the configuration is not usable.
    explicit FlashBeep(FlashBeepConfig cfg);

    const FlashBeepConfig& config() const { return cfg_; }
    int periodFrames() const { return periodFrames_; }
    int64_t offsetSamples() const { return offsetSamples_; }  // offsetMs rounded to whole samples
    double appliedOffsetMs() const;  // offsetSamples() in ms

    bool isFlashFrame(uint64_t frameIndex) const;
    // Absolute sample index of the first burst sample belonging to the flash at `flashFrame`.
    int64_t burstStartSample(uint64_t flashFrame) const;
    // Envelope of burst sample i (0..kBurstSamples-1).
    static double envelope(int i);

    // IPlaybackSource
    void renderVideo(uint64_t frameIndex, uint8_t* uyvy, int rowBytes) override;
    void renderAudio(uint64_t firstSample, uint32_t frames, int32_t* interleaved) override;
    int audioChannels() const override;

private:
    FlashBeepConfig cfg_;
    int periodFrames_ = 0;
    int64_t periodSamples_ = 0;
    int64_t offsetSamples_ = 0;
    std::vector<bool> isBurstChannel_;
    std::vector<int32_t> burst_;  // kBurstSamples precomputed burst samples
    std::string captionLine1_;
};

}  // namespace avsync::engine
