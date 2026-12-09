// Operator readout: turns a MeasurementStatus into what the screen shows, per audio pair,
// with plain-language guidance. Pure function of its inputs, so it is unit-tested.
//
// Pairs are channels (2p-1, 2p), p = 1..8. A pair is
//   ABSENT      no audio at all on either channel (peak below -90 dBFS over the last
//               second): typically an embedder that does not carry this pair. Shown
//               greyed out; never waited on.
//   NO_TONE     audio present but no test burst found.
//   ACQUIRING   bursts are arriving but the reading has not locked yet.
//   LOCKED      a stable reading (see `valueMs`).
//   UNSTABLE    readings are scattered more than the lock tolerance.
//   SPLIT       both channels locked but more than 1 ms apart (the pair is not
//               carried together); both values are shown.
// `valueMs` is calibrated: raw + loopbackCorrectionMs. Positive = audio late.
#pragma once

#include "engine/Measurement.h"

#include <optional>
#include <string>
#include <vector>

namespace avsync::engine {

// A permitted range of sync error. Both values are magnitudes in ms: `earlyMs` is how far
// the sound may lead the picture, `lateMs` how far it may lag.
struct SyncLimits {
    double earlyMs = 0;
    double lateMs = 0;
    bool contains(double valueMs) const { return valueMs >= -earlyMs && valueMs <= lateMs; }
};

// Default limits: EBU R37-2007. Each stage of a chain: sound 5 ms early to 15 ms late.
// End to end, at any output intended for emission: 40 ms early to 60 ms late.
struct SyncStandard {
    std::string name = "EBU R37";
    SyncLimits stage{5, 15};
    SyncLimits endToEnd{40, 60};
};

// Where a reading falls against the standard.
enum class SyncGrade { None, Stage, EndToEnd, Outside };
const char* toString(SyncGrade g);

struct ReadoutConfig {
    double loopbackCorrectionMs = 0;  // added to every raw reading (instrument calibration)
    SyncStandard standard;
    double absentBelowDbfs = -90;
    double splitAboveMs = 1.0;
};

enum class PairState { Absent, NoTone, Acquiring, Locked, Unstable, Split, NotMeasured };
const char* toString(PairState s);

struct ChannelReadout {
    int channel = 0;
    bool measured = false;
    bool present = false;
    double peakDbfs = -400;
    ChannelState state = ChannelState::Acquiring;
    std::optional<double> valueMs;  // calibrated
    double sdMs = 0;
    std::string pattern;
    double toneLevelDbfs = 0;
    int polarity = 0;
    std::string problem;
};

struct PairReadout {
    int pair = 0;  // 1..8
    PairState state = PairState::NotMeasured;
    std::optional<double> valueMs;  // calibrated; the mean of the two when both are locked
    std::optional<double> skewMs;   // left - right, when both are locked
    SyncGrade grade = SyncGrade::None;  // None when there is no value
    std::string text;               // one line for the operator
    ChannelReadout left, right;
};

struct Readout {
    GlobalState state = GlobalState::NoSignal;
    std::string headline;  // e.g. "LOCKED", "NO SIGNAL"
    std::string guidance;  // what the operator should do or know
    std::string pattern;   // pattern detected on any channel ("" if none)
    std::optional<double> periodMs;
    std::vector<PairReadout> pairs;
    int pairsPresent = 0, pairsLocked = 0;
};

// `detectedFormat` is the input format the card reports (for the WRONG FORMAT message).
Readout makeReadout(const MeasurementStatus& s, const std::vector<int>& measuredChannels, const ReadoutConfig& cfg,
                    const std::string& detectedFormat = "");

}  // namespace avsync::engine
