#include "hal/sim/SimCapture.h"

#include "engine/Timebase.h"

#include <cmath>

namespace avsync::hal::sim {

using namespace avsync::engine;
using namespace avsync::engine::hd1080i50;

namespace {

// Continuous version of the FlashBeep burst envelope (1920 samples, 1 ms raised-cosine edges).
double envelope(double t) {
    constexpr double kLen = 1919.0, kEdge = 48.0;
    if (t < 0 || t > kLen) return 0;
    if (t < kEdge) return 0.5 * (1 - std::cos(M_PI * t / kEdge));
    if (kLen - t < kEdge) return 0.5 * (1 - std::cos(M_PI * (kLen - t) / kEdge));
    return 1;
}

constexpr FieldStats kBlackField{16.f, 0.f};
constexpr FieldStats kWhiteField{235.f, 1.f};
constexpr FieldStats kBlendField{125.f, 0.f};  // 50% blend: below the white threshold everywhere

}  // namespace

SimCapture::SimCapture(SimConfig cfg)
    : cfg_(std::move(cfg)), periodFrames_(int(std::lround(cfg_.periodSeconds * kFramesPerSecond))), rng_(cfg_.seed) {
    amp_ = kFullScale * std::pow(10.0, (cfg_.levelDbfs + cfg_.gainDb) / 20.0) * (cfg_.invertPolarity ? -1 : 1);
    noiseAmp_ = cfg_.noiseDbfs > -300 ? kFullScale * std::pow(10.0, cfg_.noiseDbfs / 20.0) : 0;
    burstChannel_.assign(kAudioChannels, false);
    for (int c : cfg_.burstChannels)
        if (c >= 1 && c <= kAudioChannels) burstChannel_[c - 1] = true;
}

bool SimCapture::isFlashFrame(uint64_t f) const {
    return f >= uint64_t(cfg_.firstFlashFrame) && (f - cfg_.firstFlashFrame) % periodFrames_ == 0;
}

double SimCapture::flashTime(uint64_t flashFrame) const {
    return double(flashFrame) * kSamplesPerFrame + (cfg_.flashOnField2 ? kField2OffsetSamples : 0.0);
}

double SimCapture::sample(int64_t n, int channel) {
    double v = 0;
    if (burstChannel_[size_t(channel)]) {
        const double amp = amp_;
        const double offset = cfg_.offsetMs * kSampleRate / 1000.0;
        // Nearest flashes either side of n.
        const int64_t frame = n / kSamplesPerFrame;
        const int64_t k0 = (frame - cfg_.firstFlashFrame) / periodFrames_;
        for (int64_t k = k0 - 1; k <= k0 + 1; ++k) {
            if (k < 0) continue;
            const uint64_t ff = uint64_t(cfg_.firstFlashFrame + k * periodFrames_);
            for (int b = 0; b < cfg_.burstsPerFlash; ++b) {
                const double start = flashTime(ff) + offset + b * cfg_.extraBurstDelayMs * kSampleRate / 1000.0;
                const double t = double(n) - start;
                if (t >= 0 && t <= 1919.0)
                    v += amp * envelope(t) * std::sin(2.0 * M_PI * cfg_.toneHz * t / kSampleRate);
            }
        }
    }
    if (noiseAmp_ > 0) v += noiseAmp_ * noise_(rng_);
    if (v > kFullScale) v = kFullScale;
    if (v < -kFullScale) v = -kFullScale;
    return v;
}

bool SimCapture::frame(uint64_t index, CapturedFrame& out) {
    if (cfg_.droppedFrames.count(index)) return false;
    out = CapturedFrame{};
    out.sequence = sequence_++;
    out.noInput = cfg_.noInputFrames.count(index) > 0;
    out.hasVideo = true;
    out.videoTime = int64_t(index) * kSamplesPerFrame;
    out.videoDuration = kSamplesPerFrame;

    // Which fields are white?
    auto fieldIsFlash = [&](uint64_t f, int field) -> int {  // 0 none, 1 white, 2 blend
        auto check = [&](uint64_t flash) -> int {
            if (!isFlashFrame(flash)) return 0;
            return cfg_.blendedFlashes.count(flash) ? 2 : 1;
        };
        if (!cfg_.flashOnField2) {
            if (int r = check(f)) return r;
            if (f >= 1 && cfg_.longFlashes.count(f - 1) && isFlashFrame(f - 1)) return 1;
            return 0;
        }
        // Field-2 start: field 2 of the flash frame and field 1 of the next.
        if (field == 1) return check(f);
        return f >= 1 ? check(f - 1) : 0;
    };
    for (int field = 0; field < 2; ++field) {
        const int w = out.noInput ? 0 : fieldIsFlash(index, field);
        out.field[field] = w == 1 ? kWhiteField : w == 2 ? kBlendField : kBlackField;
    }

    out.hasAudio = true;
    out.audioTime = out.videoTime;
    out.audioPacketTime = out.audioTime;
    out.audioFrames = kSamplesPerFrame;
    out.channels = kAudioChannels;
    for (uint32_t i = 0; i < out.audioFrames; ++i)
        for (int c = 0; c < kAudioChannels; ++c)
            out.audio[size_t(i) * kAudioChannels + c] =
                out.noInput ? 0 : int32_t(std::lround(sample(out.audioTime + i, c)));
    return true;
}

}  // namespace avsync::hal::sim
