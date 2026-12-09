// End-to-end tests of the measurement engine against the simulator and the real generator.

#include "engine/FieldAnalyser.h"
#include "engine/Measurement.h"
#include "engine/Timebase.h"
#include "engine/ToneDetector.h"
#include "engine/patterns/FlashBeep.h"
#include "hal/sim/SimCapture.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cmath>
#include <memory>
#include <random>
#include <vector>

using namespace avsync::engine;
using avsync::hal::CapturedFrame;
using avsync::hal::sim::SimCapture;
using avsync::hal::sim::SimConfig;
using Catch::Approx;

namespace {

struct Run {
    std::vector<ReadingEvent> events;
    MeasurementStatus status;

    std::vector<double> readings(int channel) const {
        std::vector<double> v;
        for (const auto& e : events)
            if (e.channel == channel && e.outcome.kind == ChannelOutcome::Kind::Reading) v.push_back(e.outcome.rawMs);
        return v;
    }
    int count(int channel, ChannelOutcome::Kind k) const {
        int n = 0;
        for (const auto& e : events) n += e.channel == channel && e.outcome.kind == k;
        return n;
    }
    const ChannelStatus& ch(int channel) const {
        for (const auto& c : status.channels)
            if (c.channel == channel) return c;
        throw std::runtime_error("channel not measured");
    }
};

Run runSim(SimCapture& sim, Measurement& m, uint64_t firstFrame, uint64_t frames) {
    Run r;
    auto f = std::make_unique<CapturedFrame>();
    for (uint64_t i = firstFrame; i < firstFrame + frames; ++i) {
        if (!sim.frame(i, *f)) continue;
        m.feed(*f);
        for (auto& e : m.takeEvents()) r.events.push_back(std::move(e));
    }
    r.status = m.status();
    return r;
}

Run runSim(const SimConfig& cfg, uint64_t frames, std::vector<int> channels = {1, 2}) {
    SimCapture sim(cfg);
    MeasurementConfig mc;
    mc.channels = std::move(channels);
    Measurement m(mc);
    return runSim(sim, m, 0, frames);
}

constexpr uint64_t k30s = 750;

}  // namespace

TEST_CASE("Known offsets are measured to within 0.5 ms, including fractional samples") {
    const double offset = GENERATE(0.0, 20.0, -20.0, 0.37, -13.13, 40.0, -40.0, 100.0, -100.0, 500.0, -900.0);
    SimConfig cfg;
    cfg.offsetMs = offset;
    auto r = runSim(cfg, k30s);
    const auto v = r.readings(1);
    REQUIRE(v.size() >= 12);
    for (double x : v) REQUIRE(x == Approx(offset).margin(0.5));
    REQUIRE(r.ch(1).state == ChannelState::Locked);
    REQUIRE(r.ch(1).valueMs.has_value());
    REQUIRE(*r.ch(1).valueMs == Approx(offset).margin(0.05));  // clean signal: far better than 0.5 ms
    REQUIRE(r.ch(1).stdMs < 0.05);
    REQUIRE(r.ch(1).polarity == 1);
    REQUIRE(r.status.state == GlobalState::Measuring);
    REQUIRE(r.status.periodMs == Approx(2000.0));
}

TEST_CASE("Flash starting on field 2 is timed from field 2") {
    SimConfig cfg;
    cfg.flashOnField2 = true;
    cfg.offsetMs = 10.0;
    auto r = runSim(cfg, k30s);
    REQUIRE(r.ch(1).state == ChannelState::Locked);
    REQUIRE(*r.ch(1).valueMs == Approx(10.0).margin(0.05));
}

TEST_CASE("Noise, gain and polarity do not move the reading") {
    SimConfig cfg;
    cfg.offsetMs = 7.5;
    SECTION("noise 40 dB below the burst") { cfg.noiseDbfs = -58; }
    SECTION("gain -20 dB") { cfg.gainDb = -20; }
    SECTION("gain +12 dB") { cfg.gainDb = 12; }
    SECTION("inverted polarity") { cfg.invertPolarity = true; }
    auto r = runSim(cfg, k30s);
    for (double x : r.readings(1)) REQUIRE(x == Approx(7.5).margin(0.5));
    REQUIRE(r.ch(1).state == ChannelState::Locked);
    REQUIRE(r.ch(1).polarity == (cfg.invertPolarity ? -1 : 1));
}

TEST_CASE("Blended flashes give no reading and are reported") {
    SimConfig cfg;
    cfg.offsetMs = 5;
    cfg.blendedFlashes = {175, 275};
    auto r = runSim(cfg, k30s);
    REQUIRE(r.status.malformedFlashes == 2);
    for (const auto& e : r.events) REQUIRE(e.flashTime != Approx(175.0 * 1920));
    for (double x : r.readings(1)) REQUIRE(x == Approx(5).margin(0.5));
    REQUIRE(r.ch(1).state == ChannelState::Locked);
}

TEST_CASE("A frozen (too long) flash gives no reading and is reported") {
    SimConfig cfg;
    cfg.longFlashes = {225};
    auto r = runSim(cfg, k30s);
    REQUIRE(r.status.malformedFlashes == 1);
    REQUIRE(r.status.lastWarning == "flash too long");
    REQUIRE(r.ch(1).state == ChannelState::Locked);
}

TEST_CASE("A dropped frame resets detection; it re-locks afterwards") {
    SimConfig cfg;
    cfg.offsetMs = -3;
    cfg.droppedFrames = {300};
    auto r = runSim(cfg, k30s);
    REQUIRE(r.status.discontinuities == 1);
    REQUIRE(r.ch(1).state == ChannelState::Locked);
    REQUIRE(*r.ch(1).valueMs == Approx(-3).margin(0.05));
    // No reading spans the gap: nothing is paired for the flash just before it.
    for (const auto& e : r.events) REQUIRE(e.flashTime != Approx(275.0 * 1920));
}

TEST_CASE("Loss of input blanks the readings, then they come back") {
    SimConfig cfg;
    for (uint64_t f = 400; f < 450; ++f) cfg.noInputFrames.insert(f);
    SimCapture sim(cfg);
    MeasurementConfig mc;
    Measurement m(mc);
    auto before = runSim(sim, m, 0, 400);
    REQUIRE(before.ch(1).state == ChannelState::Locked);
    auto during = runSim(sim, m, 400, 50);
    REQUIRE(during.status.state == GlobalState::NoSignal);
    REQUIRE_FALSE(during.ch(1).valueMs.has_value());
    auto after = runSim(sim, m, 450, 400);
    REQUIRE(after.status.state == GlobalState::Measuring);
    REQUIRE(after.ch(1).state == ChannelState::Locked);
}

TEST_CASE("Silent and wrong-frequency channels report no tone") {
    SimConfig cfg;
    cfg.burstChannels = {1};
    SECTION("silent channel") {
        auto r = runSim(cfg, k30s, {1, 3});
        REQUIRE(r.ch(1).state == ChannelState::Locked);
        REQUIRE(r.ch(3).state == ChannelState::NoTone);
        REQUIRE(r.readings(3).empty());
        REQUIRE(r.ch(3).lastProblem == "no burst found");
    }
    SECTION("1.1 kHz burst") {
        cfg.toneHz = 1100;
        auto r = runSim(cfg, k30s, {1});
        REQUIRE(r.readings(1).empty());
        REQUIRE(r.ch(1).state == ChannelState::NoTone);
        REQUIRE(r.ch(1).lastProblem.find("frequency") != std::string::npos);
    }
}

TEST_CASE("Two bursts per flash are ambiguous") {
    SimConfig cfg;
    cfg.burstsPerFlash = 2;
    auto r = runSim(cfg, k30s, {1});
    REQUIRE(r.readings(1).empty());
    REQUIRE(r.count(1, ChannelOutcome::Kind::Ambiguous) >= 10);
    REQUIRE(r.ch(1).state == ChannelState::NoTone);
}

TEST_CASE("An offset beyond half the period pairs with the nearer flash") {
    // +1500 ms with a 2 s period cannot be told apart from -500 ms: the measurement
    // range is +/- half the period, as documented.
    SimConfig cfg;
    cfg.offsetMs = 1500;
    auto r = runSim(cfg, k30s, {1});
    REQUIRE(r.ch(1).state == ChannelState::Locked);
    REQUIRE(*r.ch(1).valueMs == Approx(-500).margin(0.05));
}

TEST_CASE("Black with no bursts is NO TEST PATTERN") {
    SimConfig cfg;
    cfg.firstFlashFrame = 1000000;  // never
    cfg.burstChannels = {};
    auto r = runSim(cfg, 250, {1});
    REQUIRE(r.status.state == GlobalState::NoTestPattern);
    REQUIRE_FALSE(r.ch(1).valueMs.has_value());
}

TEST_CASE("Readings go stale and blank after 2.5 periods without a burst") {
    SimConfig withTone;
    SimConfig silent;
    silent.burstChannels = {};
    SimCapture a(withTone), b(silent);
    Measurement m;
    auto r1 = runSim(a, m, 0, 500);
    REQUIRE(r1.ch(1).valueMs.has_value());
    auto r2 = runSim(b, m, 500, 175);  // 7 s more, flashes continue, no bursts
    REQUIRE_FALSE(r2.ch(1).valueMs.has_value());
    REQUIRE(r2.ch(1).state == ChannelState::NoTone);
    REQUIRE(r2.status.state == GlobalState::Measuring);  // the flashes are still there
}

TEST_CASE("Round trip: the real FlashBeep generator, through the field analyser, measures exactly") {
    const double offset = GENERATE(0.0, 20.0, -40.0, 0.5, 100.0);
    FlashBeepConfig gc;
    gc.offsetMs = offset;
    gc.burstChannels = {1, 2};
    FlashBeep gen(gc);
    Measurement m;
    const int rowBytes = hd1080i50::kWidth * 2;
    std::vector<uint8_t> picture(size_t(rowBytes) * hd1080i50::kHeight);
    auto f = std::make_unique<CapturedFrame>();
    std::vector<double> readings;
    for (uint64_t i = 0; i < k30s; ++i) {
        *f = CapturedFrame{};
        f->hasVideo = true;
        f->videoTime = int64_t(i) * hd1080i50::kSamplesPerFrame;
        f->videoDuration = hd1080i50::kSamplesPerFrame;
        gen.renderVideo(i, picture.data(), rowBytes);
        analyseFields(picture.data(), rowBytes, hd1080i50::kWidth, hd1080i50::kHeight, f->field);
        f->hasAudio = true;
        f->audioTime = f->videoTime;
        f->audioFrames = hd1080i50::kSamplesPerFrame;
        f->channels = kAudioChannels;
        gen.renderAudio(uint64_t(f->audioTime), f->audioFrames, f->audio.data());
        m.feed(*f);
        for (const auto& e : m.takeEvents())
            if (e.channel == 1 && e.outcome.kind == ChannelOutcome::Kind::Reading) readings.push_back(e.outcome.rawMs);
    }
    REQUIRE(readings.size() >= 12);
    for (double x : readings) REQUIRE(x == Approx(gen.appliedOffsetMs()).margin(0.02));
    auto s = m.status();
    REQUIRE(s.channels[0].state == ChannelState::Locked);
    REQUIRE(s.channels[0].levelDbfs == Approx(-18.0).margin(0.1));
    REQUIRE(s.channels[0].frequencyHz == Approx(1000.0).margin(1.0));
    REQUIRE(s.channels[0].durationMs == Approx(1871.0 / 48.0).margin(0.2));
}

namespace {

// A SyncIt-structured signal as found in the real clip (docs/patterns/syncit.md): dark-grey
// picture with a full white frame every second, and a 720-sample burst of equal 2720 Hz and
// 5440 Hz sines starting at zero phase on the flash frame's first sample (plus offsetMs).
Run runSyncIt(double offsetMs, double gainDb, double noiseDbfs, uint64_t frames, uint32_t seed = 7) {
    MeasurementConfig mc;
    mc.channels = {1, 2, 3};  // ch3 is left silent (pair not embedded)
    Measurement m(mc);
    std::mt19937 rng(seed);
    std::normal_distribution<double> nd(0.0, 1.0);
    const double amp = 0.44 * kFullScale * std::pow(10.0, gainDb / 20.0);
    const double noise = kFullScale * std::pow(10.0, noiseDbfs / 20.0);
    const double offset = offsetMs * kSampleRate / 1000.0;
    Run r;
    auto f = std::make_unique<CapturedFrame>();
    for (uint64_t i = 0; i < frames; ++i) {
        *f = CapturedFrame{};
        f->hasVideo = true;
        f->videoTime = int64_t(i) * hd1080i50::kSamplesPerFrame;
        f->videoDuration = hd1080i50::kSamplesPerFrame;
        const bool flash = i >= 25 && i % 25 == 0;
        for (auto& fs : f->field) fs = flash ? avsync::hal::FieldStats{254.f, 1.f} : avsync::hal::FieldStats{30.f, 0.f};
        f->hasAudio = true;
        f->audioTime = f->videoTime;
        f->audioFrames = hd1080i50::kSamplesPerFrame;
        f->channels = kAudioChannels;
        for (uint32_t k = 0; k < f->audioFrames; ++k) {
            const int64_t n = f->audioTime + k;
            // nearest burst start: every 48000 samples from 1 s, shifted by the offset
            const double start = std::round((double(n) - offset) / kSampleRate) * kSampleRate + offset;
            const double t = double(n) - start;
            double v = 0;
            if (start >= kSampleRate && t >= 0 && t < 720)
                v = amp * (std::sin(2 * M_PI * 2720 * t / kSampleRate) + std::sin(2 * M_PI * 5440 * t / kSampleRate));
            for (int c = 0; c < 2; ++c)
                f->audio[size_t(k) * kAudioChannels + c] = int32_t(std::lround(v + (noiseDbfs > -300 ? noise * nd(rng) : 0)));
        }
        m.feed(*f);
        for (auto& e : m.takeEvents()) r.events.push_back(std::move(e));
    }
    r.status = m.status();
    return r;
}

}  // namespace

TEST_CASE("SyncIt: known offsets are measured to within 0.05 ms") {
    const double offset = GENERATE(0.0, 20.0, -20.0, 3.3, -100.0, 400.0);
    auto r = runSyncIt(offset, 0, -400, 750);
    auto v = r.readings(1);
    REQUIRE(v.size() >= 20);
    for (double x : v) REQUIRE(x == Approx(offset).margin(0.05));
    REQUIRE(r.ch(1).state == ChannelState::Locked);
    REQUIRE(r.ch(1).pattern == "SyncIt");
    REQUIRE(r.ch(1).frequencyHz == Approx(2720).margin(30));
    REQUIRE(r.ch(1).durationMs == Approx(15.0).margin(0.3));
    REQUIRE(r.ch(1).polarity == 1);
}

TEST_CASE("SyncIt: gain and noise do not move the reading") {
    auto r = runSyncIt(10.0, -20.0, -70.0, 750);
    auto v = r.readings(2);
    REQUIRE(v.size() >= 20);
    for (double x : v) REQUIRE(x == Approx(10.0).margin(0.1));
}

TEST_CASE("A silent channel reports no tone and a silent peak level") {
    auto r = runSyncIt(0.0, 0, -400, 300);
    REQUIRE(r.readings(3).empty());
    REQUIRE(r.ch(3).state == ChannelState::NoTone);
    REQUIRE(r.status.peakDbfs.size() == 3);
    REQUIRE(r.status.peakDbfs[2] < -90.0);
    REQUIRE(r.status.peakDbfs[0] > -10.0);
}

TEST_CASE("A channel with only test bursts 2 s apart is never reported silent") {
    SimConfig c;  // FlashBeep, 2 s period, bursts on channels 1 and 2
    SimCapture sim(c);
    MeasurementConfig mc;
    Measurement m(mc);
    auto f = std::make_unique<CapturedFrame>();
    for (uint64_t i = 0; i < 1000; ++i) {
        sim.frame(i, *f);
        m.feed(*f);
        if (i >= 60) {  // after the first burst
            const auto s = m.status();
            REQUIRE(s.peakDbfs[0] > -30.0);
        }
    }
}

TEST_CASE("FlashBeep readings are labelled FlashBeep") {
    SimConfig c;
    auto r = runSim(c, k30s);
    REQUIRE(r.ch(1).pattern == "FlashBeep");
}

#include "engine/Readout.h"

TEST_CASE("Readout: a stripped pair is greyed out, the others read, and nothing waits for it") {
    // SyncIt on channels 1-2 only; channels 3-16 measured but silent (pairs 2-8 not embedded).
    MeasurementConfig mc;
    for (int c = 1; c <= 16; ++c) mc.channels.push_back(c);
    Measurement m(mc);
    auto f = std::make_unique<CapturedFrame>();
    for (uint64_t i = 0; i < 400; ++i) {
        *f = CapturedFrame{};
        f->hasVideo = true;
        f->videoTime = int64_t(i) * hd1080i50::kSamplesPerFrame;
        f->videoDuration = hd1080i50::kSamplesPerFrame;
        const bool flash = i >= 25 && i % 25 == 0;
        for (auto& fs : f->field) fs = flash ? avsync::hal::FieldStats{254.f, 1.f} : avsync::hal::FieldStats{30.f, 0.f};
        f->hasAudio = true;
        f->audioTime = f->videoTime;
        f->audioFrames = hd1080i50::kSamplesPerFrame;
        f->channels = kAudioChannels;
        for (uint32_t k = 0; k < f->audioFrames; ++k) {
            const int64_t n = f->audioTime + k;
            const int64_t t = n % kSampleRate;
            double v = 0;
            if (n >= kSampleRate && t < 720)
                v = 0.44 * kFullScale * (std::sin(2 * M_PI * 2720 * t / kSampleRate) + std::sin(2 * M_PI * 5440 * t / kSampleRate));
            f->audio[size_t(k) * kAudioChannels + 0] = f->audio[size_t(k) * kAudioChannels + 1] = int32_t(std::lround(v));
        }
        m.feed(*f);
    }
    ReadoutConfig rc;
    rc.loopbackCorrectionMs = -0.5;
    auto r = makeReadout(m.status(), mc.channels, rc);
    REQUIRE(r.headline == "MEASURING");
    REQUIRE(r.pattern == "SyncIt");
    REQUIRE(r.pairs.size() == 8);
    REQUIRE(r.pairs[0].state == PairState::Locked);
    REQUIRE(*r.pairs[0].valueMs == Approx(-0.5).margin(0.05));
    REQUIRE(r.pairs[0].grade == SyncGrade::Stage);
    for (int p = 1; p < 8; ++p) REQUIRE(r.pairs[size_t(p)].state == PairState::Absent);
    REQUIRE(r.pairsPresent == 1);
    REQUIRE(r.pairsLocked == 1);
}

TEST_CASE("Readout: no signal and wrong format give guidance and no values") {
    MeasurementStatus s;
    s.state = GlobalState::WrongFormat;
    auto r = makeReadout(s, {1, 2}, {}, "1080p25");
    REQUIRE(r.headline == "WRONG FORMAT");
    REQUIRE(r.guidance.find("1080p25") != std::string::npos);
    REQUIRE_FALSE(r.pairs[0].valueMs);
    REQUIRE(r.pairs[1].state == PairState::NotMeasured);
}

TEST_CASE("Readout: readings are graded against the EBU R37 limits") {
    auto grade = [](double l, double r) {
        MeasurementStatus s;
        s.state = GlobalState::Measuring;
        s.peakDbfs = {-10, -10};
        for (int ch : {1, 2}) {
            ChannelStatus c;
            c.channel = ch;
            c.state = ChannelState::Locked;
            c.valueMs = ch == 1 ? l : r;
            s.channels.push_back(c);
        }
        return makeReadout(s, {1, 2}, {}).pairs[0].grade;
    };
    // Per stage: 5 ms early to 15 ms late. End to end: 40 ms early to 60 ms late.
    REQUIRE(grade(0, 0) == SyncGrade::Stage);
    REQUIRE(grade(-5, -5) == SyncGrade::Stage);
    REQUIRE(grade(15, 15) == SyncGrade::Stage);
    REQUIRE(grade(-6, -6) == SyncGrade::EndToEnd);
    REQUIRE(grade(16, 16) == SyncGrade::EndToEnd);
    REQUIRE(grade(-40, -40) == SyncGrade::EndToEnd);
    REQUIRE(grade(60, 60) == SyncGrade::EndToEnd);
    REQUIRE(grade(-41, -41) == SyncGrade::Outside);
    REQUIRE(grade(61, 61) == SyncGrade::Outside);
    // A split pair is graded on its worse channel: L in limits, R 70 ms late.
    REQUIRE(grade(0, 70) == SyncGrade::Outside);
    REQUIRE(grade(-30, 2) == SyncGrade::EndToEnd);
}
