#include "engine/FrameCode.h"
#include "engine/Timebase.h"
#include "engine/patterns/FlashBeep.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cmath>
#include <stdexcept>
#include <vector>

using avsync::engine::FlashBeep;
using avsync::engine::FlashBeepConfig;
using namespace avsync::engine::hd1080i50;
using Catch::Approx;

namespace {

constexpr int kCh = avsync::engine::kAudioChannels;

// Renders `count` samples of one channel (1-based) starting at `first`.
std::vector<double> channel(FlashBeep& g, uint64_t first, uint32_t count, int ch) {
    std::vector<int32_t> buf(size_t(count) * kCh);
    g.renderAudio(first, count, buf.data());
    std::vector<double> out(count);
    for (uint32_t i = 0; i < count; ++i) out[i] = buf[size_t(i) * kCh + (ch - 1)];
    return out;
}

}  // namespace

TEST_CASE("Envelope is symmetric with 50% points at 24 and 1895") {
    for (int i = 0; i < FlashBeep::kBurstSamples; ++i)
        REQUIRE(FlashBeep::envelope(i) == Approx(FlashBeep::envelope(FlashBeep::kBurstSamples - 1 - i)).margin(1e-12));
    REQUIRE(FlashBeep::envelope(0) == Approx(0.0).margin(1e-12));
    REQUIRE(FlashBeep::envelope(24) == Approx(0.5));
    REQUIRE(FlashBeep::envelope(48) == Approx(1.0));
    REQUIRE(FlashBeep::envelope(960) == Approx(1.0));
    REQUIRE(FlashBeep::envelope(1895) == Approx(0.5));
    REQUIRE(FlashBeep::envelope(1919) == Approx(0.0).margin(1e-12));
    REQUIRE(FlashBeep::envelope(-1) == 0.0);
    REQUIRE(FlashBeep::envelope(1920) == 0.0);
    // Midpoint of the 50% points is the burst centre.
    REQUIRE((24 + 1895) / 2.0 == FlashBeep::kBurstCentre);
}

TEST_CASE("Offset is applied as whole samples, positive = audio late") {
    struct Case {
        double ms;
        int64_t samples;
    };
    auto c = GENERATE(Case{0, 0}, Case{20, 960}, Case{-20, -960}, Case{0.5, 24}, Case{-100, -4800},
                      Case{0.0104, 0} /* 0.4992 samples rounds to 0 */, Case{0.0105, 1} /* 0.504 rounds to 1 */,
                      Case{40, 1920}, Case{959, 46032});
    FlashBeepConfig cfg;
    cfg.offsetMs = c.ms;
    FlashBeep g(cfg);
    REQUIRE(g.offsetSamples() == c.samples);
    REQUIRE(g.burstStartSample(25) == 25 * kSamplesPerFrame + c.samples);
}

TEST_CASE("Burst samples land exactly where burstStartSample says, for any offset") {
    auto offsetMs = GENERATE(0.0, 20.0, -20.0, 0.5, -0.5, 100.0, -100.0, 333.33, -900.0);
    FlashBeepConfig cfg;
    cfg.offsetMs = offsetMs;
    FlashBeep g(cfg);
    const double amp = avsync::engine::kFullScale * std::pow(10.0, cfg.levelDbfs / 20.0);

    // Second flash (frame 75) so negative offsets stay at positive sample indices.
    const int64_t start = g.burstStartSample(75);
    const auto x = channel(g, uint64_t(start - 100), FlashBeep::kBurstSamples + 200, 1);
    for (int i = 0; i < int(x.size()); ++i) {
        const int k = i - 100;  // burst sample index
        const double expected =
            amp * FlashBeep::envelope(k) * std::sin(2.0 * M_PI * k / FlashBeep::kCarrierPeriod);
        REQUIRE(x[i] == Approx(expected).margin(1.0));
    }
    // Nothing just before or after.
    for (int i = 0; i < 100; ++i) REQUIRE(x[i] == 0.0);
    for (int i = 100 + FlashBeep::kBurstSamples; i < int(x.size()); ++i) REQUIRE(x[i] == 0.0);
}

TEST_CASE("Burst level is -18 dBFS sine-peak referenced in its flat middle") {
    FlashBeep g(FlashBeepConfig{});
    const int64_t start = g.burstStartSample(25);
    // 480 samples (10 whole cycles) from the flat part of the burst.
    const auto x = channel(g, uint64_t(start + 480), 480, 1);
    double sumSq = 0;
    for (double v : x) sumSq += v * v;
    const double rms = std::sqrt(sumSq / x.size());
    const double dbfs = 20.0 * std::log10(rms * std::sqrt(2.0) / avsync::engine::kFullScale);
    REQUIRE(dbfs == Approx(-18.0).margin(0.001));
}

TEST_CASE("Only the selected channels carry the burst") {
    FlashBeepConfig cfg;
    cfg.burstChannels = {3, 16};
    FlashBeep g(cfg);
    const int64_t start = g.burstStartSample(25);
    std::vector<int32_t> buf(size_t(FlashBeep::kBurstSamples) * kCh);
    g.renderAudio(uint64_t(start), FlashBeep::kBurstSamples, buf.data());
    double energy[kCh] = {};
    for (int i = 0; i < FlashBeep::kBurstSamples; ++i)
        for (int c = 0; c < kCh; ++c) energy[c] += double(buf[size_t(i) * kCh + c]) * buf[size_t(i) * kCh + c];
    for (int c = 0; c < kCh; ++c) {
        if (c == 2 || c == 15)
            REQUIRE(energy[c] > 0);
        else
            REQUIRE(energy[c] == 0);
    }
}

TEST_CASE("Audio is identical however it is chunked") {
    FlashBeepConfig cfg;
    cfg.offsetMs = 13.37;
    FlashBeep g(cfg);
    const uint32_t total = 3 * 48000;
    std::vector<int32_t> whole(size_t(total) * kCh), chunked(size_t(total) * kCh);
    g.renderAudio(0, total, whole.data());
    uint32_t pos = 0;
    const uint32_t sizes[] = {1, 1919, 1920, 7, 4801, 1000};
    for (int i = 0; pos < total; ++i) {
        uint32_t n = std::min(sizes[i % 6], total - pos);
        g.renderAudio(pos, n, chunked.data() + size_t(pos) * kCh);
        pos += n;
    }
    REQUIRE(whole == chunked);
}

TEST_CASE("One burst per period, exactly one flash frame per period") {
    FlashBeepConfig cfg;
    cfg.periodSeconds = 2.0;
    FlashBeep g(cfg);
    REQUIRE(g.periodFrames() == 50);
    int flashes = 0;
    for (uint64_t f = 0; f < 500; ++f) {
        if (g.isFlashFrame(f)) {
            ++flashes;
            REQUIRE((f - 25) % 50 == 0);
        }
    }
    REQUIRE(flashes == 10);
}

TEST_CASE("Flash frames are white and others black, in the picture centre") {
    FlashBeep g(FlashBeepConfig{});
    const int rowBytes = kWidth * 2;
    std::vector<uint8_t> frame(size_t(rowBytes) * kHeight);
    for (uint64_t f : {24u, 25u, 26u, 75u}) {
        g.renderVideo(f, frame.data(), rowBytes);
        const uint8_t y = frame[size_t(kHeight / 2) * rowBytes + 2 * (kWidth / 2) + 1];
        REQUIRE(int(y) == (g.isFlashFrame(f) ? 235 : 16));
        // Both fields.
        const uint8_t y2 = frame[size_t(kHeight / 2 + 1) * rowBytes + 2 * (kWidth / 2) + 1];
        REQUIRE(y2 == y);
    }
}

TEST_CASE("Field counter strip decodes per field") {
    namespace fc = avsync::engine::framecode;
    FlashBeep g(FlashBeepConfig{});
    const int rowBytes = kWidth * 2;
    std::vector<uint8_t> frame(size_t(rowBytes) * kHeight);
    for (uint64_t f : {0ull, 1ull, 25ull, 12345ull, (1ull << 27) + 3}) {
        g.renderVideo(f, frame.data(), rowBytes);  // includes flash frames (white background)
        auto f1 = fc::decodeField(frame.data(), rowBytes, 0);
        auto f2 = fc::decodeField(frame.data(), rowBytes, 1);
        REQUIRE(f1.has_value());
        REQUIRE(f2.has_value());
        REQUIRE(*f1 == uint32_t((2 * f) & fc::kDataMask));
        REQUIRE(*f2 == uint32_t((2 * f + 1) & fc::kDataMask));
    }
}

TEST_CASE("Invalid configurations are rejected") {
    auto make = [](auto tweak) {
        FlashBeepConfig c;
        tweak(c);
        return FlashBeep(c);
    };
    REQUIRE_THROWS_AS(make([](auto& c) { c.periodSeconds = 2.01; }), std::invalid_argument);  // not whole frames
    REQUIRE_THROWS_AS(make([](auto& c) { c.periodSeconds = 0.2; }), std::invalid_argument);
    REQUIRE_THROWS_AS(make([](auto& c) { c.offsetMs = 961; }), std::invalid_argument);  // beyond half period - burst
    REQUIRE_THROWS_AS(make([](auto& c) { c.offsetMs = -961; }), std::invalid_argument);
    REQUIRE_NOTHROW(make([](auto& c) { c.offsetMs = 960; }));
    REQUIRE_THROWS_AS(make([](auto& c) { c.levelDbfs = 1; }), std::invalid_argument);
    REQUIRE_THROWS_AS(make([](auto& c) { c.burstChannels = {0}; }), std::invalid_argument);
    REQUIRE_THROWS_AS(make([](auto& c) { c.burstChannels = {17}; }), std::invalid_argument);
    REQUIRE_THROWS_AS(make([](auto& c) { c.burstChannels = {}; }), std::invalid_argument);
}
