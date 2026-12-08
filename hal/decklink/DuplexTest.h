// Phase 1 simultaneous playback + capture test over an SDI loopback cable.
//
// Plays 1080i50 with a machine-readable frame counter and a 1 kHz tone on all 16
// audio channels (each at a different level), captures the same signal back,
// and checks continuity, channel mapping, levels and the audio/video timestamp
// relationship. This is a hardware validation tool, not the measurement engine.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace avsync::hal::decklink {

struct DuplexTestOptions {
    int deviceIndex = 0;
    double seconds = 10.0;
    bool progress = true;  // print a status line every second to stderr
};

struct ChannelLevel {
    int channel = 0;  // 1-based
    double expectedDbfs = 0;
    double measuredDbfs = 0;
};

struct Check {
    std::string name;
    bool pass = false;
    std::string detail;
};

struct DuplexTestResult {
    std::string error;  // set if the test could not run at all
    std::string deviceName;
    double seconds = 0;

    // Output
    uint64_t framesScheduled = 0;
    uint64_t framesCompleted = 0;
    uint64_t framesLate = 0;
    uint64_t framesDropped = 0;
    uint64_t audioSamplesScheduled = 0;

    // Input: video
    uint64_t framesIn = 0;
    uint64_t framesNoSignal = 0;
    uint64_t formatChanges = 0;
    std::string detectedMode;
    double firstLockSeconds = -1;      // time from start to first decoded counter
    uint64_t framesAfterLock = 0;
    uint64_t counterDecoded = 0;
    uint64_t counterInvalid = 0;
    uint64_t counterDiscontinuities = 0;
    uint64_t fieldMismatches = 0;
    uint64_t videoTimeDiscontinuities = 0;

    // Input: audio
    uint64_t audioPackets = 0;
    uint64_t audioDiscontinuities = 0;
    uint64_t audioWrongSize = 0;
    long minPacketSamples = 0;
    long maxPacketSamples = 0;
    bool avOffsetValid = false;
    int64_t avOffsetMinSamples = 0;  // audio packet time minus video stream time, 48 kHz samples
    int64_t avOffsetMaxSamples = 0;
    std::vector<ChannelLevel> levels;

    // Approximate loop delay: output frame position at capture time minus decoded counter.
    // Sampled in software, so indicative only.
    bool loopDelayValid = false;
    int loopDelayMinFrames = 0;
    int loopDelayMaxFrames = 0;

    std::vector<Check> checks;
    bool pass = false;
};

DuplexTestResult runDuplexTest(const DuplexTestOptions& opts);

}  // namespace avsync::hal::decklink
