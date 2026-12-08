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

struct ReadoutConfig {
    double loopbackCorrectionMs = 0;  // added to every raw reading (instrument calibration)
    double toleranceMs = 20;          // within +/- this is "in tolerance" (half a frame at 25 fps)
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
    bool inTolerance = false;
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
