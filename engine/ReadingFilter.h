// Turns a channel's stream of per-flash outcomes into a displayed value and state.
//
// LOCKED    the last 3 readings agree to within 1 ms (max - min). Value shown:
//           median of the last 5 readings.
// UNSTABLE  at least 3 readings, but the last 3 do not agree. The median is still
//           available but flagged.
// ACQUIRING fewer than 3 readings since the last reset.
// NO TONE   the most recent outcomes are "no tone" or "ambiguous", and no valid reading
//           has arrived for 2.5 periods (the value is then blank).
// After 2.5 flash periods with no valid reading, the value is blanked (stale guard).
// reset() (loss of input, discontinuity, format change) clears everything.
//
// Statistics (min, max, mean, standard deviation) cover the last `window` readings.
// Drift is the slope of a least-squares line through those readings, in ms per minute.
#pragma once

#include "engine/SyncMatcher.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <string>

namespace avsync::engine {

enum class ChannelState { Acquiring, Locked, Unstable, NoTone };
const char* toString(ChannelState s);

struct ReadingFilterConfig {
    int lockCount = 3;
    double lockToleranceMs = 1.0;
    int medianCount = 5;
    int window = 30;              // readings in the statistics window
    double stalePeriods = 2.5;
    double driftLimitMsPerMin = 0.5;
    int driftMinReadings = 10;
};

struct ChannelStatus {
    int channel = 0;  // 1-based
    ChannelState state = ChannelState::Acquiring;
    std::optional<double> valueMs;  // median of recent readings; empty when blank
    std::string lastProblem;        // last no-tone / ambiguous detail
    // Statistics over the window
    int count = 0;
    double minMs = 0, maxMs = 0, meanMs = 0, stdMs = 0;
    std::optional<double> driftMsPerMin;
    bool driftExceeded = false;
    // Last burst
    std::string pattern;  // which pattern's burst gave the last reading (FlashBeep, SyncIt)
    double levelDbfs = 0, snrDb = 0, frequencyHz = 0, durationMs = 0;
    int polarity = 0;
    double confidence = 0;  // 0..1
    uint64_t readings = 0, noTones = 0, ambiguous = 0;
};

class ReadingFilter {
public:
    explicit ReadingFilter(int channel = 0, ReadingFilterConfig cfg = {}) : channel_(channel), cfg_(cfg) {}

    void reset();
    // `time` is the flash time (48 kHz samples).
    void add(double time, const ChannelOutcome& o);
    // Applies the stale guard at `now` given the current flash period (samples).
    void tick(double now, double periodSamples);

    ChannelStatus status() const;

private:
    struct Reading {
        double time;  // samples
        double ms;
    };
    int channel_;
    ReadingFilterConfig cfg_;
    std::deque<Reading> history_;  // last `window` readings
    std::optional<double> lastReadingTime_;
    bool lastWasProblem_ = false;
    bool stale_ = false;
    std::string lastProblem_;
    ToneEvent lastTone_;
    uint64_t readings_ = 0, noTones_ = 0, ambiguous_ = 0;
};

}  // namespace avsync::engine
