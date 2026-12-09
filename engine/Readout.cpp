#include "engine/Readout.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace avsync::engine {

const char* toString(PairState s) {
    switch (s) {
        case PairState::Absent: return "NO AUDIO";
        case PairState::NoTone: return "NO TONE";
        case PairState::Acquiring: return "ACQUIRING";
        case PairState::Locked: return "LOCKED";
        case PairState::Unstable: return "UNSTABLE";
        case PairState::Split: return "SPLIT";
        case PairState::NotMeasured: return "NOT MEASURED";
    }
    return "?";
}

const char* toString(SyncGrade g) {
    switch (g) {
        case SyncGrade::None: return "";
        case SyncGrade::Stage: return "stage";
        case SyncGrade::EndToEnd: return "endToEnd";
        case SyncGrade::Outside: return "outside";
    }
    return "?";
}

namespace {

std::string fmtMs(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%+.1f ms", v);
    return b;
}

std::string direction(double v) {
    if (std::fabs(v) < 0.05) return "in sync";
    return v > 0 ? "audio late" : "audio early";
}

ChannelReadout channelReadout(int ch, const MeasurementStatus& s, const std::vector<int>& measured,
                              const ReadoutConfig& cfg) {
    ChannelReadout r;
    r.channel = ch;
    auto it = std::find(measured.begin(), measured.end(), ch);
    if (it == measured.end()) return r;
    const size_t i = size_t(it - measured.begin());
    r.measured = true;
    if (i < s.peakDbfs.size()) r.peakDbfs = s.peakDbfs[i];
    r.present = r.peakDbfs >= cfg.absentBelowDbfs;
    if (i < s.channels.size()) {
        const ChannelStatus& c = s.channels[i];
        r.state = c.state;
        if (c.valueMs) r.valueMs = *c.valueMs + cfg.loopbackCorrectionMs;
        r.sdMs = c.stdMs;
        r.pattern = c.pattern;
        r.toneLevelDbfs = c.levelDbfs;
        r.polarity = c.polarity;
        r.problem = c.lastProblem;
    }
    return r;
}

PairReadout pairReadout(int p, const MeasurementStatus& s, const std::vector<int>& measured, const ReadoutConfig& cfg) {
    PairReadout r;
    r.pair = p;
    r.left = channelReadout(2 * p - 1, s, measured, cfg);
    r.right = channelReadout(2 * p, s, measured, cfg);
    const ChannelReadout& L = r.left;
    const ChannelReadout& R = r.right;
    if (!L.measured && !R.measured) {
        r.state = PairState::NotMeasured;
        r.text = "Not measured";
        return r;
    }
    if (!L.present && !R.present) {
        r.state = PairState::Absent;
        r.text = "No audio on this pair";
        return r;
    }
    const bool lLock = L.state == ChannelState::Locked && L.valueMs;
    const bool rLock = R.state == ChannelState::Locked && R.valueMs;
    if (lLock && rLock) {
        const double skew = *L.valueMs - *R.valueMs;
        r.skewMs = skew;
        if (std::fabs(skew) > cfg.splitAboveMs) {
            r.state = PairState::Split;
            r.valueMs = std::fabs(*L.valueMs) >= std::fabs(*R.valueMs) ? L.valueMs : R.valueMs;  // the worse one
            r.text = "Channels differ: L " + fmtMs(*L.valueMs) + ", R " + fmtMs(*R.valueMs);
        } else {
            r.state = PairState::Locked;
            r.valueMs = 0.5 * (*L.valueMs + *R.valueMs);
            r.text = fmtMs(*r.valueMs) + " " + direction(*r.valueMs);
        }
    } else if (lLock || rLock) {
        const ChannelReadout& one = lLock ? L : R;
        const ChannelReadout& other = lLock ? R : L;
        r.state = PairState::Locked;
        r.valueMs = one.valueMs;
        r.text = fmtMs(*r.valueMs) + " " + direction(*r.valueMs) + " (" + (lLock ? "L" : "R") + " only; " +
                 (other.present ? "no tone on " : "no audio on ") + (lLock ? "R" : "L") + ")";
    } else if (L.state == ChannelState::Unstable || R.state == ChannelState::Unstable) {
        r.state = PairState::Unstable;
        r.text = "Readings unstable";
    } else {
        // Audio is there but nothing has locked: still waiting, or no test burst at all.
        const bool noTone = (L.present && L.state == ChannelState::NoTone) || (R.present && R.state == ChannelState::NoTone);
        r.state = noTone ? PairState::NoTone : PairState::Acquiring;
        r.text = noTone ? "Audio present, no test tone" : "Acquiring";
    }
    if (r.valueMs) {
        const SyncStandard& st = cfg.standard;
        // A SPLIT pair is graded on its worse channel, not the mean of the two.
        std::vector<double> vs;
        if (r.state == PairState::Split) vs = {*L.valueMs, *R.valueMs};
        else vs = {*r.valueMs};
        r.grade = SyncGrade::Stage;
        for (double v : vs) {
            const SyncGrade g = st.stage.contains(v) ? SyncGrade::Stage
                                : st.endToEnd.contains(v) ? SyncGrade::EndToEnd
                                                          : SyncGrade::Outside;
            if (int(g) > int(r.grade)) r.grade = g;
        }
    }
    return r;
}

}  // namespace

Readout makeReadout(const MeasurementStatus& s, const std::vector<int>& measuredChannels, const ReadoutConfig& cfg,
                    const std::string& detectedFormat) {
    Readout r;
    r.state = s.state;
    if (s.periodKnown) r.periodMs = s.periodMs;
    for (int p = 1; p <= 8; ++p) {
        r.pairs.push_back(pairReadout(p, s, measuredChannels, cfg));
        const PairReadout& pr = r.pairs.back();
        if (pr.state != PairState::Absent && pr.state != PairState::NotMeasured) ++r.pairsPresent;
        if (pr.state == PairState::Locked || pr.state == PairState::Split) ++r.pairsLocked;
        for (const ChannelReadout* c : {&pr.left, &pr.right})
            if (r.pattern.empty() && !c->pattern.empty() && c->state == ChannelState::Locked) r.pattern = c->pattern;
    }

    const SyncStandard& st = cfg.standard;
    char limits[200];
    std::snprintf(limits, sizeof limits,
                  "Green = within the %s per-stage limits (%g ms early to %g ms late); amber = within its "
                  "end-to-end limits (%g ms early to %g ms late); red = outside.",
                  st.name.c_str(), st.stage.earlyMs, st.stage.lateMs, st.endToEnd.earlyMs, st.endToEnd.lateMs);
    switch (s.state) {
        case GlobalState::NoSignal:
            r.headline = "NO SIGNAL";
            r.guidance = "No SDI signal on the input. Check the cable to the card's SDI input and that the source is "
                         "playing.";
            for (auto& p : r.pairs) {
                p.valueMs.reset();
                if (p.state != PairState::NotMeasured) p.text = "";
            }
            break;
        case GlobalState::WrongFormat:
            r.headline = "WRONG FORMAT";
            r.guidance = "The input is " + (detectedFormat.empty() ? std::string("not 1080i50") : detectedFormat) +
                         ". This version measures 1080i 50 only: set the source to 1080i 50.";
            for (auto& p : r.pairs) {
                p.valueMs.reset();
                if (p.state != PairState::NotMeasured) p.text = "";
            }
            break;
        case GlobalState::NoTestPattern:
            r.headline = "NO TEST PATTERN";
            r.guidance = "Signal present, but no flash-and-beep test pattern is seen. Play the Sync-it 1080i50 clip "
                         "(or FlashBeep) from the source.";
            break;
        case GlobalState::Measuring:
            if (r.pairsPresent == 0) {
                r.headline = "NO AUDIO";
                r.guidance = "The picture test pattern is there, but no audio is embedded on any pair. Check the "
                             "embedder and audio routing.";
            } else if (r.pairsLocked == 0) {
                r.headline = "ACQUIRING";
                r.guidance = "Test pattern seen. Waiting for stable readings, which takes about 3 flashes.";
            } else {
                r.headline = "MEASURING";
                r.guidance = "Positive = audio late (behind the picture). " + std::string(limits) +
                             " Pairs shown grey carry no audio.";
            }
            break;
    }
    return r;
}

}  // namespace avsync::engine
