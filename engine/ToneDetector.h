// Tone-burst detector and timer for one audio channel.
//
// Method
//   1. Mix the audio with a 1 kHz quadrature oscillator locked to the absolute sample
//      index:  I = x cos(wn),  Q = -x sin(wn).
//   2. Low-pass I and Q with a 193-tap linear-phase FIR (Blackman-windowed sinc,
//      -6 dB at 300 Hz; >70 dB down at the 2 kHz mixing product), decimating by 4 to
//      12 kHz. The filter's 96-sample delay is compensated exactly.
//   3. Envelope = 2 sqrt(I^2 + Q^2): the burst's amplitude, in full-scale units.
//   4. A burst starts when the envelope rises above max(noise floor + 20 dB, -50 dBFS)
//      and ends when it falls back below. The noise floor is a slow average of the
//      envelope power between bursts.
//   5. Timing: the interpolated 50% crossings on the rising and falling edges; their
//      midpoint is the burst centre. onset = midpoint - burstCentre (959.5 samples for
//      a 1920-sample burst). Because the burst and the filter are both symmetric, the
//      midpoint is unaffected by gain, edge shape and filter rise time.
//
// Validation (an event that fails is reported with valid = false and a reason)
//   level >= -50 dBFS; >= 20 dB above the noise floor; frequency 1 kHz +/-3%;
//   duration between 50% points 40 ms +/-25%; >= 80% of the power in band.
//
// Polarity compares the carrier phase with that of the FlashBeep burst, which starts
// at zero phase, rising. It is only meaningful for FlashBeep-style bursts.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace avsync::engine {

struct ToneEvent {
    bool valid = false;
    std::string reason;          // why it was rejected (empty if valid)
    double onset = 0;            // burst start, absolute 48 kHz sample index (fractional)
    double midpoint = 0;         // burst centre, absolute sample index
    double durationSamples = 0;  // between the 50% points
    double levelDbfs = 0;        // sine-peak referenced
    double snrDb = 0;            // peak envelope over noise floor
    double frequencyHz = 0;
    double inbandFraction = 0;
    int polarity = 0;            // +1 normal, -1 inverted
};

class ToneDetector {
public:
    struct Params {
        double burstCentre = 959.5;
        double minLevelDbfs = -50.0;
        double minSnrDb = 20.0;
        double frequencyTolerance = 0.03;
        double nominalDurationMs = 40.0;
        double durationTolerance = 0.25;
        double minInbandFraction = 0.80;
    };

    ToneDetector();
    explicit ToneDetector(Params p);

    void reset();

    // Feeds one channel (0-based) of an interleaved block. If firstSample does not follow
    // on from the previous block, the detector resets first.
    void process(int64_t firstSample, const int32_t* interleaved, uint32_t frames, int channels, int channel);

    // Events found since the last call (the caller drains them).
    std::vector<ToneEvent>& events() { return events_; }

    // No event still to come can have an onset earlier than this sample index.
    double settledBefore() const;

    double noiseFloorDbfs() const;

private:
    void pushDecimated(int64_t t, double i, double q);
    void analyseBurst(int64_t endSlot);

    Params p_;
    std::vector<double> taps_;

    // Full-rate mixed history (circular)
    static constexpr int kHist = 256;
    double histI_[kHist]{}, histQ_[kHist]{};
    int64_t nextSample_ = 0;  // expected next absolute sample index
    bool started_ = false;
    int64_t filled_ = 0;

    // Raw power per 4-sample block, indexed by absolute block number (circular)
    static constexpr int kBlocks = 8192;
    double blockPow_[kBlocks]{};

    // Decimated slots (circular), indexed by absolute slot number
    static constexpr int kSlots = 4096;
    struct Slot {
        int64_t t = 0;  // absolute sample index this slot represents
        double env = 0, i = 0, q = 0;
    };
    Slot slots_[kSlots];
    int64_t slotCount_ = 0;  // absolute number of the next slot

    enum class State { Idle, Burst, Long };
    State state_ = State::Idle;
    int64_t burstStartSlot_ = 0;
    double noisePow_ = 0;

    std::vector<ToneEvent> events_;
};

}  // namespace avsync::engine
