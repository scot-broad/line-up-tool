#include "engine/ToneDetector.h"

#include "engine/Timebase.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace avsync::engine {
namespace {

constexpr int kTaps = 193;
constexpr int kDelay = (kTaps - 1) / 2;  // 96 samples
constexpr int kDecim = 4;
constexpr double kCutoffHz = 300.0;

int64_t gcd(int64_t a, int64_t b) { return b == 0 ? a : gcd(b, a % b); }

int64_t posMod(int64_t a, int64_t m) {
    int64_t r = a % m;
    return r < 0 ? r + m : r;
}

std::vector<double> designLowPass() {
    std::vector<double> h(kTaps);
    const double fc = kCutoffHz / kSampleRate;  // normalised
    double sum = 0;
    for (int k = 0; k < kTaps; ++k) {
        const double m = k - kDelay;
        const double sinc = m == 0 ? 2.0 * fc : std::sin(2.0 * M_PI * fc * m) / (M_PI * m);
        const double w = 0.42 - 0.5 * std::cos(2.0 * M_PI * k / (kTaps - 1)) + 0.08 * std::cos(4.0 * M_PI * k / (kTaps - 1));
        h[k] = sinc * w;
        sum += h[k];
    }
    for (double& v : h) v /= sum;  // unity gain at DC
    return h;
}

double dbfs(double amplitude) { return amplitude > 0 ? 20.0 * std::log10(amplitude / kFullScale) : -400.0; }

}  // namespace

ToneDetector::ToneDetector() : ToneDetector(Params{}) {}

ToneDetector::ToneDetector(Params p) : p_(std::move(p)), taps_(designLowPass()) {
    const int64_t f = std::llround(p_.frequencyHz);
    if (f <= 0 || f >= kSampleRate / 2) throw std::invalid_argument("tone frequency out of range");
    p_.frequencyHz = double(f);
    // f whole Hz => the oscillator repeats exactly every kSampleRate / gcd(f, kSampleRate) samples.
    const int64_t period = kSampleRate / gcd(f, kSampleRate);
    omega_ = 2.0 * M_PI * double(f) / kSampleRate;
    loC_.resize(size_t(period));
    loS_.resize(size_t(period));
    for (int64_t i = 0; i < period; ++i) {
        const double ph = 2.0 * M_PI * double((f * i) % kSampleRate) / kSampleRate;
        loC_[size_t(i)] = std::cos(ph);
        loS_[size_t(i)] = std::sin(ph);
    }
}

void ToneDetector::reset() {
    started_ = false;
    filled_ = 0;
    state_ = State::Idle;
    events_.clear();
    // The noise floor estimate survives a reset: it describes the channel, not the stream.
}

double ToneDetector::noiseFloorDbfs() const { return dbfs(std::sqrt(noisePow_)); }

double ToneDetector::settledBefore() const {
    // Margin covers the filter spread and the gap between the threshold crossing and the onset.
    constexpr double kMargin = 400;
    if (state_ == State::Burst) return double(slots_[burstStartSlot_ % kSlots].t) - kMargin;
    return double(nextSample_ - kDelay) - kMargin;
}

void ToneDetector::process(int64_t firstSample, const int32_t* interleaved, uint32_t frames, int channels,
                           int channel) {
    if (!started_ || firstSample != nextSample_) {
        reset();
        started_ = true;
    }
    for (uint32_t k = 0; k < frames; ++k) {
        const int64_t n = firstSample + k;
        const double x = interleaved[size_t(k) * channels + channel];

        double& block = blockPow_[posMod(n / kDecim, kBlocks)];
        if (posMod(n, kDecim) == 0) block = 0;
        block += x * x;

        const size_t lo = size_t(posMod(n, int64_t(loC_.size())));
        const int h = int(posMod(n, kHist));
        histI_[h] = x * loC_[lo];
        histQ_[h] = -x * loS_[lo];
        ++filled_;

        if (posMod(n, kDecim) == kDecim - 1 && filled_ >= kTaps) {
            double i = 0, q = 0;
            for (int j = 0; j < kTaps; ++j) {
                const int idx = int(posMod(n - j, kHist));
                i += taps_[j] * histI_[idx];
                q += taps_[j] * histQ_[idx];
            }
            pushDecimated(n - kDelay, i, q);
        }
    }
    nextSample_ = firstSample + frames;
}

void ToneDetector::pushDecimated(int64_t t, double i, double q) {
    const double env = 2.0 * std::sqrt(i * i + q * q);
    const int64_t s = slotCount_++;
    slots_[s % kSlots] = {t, env, i, q};

    const double noiseAmp = std::sqrt(noisePow_);
    const double threshold =
        std::max(noiseAmp * std::pow(10.0, p_.minSnrDb / 20.0), kFullScale * std::pow(10.0, p_.minLevelDbfs / 20.0));
    constexpr double kAlpha = 1.0 / (0.5 * kSampleRate / kDecim);  // 0.5 s time constant
    const int64_t maxSlots = int64_t(2.0 * p_.nominalDurationMs * kSampleRate / 1000.0 / kDecim);

    switch (state_) {
        case State::Idle:
            if (env > threshold) {
                state_ = State::Burst;
                burstStartSlot_ = s;
            } else {
                noisePow_ += kAlpha * (env * env - noisePow_);
            }
            break;
        case State::Burst:
            if (env <= threshold) {
                analyseBurst(s);
                state_ = State::Idle;
            } else if (s - burstStartSlot_ > maxSlots) {
                ToneEvent e;
                e.reason = "tone too long (continuous tone?)";
                e.onset = e.midpoint = double(slots_[burstStartSlot_ % kSlots].t);
                e.levelDbfs = dbfs(env);
                events_.push_back(e);
                state_ = State::Long;
            }
            break;
        case State::Long:
            // A continuous tone: let the floor follow it so detection can recover.
            noisePow_ += kAlpha * (env * env - noisePow_);
            if (env <= threshold) state_ = State::Idle;
            break;
    }
}

void ToneDetector::analyseBurst(int64_t endSlot) {
    ToneEvent e;
    e.pattern = p_.name;
    const int64_t a = std::max<int64_t>({burstStartSlot_ - 64, slotCount_ - kSlots + 1, 0});
    const int64_t b = endSlot;
    auto slot = [&](int64_t k) -> const Slot& { return slots_[k % kSlots]; };

    double peak = 0;
    for (int64_t k = a; k <= b; ++k) peak = std::max(peak, slot(k).env);
    const double half = peak / 2;

    // Interpolated 50% crossings.
    double rise = -1, fall = -1;
    for (int64_t k = a + 1; k <= b; ++k)
        if (slot(k).env >= half && slot(k - 1).env < half) {
            const double frac = (half - slot(k - 1).env) / (slot(k).env - slot(k - 1).env);
            rise = double(slot(k - 1).t) + frac * kDecim;
            break;
        }
    for (int64_t k = b - 1; k >= a; --k)
        if (slot(k).env >= half && slot(k + 1).env < half) {
            const double frac = (slot(k).env - half) / (slot(k).env - slot(k + 1).env);
            fall = double(slot(k).t) + frac * kDecim;
            break;
        }

    e.levelDbfs = dbfs(peak);
    e.snrDb = dbfs(peak) - dbfs(std::max(std::sqrt(noisePow_), 1.0));
    if (rise < 0 || fall <= rise) {
        e.reason = "burst edges not found";
        e.onset = e.midpoint = double(slot(burstStartSlot_).t);
        events_.push_back(e);
        return;
    }
    e.midpoint = 0.5 * (rise + fall);
    e.durationSamples = fall - rise;
    e.onset = e.midpoint - p_.burstCentre;

    // Frequency from the baseband phase rotation over the plateau, and polarity.
    double dphi = 0;
    int pairs = 0;
    const Slot* prev = nullptr;
    const Slot* mid = nullptr;
    double envEnergy = 0;
    for (int64_t k = a; k <= b; ++k) {
        const Slot& sl = slot(k);
        if (double(sl.t) >= rise && double(sl.t) < fall) envEnergy += 0.5 * sl.env * sl.env * kDecim;
        if (sl.env < 0.9 * peak) {
            prev = nullptr;
            continue;
        }
        if (prev) {
            dphi += std::atan2(sl.q * prev->i - sl.i * prev->q, sl.i * prev->i + sl.q * prev->q);
            ++pairs;
        }
        prev = &sl;
        if (!mid || std::fabs(double(sl.t) - e.midpoint) < std::fabs(double(mid->t) - e.midpoint)) mid = &sl;
    }
    e.frequencyHz = pairs ? p_.frequencyHz + (dphi / pairs) * kSampleRate / (2.0 * M_PI * kDecim) : 0.0;
    if (mid) {
        const double measured = std::atan2(mid->q, mid->i);
        const double expected = -omega_ * e.onset - M_PI / 2;
        e.polarity = std::cos(measured - expected) >= 0 ? +1 : -1;
    }

    // Share of the raw power that is the in-band tone, between the 50% points.
    double rawEnergy = 0;
    for (int64_t blk = int64_t(std::ceil(rise / kDecim)); blk < int64_t(std::floor(fall / kDecim)); ++blk)
        rawEnergy += blockPow_[posMod(blk, kBlocks)];
    const int64_t fullBlocks = int64_t(std::floor(fall / kDecim)) - int64_t(std::ceil(rise / kDecim));
    const double rawScaled = fullBlocks > 0 ? rawEnergy * ((fall - rise) / (fullBlocks * double(kDecim))) : 0;
    e.inbandFraction = rawScaled > 0 ? std::min(1.0, envEnergy / rawScaled) : 0;

    // Validation.
    const double durMs = e.durationSamples * 1000.0 / kSampleRate;
    char buf[96];
    if (e.levelDbfs < p_.minLevelDbfs) {
        std::snprintf(buf, sizeof buf, "level %.1f dBFS below %.0f dBFS", e.levelDbfs, p_.minLevelDbfs);
        e.reason = buf;
    } else if (e.snrDb < p_.minSnrDb) {
        std::snprintf(buf, sizeof buf, "only %.1f dB above noise", e.snrDb);
        e.reason = buf;
    } else if (std::fabs(e.frequencyHz - p_.frequencyHz) > p_.frequencyHz * p_.frequencyTolerance) {
        std::snprintf(buf, sizeof buf, "frequency %.0f Hz, not %.0f Hz", e.frequencyHz, p_.frequencyHz);
        e.reason = buf;
    } else if (std::fabs(durMs - p_.nominalDurationMs) > p_.nominalDurationMs * p_.durationTolerance) {
        std::snprintf(buf, sizeof buf, "duration %.1f ms, not %.0f ms", durMs, p_.nominalDurationMs);
        e.reason = buf;
    } else if (e.inbandFraction < p_.minInbandFraction) {
        std::snprintf(buf, sizeof buf, "only %.0f%% of power in band", 100.0 * e.inbandFraction);
        e.reason = buf;
    } else {
        e.valid = true;
    }
    events_.push_back(e);
}

}  // namespace avsync::engine
