// Audio-burst definitions of the test patterns the engine recognises.
//
// Every pattern here uses the same picture marker: one full white frame (both fields)
// between dark fields, repeating at a fixed period. They differ only in the audio burst,
// so each is just a ToneDetector::Params. The measurement runs one detector per pattern
// on every channel; a detector cannot see another pattern's tone, so the pattern is
// recognised automatically.
//
// The designed relationship is the same for both: the burst starts at zero phase on the
// first sample of the flash frame. The reading (burst onset - flash time) is therefore
// 0 for a perfectly timed signal.
#pragma once

#include "engine/ToneDetector.h"

#include <vector>

namespace avsync::engine::patterns {

// Our own generator (engine/patterns/FlashBeep.h): 1 kHz, 1920 samples (40 ms), 1 ms
// raised-cosine edges, centre 959.5 samples after onset.
inline ToneDetector::Params flashBeep() {
    ToneDetector::Params p;
    p.name = "FlashBeep";
    p.frequencyHz = 1000;
    p.burstCentre = 959.5;
    p.nominalDurationMs = 40.0;
    p.minInbandFraction = 0.80;
    return p;
}

// Sync-it test clips (sync-it.co.uk), as analysed in docs/patterns/syncit.md: a 720-sample
// (15 ms) burst of two equal sines at about 2720 Hz and 5440 Hz, starting at zero phase
// with no ramp, so about half the power is at the fundamental the detector tracks.
inline ToneDetector::Params syncIt() {
    ToneDetector::Params p;
    p.name = "SyncIt";
    p.frequencyHz = 2720;
    p.burstCentre = 359.5;
    p.nominalDurationMs = 15.0;
    p.minInbandFraction = 0.35;
    return p;
}

inline std::vector<ToneDetector::Params> all() { return {flashBeep(), syncIt()}; }

}  // namespace avsync::engine::patterns
