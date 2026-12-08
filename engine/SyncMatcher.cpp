#include "engine/SyncMatcher.h"

#include "engine/Timebase.h"

#include <algorithm>
#include <cmath>

namespace avsync::engine {

namespace {
constexpr double kToneRetention = 15.0 * kSampleRate;  // keep tones long enough for a 10 s period
}

void SyncMatcher::setChannelCount(int n) {
    channels_ = n;
    tones_.assign(size_t(n), {});
    pending_.clear();
}

void SyncMatcher::reset() {
    pending_.clear();
    for (auto& t : tones_) t.clear();
}

void SyncMatcher::addFlash(const FlashEvent& f, double halfWindowSamples) {
    pending_.push_back({f, halfWindowSamples});
}

void SyncMatcher::addTone(int channel, const ToneEvent& e) {
    if (channel < 0 || channel >= channels_) return;
    tones_[size_t(channel)].push_back(e);
}

std::vector<MatchResult> SyncMatcher::decide(const std::vector<double>& settledBefore) {
    std::vector<MatchResult> out;
    double settled = settledBefore.empty() ? 0 : *std::min_element(settledBefore.begin(), settledBefore.end());

    while (!pending_.empty()) {
        const Pending& p = pending_.front();
        const double lo = p.flash.time - p.halfWindow, hi = p.flash.time + p.halfWindow;
        if (settled <= hi) break;  // a burst in the window may still be coming

        MatchResult r;
        r.flash = p.flash;
        for (int c = 0; c < channels_; ++c) {
            int valid = 0;
            const ToneEvent* found = nullptr;
            const ToneEvent* rejected = nullptr;
            for (const auto& t : tones_[size_t(c)]) {
                if (t.onset < lo || t.onset > hi) continue;
                if (t.valid) {
                    ++valid;
                    found = &t;
                } else if (!rejected) {
                    rejected = &t;
                }
            }
            ChannelOutcome o;
            if (valid == 1) {
                o.kind = ChannelOutcome::Kind::Reading;
                o.tone = *found;
                o.rawMs = (found->onset - p.flash.time) * 1000.0 / kSampleRate;
            } else if (valid > 1) {
                o.kind = ChannelOutcome::Kind::Ambiguous;
                o.detail = std::to_string(valid) + " bursts within half a period of the flash";
            } else {
                o.kind = ChannelOutcome::Kind::NoTone;
                o.detail = rejected ? "burst rejected: " + rejected->reason : "no burst found";
            }
            r.channels.push_back(std::move(o));
        }
        out.push_back(std::move(r));
        pending_.pop_front();
    }

    // Forget tones that no pending or future flash can use.
    const double oldestUseful =
        pending_.empty() ? settled - kToneRetention : std::min(pending_.front().flash.time - 1.0 * kSampleRate, settled - kToneRetention);
    for (auto& q : tones_)
        while (!q.empty() && q.front().onset < oldestUseful) q.pop_front();
    return out;
}

}  // namespace avsync::engine
