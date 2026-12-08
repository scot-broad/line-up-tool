// Timing constants. The common timebase for all measurement is the 48 kHz sample index.
#pragma once

#include <cstdint>

namespace avsync::engine {

constexpr int kSampleRate = 48000;
constexpr int kAudioChannels = 16;
constexpr double kFullScale = 2147483647.0;  // 32-bit PCM; dBFS here is sine-peak referenced

// 1080i50 (SMPTE 274M): 25 frames/s, 1125 total lines, upper field first.
namespace hd1080i50 {
constexpr int kWidth = 1920;
constexpr int kHeight = 1080;
constexpr int kFramesPerSecond = 25;
constexpr int kSamplesPerFrame = kSampleRate / kFramesPerSecond;  // 1920
constexpr int kTotalLines = 1125;
// Field 1 is lines 1-563, field 2 lines 564-1125, so field 2 starts 563 lines in:
// 563/1125 x 40 ms = 20.018 ms, i.e. 960.85 samples. Not exactly half a frame.
constexpr int kField2StartLine = 563;
constexpr double kField2OffsetSamples = double(kSamplesPerFrame) * kField2StartLine / kTotalLines;
}  // namespace hd1080i50

// Sign convention throughout: a positive A/V offset means audio is late.

}  // namespace avsync::engine
