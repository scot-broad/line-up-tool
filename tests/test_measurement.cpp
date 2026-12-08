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
