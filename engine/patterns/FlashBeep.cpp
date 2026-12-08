#include "engine/patterns/FlashBeep.h"

#include "engine/FrameCode.h"
#include "engine/TextOverlay.h"
#include "engine/Timebase.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace avsync::engine {
namespace {

using namespace hd1080i50;

constexpr uint8_t kBlack = 16;
constexpr uint8_t kWhite = 235;  // 100% white, 8-bit legal range
constexpr uint8_t kTextLuma = 180;

int64_t posMod(int64_t a, int64_t m) {
    int64_t r = a % m;
    return r < 0 ? r + m : r;
}

void fill(uint8_t* uyvy, int rowBytes, uint8_t y) {
    for (int line = 0; line < kHeight; ++line) {
        uint8_t* row = uyvy + static_cast<size_t>(line) * rowBytes;
        for (int x = 0; x < kWidth; ++x) {
            row[2 * x] = 128;
            row[2 * x + 1] = y;
        }
    }
}

}  // namespace

FlashBeep::FlashBeep(FlashBeepConfig cfg) : cfg_(std::move(cfg)) {
    const double frames = cfg_.periodSeconds * kFramesPerSecond;
    periodFrames_ = static_cast<int>(std::lround(frames));
    if (std::fabs(frames - periodFrames_) > 1e-6 || periodFrames_ < kFramesPerSecond / 2 || periodFrames_ > 10 * kFramesPerSecond)
        throw std::invalid_argument("period must be a whole number of frames between 0.5 s and 10 s");
    periodSamples_ = int64_t(periodFrames_) * kSamplesPerFrame;

    // Unambiguous pairing needs the whole burst within half a period of its flash.
    const double limitMs = cfg_.periodSeconds * 500.0 - 1000.0 * kBurstSamples / kSampleRate;
    if (!(std::fabs(cfg_.offsetMs) <= limitMs)) {
        char msg[128];
        std::snprintf(msg, sizeof msg, "offset must be within +/-%.0f ms for a %.2f s period", limitMs,
                      cfg_.periodSeconds);
        throw std::invalid_argument(msg);
    }
    offsetSamples_ = std::llround(cfg_.offsetMs * kSampleRate / 1000.0);

    if (!(cfg_.levelDbfs <= 0.0 && cfg_.levelDbfs >= -60.0))
        throw std::invalid_argument("level must be between -60 and 0 dBFS");

    if (cfg_.burstChannels.empty()) throw std::invalid_argument("at least one burst channel is needed");
    isBurstChannel_.assign(kAudioChannels, false);
    for (int ch : cfg_.burstChannels) {
        if (ch < 1 || ch > kAudioChannels) throw std::invalid_argument("burst channels must be 1-16");
        isBurstChannel_[ch - 1] = true;
    }
    if (cfg_.firstFlashFrame < 0) throw std::invalid_argument("first flash frame must not be negative");

    const double amp = kFullScale * std::pow(10.0, cfg_.levelDbfs / 20.0);
    burst_.resize(kBurstSamples);
    for (int i = 0; i < kBurstSamples; ++i)
        burst_[i] = static_cast<int32_t>(std::lround(amp * envelope(i) * std::sin(2.0 * M_PI * i / kCarrierPeriod)));

    char line[128];
    std::snprintf(line, sizeof line, "AVSYNC FLASHBEEP  OFFSET %+.3f MS  PERIOD %.2f S", appliedOffsetMs(),
                  cfg_.periodSeconds);
    captionLine1_ = line;
}

double FlashBeep::appliedOffsetMs() const { return 1000.0 * double(offsetSamples_) / kSampleRate; }

double FlashBeep::envelope(int i) {
    if (i < 0 || i >= kBurstSamples) return 0.0;
    if (i <= kEdgeSamples) return 0.5 * (1.0 - std::cos(M_PI * i / kEdgeSamples));
    const int fromEnd = kBurstSamples - 1 - i;
    if (fromEnd <= kEdgeSamples) return 0.5 * (1.0 - std::cos(M_PI * fromEnd / kEdgeSamples));
    return 1.0;
}

bool FlashBeep::isFlashFrame(uint64_t frameIndex) const {
    return posMod(int64_t(frameIndex) - cfg_.firstFlashFrame, periodFrames_) == 0;
}

int64_t FlashBeep::burstStartSample(uint64_t flashFrame) const {
    return int64_t(flashFrame) * kSamplesPerFrame + offsetSamples_;
}

int FlashBeep::audioChannels() const { return kAudioChannels; }

void FlashBeep::renderVideo(uint64_t frameIndex, uint8_t* uyvy, int rowBytes) {
    fill(uyvy, rowBytes, isFlashFrame(frameIndex) ? kWhite : kBlack);
    framecode::encode(uyvy, rowBytes, frameIndex);

    const uint64_t f = frameIndex % kFramesPerSecond;
    const uint64_t totalSeconds = frameIndex / kFramesPerSecond;
    char tc[64];
    std::snprintf(tc, sizeof tc, "TC %02llu:%02llu:%02llu:%02llu  FRAME %07llu",
                  static_cast<unsigned long long>((totalSeconds / 3600) % 24),
                  static_cast<unsigned long long>((totalSeconds / 60) % 60),
                  static_cast<unsigned long long>(totalSeconds % 60), static_cast<unsigned long long>(f),
                  static_cast<unsigned long long>(frameIndex % 10000000));
    text::draw(uyvy, rowBytes, kWidth, kHeight, 192, 960, 4, captionLine1_, kTextLuma);
    text::draw(uyvy, rowBytes, kWidth, kHeight, 192, 1010, 4, tc, kTextLuma);
}

void FlashBeep::renderAudio(uint64_t firstSample, uint32_t frames, int32_t* interleaved) {
    const int64_t origin = int64_t(cfg_.firstFlashFrame) * kSamplesPerFrame + offsetSamples_;
    for (uint32_t i = 0; i < frames; ++i) {
        const int64_t rel = posMod(int64_t(firstSample + i) - origin, periodSamples_);
        const int32_t v = rel < kBurstSamples ? burst_[rel] : 0;
        int32_t* out = interleaved + size_t(i) * kAudioChannels;
        for (int c = 0; c < kAudioChannels; ++c) out[c] = isBurstChannel_[c] ? v : 0;
    }
}

}  // namespace avsync::engine
