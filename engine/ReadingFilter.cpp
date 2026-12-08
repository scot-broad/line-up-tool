#include "engine/ReadingFilter.h"

#include "engine/Timebase.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace avsync::engine {

const char* toString(ChannelState s) {
    switch (s) {
        case ChannelState::Acquiring: return "ACQUIRING";
        case ChannelState::Locked: return "LOCKED";
        case ChannelState::Unstable: return "UNSTABLE";
        case ChannelState::NoTone: return "NO TONE";
    }
    return "?";
}

void ReadingFilter::reset() {
    history_.clear();
    lastReadingTime_.reset();
    lastWasProblem_ = false;
    stale_ = false;
    lastProblem_.clear();
}

void ReadingFilter::add(double time, const ChannelOutcome& o) {
    switch (o.kind) {
        case ChannelOutcome::Kind::Reading:
            history_.push_back({time, o.rawMs});
            while (int(history_.size()) > cfg_.window) history_.pop_front();
            lastReadingTime_ = time;
            lastTone_ = o.tone;
            lastWasProblem_ = false;
            stale_ = false;
            ++readings_;
            break;
        case ChannelOutcome::Kind::NoTone:
            ++noTones_;
            lastWasProblem_ = true;
            lastProblem_ = o.detail;
            break;
        case ChannelOutcome::Kind::Ambiguous:
            ++ambiguous_;
            lastWasProblem_ = true;
            lastProblem_ = o.detail;
            break;
    }
}

void ReadingFilter::tick(double now, double periodSamples) {
    if (stale_ || !lastReadingTime_) return;
    if (now - *lastReadingTime_ > cfg_.stalePeriods * periodSamples) {
        // Blank the value; lock must be re-earned from fresh readings.
        stale_ = true;
        history_.clear();
    }
}

ChannelStatus ReadingFilter::status() const {
    ChannelStatus s;
    s.channel = channel_;
    s.readings = readings_;
    s.noTones = noTones_;
    s.ambiguous = ambiguous_;
    s.lastProblem = lastProblem_;

    const int n = int(history_.size());
    s.count = n;
    if (n == 0) {
        s.state = (lastWasProblem_ || stale_) && noTones_ + ambiguous_ > 0 ? ChannelState::NoTone : ChannelState::Acquiring;
        return s;
    }

    // Lock: the last lockCount readings agree.
    if (n >= cfg_.lockCount) {
        double lo = 1e300, hi = -1e300;
        for (int i = n - cfg_.lockCount; i < n; ++i) {
            lo = std::min(lo, history_[size_t(i)].ms);
            hi = std::max(hi, history_[size_t(i)].ms);
        }
        s.state = hi - lo <= cfg_.lockToleranceMs ? ChannelState::Locked : ChannelState::Unstable;
    } else {
        s.state = ChannelState::Acquiring;
    }

    if (s.state != ChannelState::Acquiring) {
        std::vector<double> recent;
        for (int i = std::max(0, n - cfg_.medianCount); i < n; ++i) recent.push_back(history_[size_t(i)].ms);
        std::sort(recent.begin(), recent.end());
        const size_t m = recent.size();
        s.valueMs = m % 2 ? recent[m / 2] : 0.5 * (recent[m / 2 - 1] + recent[m / 2]);
    }

    // Window statistics.
    double sum = 0;
    s.minMs = 1e300;
    s.maxMs = -1e300;
    for (const auto& r : history_) {
        sum += r.ms;
        s.minMs = std::min(s.minMs, r.ms);
        s.maxMs = std::max(s.maxMs, r.ms);
    }
    s.meanMs = sum / n;
    double var = 0;
    for (const auto& r : history_) var += (r.ms - s.meanMs) * (r.ms - s.meanMs);
    s.stdMs = n > 1 ? std::sqrt(var / (n - 1)) : 0;

    // Drift: least-squares slope, ms per minute.
    if (n >= cfg_.driftMinReadings) {
        double tMean = 0;
        for (const auto& r : history_) tMean += r.time;
        tMean /= n;
        double sxy = 0, sxx = 0;
        for (const auto& r : history_) {
            const double dt = (r.time - tMean) / (60.0 * kSampleRate);
            sxy += dt * (r.ms - s.meanMs);
            sxx += dt * dt;
        }
        if (sxx > 0) {
            s.driftMsPerMin = sxy / sxx;
            s.driftExceeded = std::fabs(*s.driftMsPerMin) > cfg_.driftLimitMsPerMin;
        }
    }

    // Last burst.
    s.pattern = lastTone_.pattern;
    s.levelDbfs = lastTone_.levelDbfs;
    s.snrDb = lastTone_.snrDb;
    s.frequencyHz = lastTone_.frequencyHz;
    s.durationMs = lastTone_.durationSamples * 1000.0 / kSampleRate;
    s.polarity = lastTone_.polarity;

    // Confidence: lock state x scatter x tone SNR, each 0..1.
    const double lockFactor = s.state == ChannelState::Locked ? 1.0 : s.state == ChannelState::Unstable ? 0.3 : 0.5;
    const double scatterFactor = n > 1 ? std::clamp(1.0 - (s.stdMs - 0.2) / 1.8, 0.0, 1.0) : 0.5;
    const double snrFactor = std::clamp((s.snrDb - 20.0) / 20.0 * 0.5 + 0.5, 0.0, 1.0);
    s.confidence = lockFactor * scatterFactor * snrFactor;
    return s;
}

}  // namespace avsync::engine
