// Simulated capture of a FlashBeep-style signal with controllable impairments, for
// tests and CI. Produces the same CapturedFrame records as a hardware backend.
//
// Unlike the real generator, the burst can start at a fractional sample, and the
// signal can be degraded in known ways, so the engine can be checked against an
// exactly known answer.
#pragma once

#include "hal/CapturedFrame.h"

#include <cstdint>
#include <random>
#include <set>
#include <vector>

namespace avsync::hal::sim {

struct SimConfig {
    double offsetMs = 0;          // true A/V offset (fractional allowed); positive = audio late
    double periodSeconds = 2.0;
    int firstFlashFrame = 25;
    bool flashOnField2 = false;   // flash = field 2 of frame n + field 1 of frame n+1

    double levelDbfs = -18.0;
    double gainDb = 0;            // extra gain in the chain
    bool invertPolarity = false;
    double toneHz = 1000.0;
    double noiseDbfs = -400;      // white noise RMS; -400 = none
    std::vector<int> burstChannels{1, 2};
    int burstsPerFlash = 1;
    double extraBurstDelayMs = 300;  // spacing of extra bursts

    std::set<uint64_t> blendedFlashes;  // flash frames shown as 50% blends instead
    std::set<uint64_t> longFlashes;     // flash frames held for 2 frames (frozen)
    std::set<uint64_t> droppedFrames;   // frames never delivered (a discontinuity)
    std::set<uint64_t> noInputFrames;   // frames delivered as "no input"
    uint32_t seed = 1;
};

class SimCapture {
public:
    explicit SimCapture(SimConfig cfg);

    // Produces frame `index`. Returns false if that frame is configured as dropped.
    bool frame(uint64_t index, CapturedFrame& out);

    // Sample index at which the flash of frame `flashFrame` starts (field 2 if flashOnField2).
    double flashTime(uint64_t flashFrame) const;
    bool isFlashFrame(uint64_t f) const;
    const SimConfig& config() const { return cfg_; }

private:
    double sample(int64_t n, int channel);
    SimConfig cfg_;
    int periodFrames_;
    std::vector<bool> burstChannel_;
    double amp_ = 0, noiseAmp_ = 0;
    std::mt19937 rng_;
    std::normal_distribution<double> noise_{0.0, 1.0};
    uint64_t sequence_ = 0;
};

}  // namespace avsync::hal::sim
