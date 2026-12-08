// Pairs each flash with the tone bursts on each channel.
//
// For a flash at time F, a channel's valid bursts with onset within F +/- halfWindow
// (half the flash period, at most 1 s) are counted once every burst that could fall in
// the window has been seen:
//   exactly one -> a reading, raw = onset - F
//   none        -> NO TONE (with the reason if a burst was found but rejected)
//   several     -> AMBIGUOUS
#pragma once

#include "engine/FlashDetector.h"
#include "engine/ToneDetector.h"

#include <deque>
#include <string>
#include <vector>

namespace avsync::engine {

struct ChannelOutcome {
    enum class Kind { Reading, NoTone, Ambiguous };
    Kind kind = Kind::NoTone;
    double rawMs = 0;   // for Reading: onset - flash, ms (positive = audio late)
    ToneEvent tone;     // for Reading: the burst
    std::string detail; // for NoTone / Ambiguous
};

struct MatchResult {
    FlashEvent flash;
    std::vector<ChannelOutcome> channels;  // one per measured channel, same order
};

class SyncMatcher {
public:
    explicit SyncMatcher(int channelCount = 0) { setChannelCount(channelCount); }
    void setChannelCount(int n);
    void reset();

    void addFlash(const FlashEvent& f, double halfWindowSamples);
    void addTone(int channel, const ToneEvent& e);

    // Decides every pending flash whose window is complete on all channels.
    // settledBefore[c]: no tone still to come on channel c has an onset earlier than this.
    std::vector<MatchResult> decide(const std::vector<double>& settledBefore);

private:
    struct Pending {
        FlashEvent flash;
        double halfWindow;
    };
    int channels_ = 0;
    std::deque<Pending> pending_;
    std::vector<std::deque<ToneEvent>> tones_;
};

}  // namespace avsync::engine
