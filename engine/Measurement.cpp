#include "engine/Measurement.h"

#include "engine/Timebase.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <stdexcept>

namespace avsync::engine {

const char* toString(GlobalState s) {
    switch (s) {
        case GlobalState::NoSignal: return "NO SIGNAL";
        case GlobalState::WrongFormat: return "WRONG FORMAT";
        case GlobalState::NoTestPattern: return "NO TEST PATTERN";
        case GlobalState::Measuring: return "MEASURING";
    }
    return "?";
}

Measurement::Measurement(MeasurementConfig cfg) : cfg_(std::move(cfg)) {
    if (cfg_.channels.empty()) throw std::invalid_argument("no channels to measure");
    for (int c : cfg_.channels)
        if (c < 1 || c > kAudioChannels) throw std::invalid_argument("channels must be 1-16");
    if (cfg_.patterns.empty()) throw std::invalid_argument("no patterns to detect");
    tones_.clear();
    for (size_t i = 0; i < cfg_.channels.size(); ++i) {
        tones_.emplace_back();
        for (const auto& p : cfg_.patterns) tones_.back().emplace_back(p);
    }
    peaks_.assign(cfg_.channels.size(), {});
    for (auto& w : peaks_) w.fill(0.0);
    matcher_.setChannelCount(int(cfg_.channels.size()));
    for (int c : cfg_.channels) filters_.emplace_back(c, cfg_.filter);
}

double Measurement::periodSamples() const {
    return periodKnown_ ? period_ : cfg_.defaultPeriodSeconds * kSampleRate;
}

void Measurement::reset() {
    resetDetection();
    counters_ = {};
    state_ = GlobalState::NoSignal;
}

void Measurement::resetDetection() {
    flash_.reset();
    for (auto& ch : tones_)
        for (auto& t : ch) t.reset();
    matcher_.reset();
    for (auto& f : filters_) f.reset();
    haveLast_ = false;
    lastFlash_.reset();
    lastInterval_.reset();
    periodKnown_ = false;
    unpaired_.clear();
    lastPatternEvidence_.reset();
    resetTime_ = now_;
    ++counters_.resets;
}

void Measurement::noFrame(bool wrongFormat) {
    const GlobalState s = wrongFormat ? GlobalState::WrongFormat : GlobalState::NoSignal;
    if (state_ != s) resetDetection();
    state_ = s;
}

void Measurement::feed(const hal::CapturedFrame& f) {
    ++counters_.framesProcessed;
    if (f.noInput || !f.hasVideo) {
        if (state_ != GlobalState::NoSignal) resetDetection();
        state_ = GlobalState::NoSignal;
        return;
    }
    if (!f.formatOk) {
        if (state_ != GlobalState::WrongFormat) resetDetection();
        state_ = GlobalState::WrongFormat;
        return;
    }
    if (state_ == GlobalState::NoSignal || state_ == GlobalState::WrongFormat) {
        resetDetection();
        state_ = GlobalState::Measuring;
    }

    if (f.dropped) {
        ++counters_.droppedFrames;
        resetDetection();
    }
    if (haveLast_ && (f.videoTime != lastVideoTime_ + lastVideoDuration_ ||
                      (f.hasAudio && f.audioTime != lastAudioTime_ + int64_t(lastAudioFrames_)))) {
        ++counters_.discontinuities;
        resetDetection();
    }
    haveLast_ = true;
    lastVideoTime_ = f.videoTime;
    lastVideoDuration_ = f.videoDuration;
    if (f.hasAudio) {
        lastAudioTime_ = f.audioTime;
        lastAudioFrames_ = f.audioFrames;
        now_ = double(f.audioTime + f.audioFrames);
    } else {
        now_ = double(f.videoTime + f.videoDuration);
    }

    // Video
    flash_.addFrame(double(f.videoTime), f.field);
    for (const auto& w : flash_.warnings()) {
        ++counters_.malformedFlashes;
        counters_.lastWarning = toString(w.kind);
        lastPatternEvidence_ = w.time;
    }
    flash_.warnings().clear();
    for (const auto& fl : flash_.flashes()) handleFlash(fl);
    flash_.flashes().clear();

    // Audio
    std::vector<double> settled(tones_.size(), now_);
    if (f.hasAudio) {
        for (size_t i = 0; i < tones_.size(); ++i) {
            const int ch = cfg_.channels[i] - 1;
            if (ch >= f.channels) continue;
            double settledCh = now_;
            for (auto& t : tones_[i]) {
                t.process(f.audioTime, f.audio.data(), f.audioFrames, f.channels, ch);
                for (const auto& e : t.events()) matcher_.addTone(int(i), e);
                t.events().clear();
                settledCh = std::min(settledCh, t.settledBefore());
            }
            settled[i] = settledCh;
            int32_t pk = 0;
            for (uint32_t k = 0; k < f.audioFrames; ++k) {
                const int32_t v = f.audio[size_t(k) * f.channels + ch];
                pk = std::max(pk, v == INT32_MIN ? INT32_MAX : std::abs(v));
            }
            peaks_[i][peakSlot_ % kPeakFrames] = double(pk);
        }
        ++peakSlot_;
    }

    // Pair and filter
    for (auto& r : matcher_.decide(settled)) {
        for (size_t i = 0; i < r.channels.size(); ++i) {
            filters_[i].add(r.flash.time, r.channels[i]);
            events_.push_back({r.flash.time, cfg_.channels[i], r.channels[i]});
        }
    }
    for (auto& fl : filters_) fl.tick(now_, periodSamples());

    // Is the test pattern there at all?
    const double staleAfter = cfg_.filter.stalePeriods * periodSamples();
    const double since = lastPatternEvidence_ ? now_ - *lastPatternEvidence_ : now_ - resetTime_;
    state_ = since > staleAfter ? GlobalState::NoTestPattern : GlobalState::Measuring;
}

void Measurement::handleFlash(const FlashEvent& fl) {
    ++counters_.flashes;
    lastPatternEvidence_ = fl.time;
    const double tol = cfg_.periodToleranceMs * kSampleRate / 1000.0;

    if (lastFlash_) {
        const double interval = fl.time - lastFlash_->time;
        if (periodKnown_) {
            const double k = std::round(interval / period_);
            if (k < 1 || std::fabs(interval - k * period_) > tol) {
                periodKnown_ = false;
                counters_.lastWarning = "flash period changed";
                unpaired_.clear();
            }
        }
        if (!periodKnown_) {
            if (lastInterval_ && std::fabs(interval - *lastInterval_) <= tol) {
                periodKnown_ = true;
                period_ = interval;
            }
            lastInterval_ = interval;
        }
    }
    lastFlash_ = fl;

    const double halfWindow = std::min(0.5 * periodSamples(), double(kSampleRate));
    if (periodKnown_) {
        // Pair any flashes held back while the period was being confirmed, then this one.
        for (const auto& u : unpaired_) matcher_.addFlash(u, halfWindow);
        unpaired_.clear();
        matcher_.addFlash(fl, halfWindow);
    } else {
        unpaired_.push_back(fl);
        if (unpaired_.size() > 4) unpaired_.erase(unpaired_.begin());
    }
}

MeasurementStatus Measurement::status() const {
    MeasurementStatus s = counters_;
    s.state = state_;
    s.timeSeconds = now_ / kSampleRate;
    s.periodKnown = periodKnown_;
    s.periodMs = periodKnown_ ? period_ * 1000.0 / kSampleRate : 0;
    s.blackLevel = flash_.blackLevel();
    for (const auto& f : filters_) {
        s.channels.push_back(f.status());
        if (state_ != GlobalState::Measuring) {
            s.channels.back().valueMs.reset();
            s.channels.back().state = ChannelState::Acquiring;
        }
    }
    const double frame = double(hd1080i50::kSamplesPerFrame);
    const double windowFrames = periodKnown_ ? std::clamp(1.5 * period_ / frame, 75.0, double(kPeakFrames)) : 125.0;
    const uint64_t window = uint64_t(windowFrames);
    for (size_t i = 0; i < tones_.size(); ++i) {
        double nf = 0;
        bool first = true;
        for (const auto& t : tones_[i]) {
            nf = first ? t.noiseFloorDbfs() : std::min(nf, t.noiseFloorDbfs());
            first = false;
        }
        s.noiseFloorDbfs.push_back(nf);
        double pk = 0;
        for (int k = 1; k <= int(std::min<uint64_t>(window, peakSlot_)); ++k)
            pk = std::max(pk, peaks_[i][(peakSlot_ - uint64_t(k)) % kPeakFrames]);
        s.peakDbfs.push_back(pk > 0 ? 20.0 * std::log10(pk / kFullScale) : -400.0);
    }
    return s;
}

std::vector<ReadingEvent> Measurement::takeEvents() {
    std::vector<ReadingEvent> out;
    out.swap(events_);
    return out;
}

}  // namespace avsync::engine
