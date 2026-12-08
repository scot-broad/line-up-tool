// The measurement pipeline: captured frames in, per-channel A/V offsets out.
//
//   CapturedFrame -> continuity check -> FlashDetector  -> period check ---+
//                                     -> ToneDetector x N ------------------+-> SyncMatcher -> ReadingFilter x N
//
// Continuity: each frame's video time must advance by exactly one frame and each audio
// block must start where the previous one ended. Any break, a dropped frame, loss of
// input or a format change resets detection on every channel, so no reading is ever
// made across a discontinuity.
//
// Period: the interval between valid flashes must repeat to within 2 ms before any
// flash is paired (the first flashes are then paired retrospectively). A missed flash
// (an interval of a whole number of periods) is tolerated; any other change makes the
// period unconfirmed again.
//
// Patterns: every flash is paired with bursts from any of cfg.patterns (FlashBeep and
// SyncIt by default); see engine/patterns/Patterns.h.
//
// Readings here are raw (burst onset - flash time). Calibration is applied by the caller.
#pragma once

#include "engine/FlashDetector.h"
#include "engine/ReadingFilter.h"
#include "engine/SyncMatcher.h"
#include "engine/ToneDetector.h"
#include "engine/patterns/Patterns.h"
#include "hal/CapturedFrame.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace avsync::engine {

struct MeasurementConfig {
    std::vector<int> channels{1, 2};  // 1-based
    ReadingFilterConfig filter;
    // One detector per pattern on every channel; by default every known pattern.
    std::vector<ToneDetector::Params> patterns = patterns::all();
    double defaultPeriodSeconds = 2.0;  // used for timeouts until the period is measured
    double periodToleranceMs = 2.0;
};

enum class GlobalState { NoSignal, WrongFormat, NoTestPattern, Measuring };
const char* toString(GlobalState s);

struct MeasurementStatus {
    GlobalState state = GlobalState::NoSignal;
    double timeSeconds = 0;  // audio time of the latest frame
    bool periodKnown = false;
    double periodMs = 0;
    double blackLevel = 0;
    uint64_t framesProcessed = 0, flashes = 0, malformedFlashes = 0, discontinuities = 0, droppedFrames = 0,
             resets = 0;
    std::string lastWarning;
    std::vector<ChannelStatus> channels;
    std::vector<double> noiseFloorDbfs;  // per measured channel (lowest over the patterns)
    // Per measured channel: peak level over the last 1.5 flash periods (3-15 s), whatever
    // the content. Below -90 dBFS the channel is silent (e.g. the pair is not embedded).
    std::vector<double> peakDbfs;
};

struct ReadingEvent {
    double flashTime = 0;  // samples
    int channel = 0;       // 1-based
    ChannelOutcome outcome;
};

class Measurement {
public:
    explicit Measurement(MeasurementConfig cfg = {});

    void feed(const hal::CapturedFrame& f);
    // Call when the capture device delivered nothing for a while.
    void noFrame(bool wrongFormat);
    void reset();

    MeasurementStatus status() const;
    // Per-flash outcomes since the last call.
    std::vector<ReadingEvent> takeEvents();

    const MeasurementConfig& config() const { return cfg_; }

private:
    void resetDetection();
    void handleFlash(const FlashEvent& f);
    double periodSamples() const;

    MeasurementConfig cfg_;
    FlashDetector flash_;
    std::vector<std::vector<ToneDetector>> tones_;  // [channel][pattern]
    // Per-frame peak history for the audio-presence meter. The window is 1.5 flash periods
    // (3..15 s; 5 s until the period is known), so silence between test bursts is never
    // mistaken for a missing pair.
    static constexpr int kPeakFrames = 375;  // 15 s
    std::vector<std::array<double, kPeakFrames>> peaks_;
    uint64_t peakSlot_ = 0;
    SyncMatcher matcher_;
    std::vector<ReadingFilter> filters_;

    GlobalState state_ = GlobalState::NoSignal;
    bool haveLast_ = false;
    int64_t lastVideoTime_ = 0, lastVideoDuration_ = 0, lastAudioTime_ = 0;
    uint32_t lastAudioFrames_ = 0;
    double now_ = 0;
    double resetTime_ = 0;

    std::optional<FlashEvent> lastFlash_;
    std::optional<double> lastInterval_;
    bool periodKnown_ = false;
    double period_ = 0;
    std::vector<FlashEvent> unpaired_;  // valid flashes waiting for the period to be confirmed
    std::optional<double> lastPatternEvidence_;

    MeasurementStatus counters_;
    std::vector<ReadingEvent> events_;
};

}  // namespace avsync::engine
