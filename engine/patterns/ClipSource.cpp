#include "engine/patterns/ClipSource.h"

#include "engine/Timebase.h"

#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace avsync::engine {
namespace {

constexpr int kRowBytes = hd1080i50::kWidth * 2;
constexpr size_t kFrameBytes = size_t(kRowBytes) * hd1080i50::kHeight;

std::vector<char> readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error("cannot open " + path);
    const auto size = f.tellg();
    std::vector<char> data(static_cast<size_t>(size));
    f.seekg(0);
    if (!f.read(data.data(), size)) throw std::runtime_error("cannot read " + path);
    return data;
}

int64_t posMod(int64_t a, int64_t m) {
    int64_t r = a % m;
    return r < 0 ? r + m : r;
}

}  // namespace

ClipSource::ClipSource(ClipConfig cfg) : cfg_(std::move(cfg)) {
    if (cfg_.fileChannels < 1 || cfg_.fileChannels > 16) throw std::runtime_error("clip channels must be 1-16");
    for (int p : cfg_.pairs)
        if (p < 1 || p > 8) throw std::runtime_error("pairs must be 1-8");
    auto v = readFile(cfg_.prefix + ".uyvy");
    if (v.empty() || v.size() % kFrameBytes) throw std::runtime_error(cfg_.prefix + ".uyvy is not whole 1080 UYVY frames");
    frames_ = int(v.size() / kFrameBytes);
    video_.assign(v.begin(), v.end());
    auto a = readFile(cfg_.prefix + ".s16");
    const size_t want = size_t(frames_) * hd1080i50::kSamplesPerFrame * size_t(cfg_.fileChannels) * 2;
    if (a.size() < want)
        throw std::runtime_error(cfg_.prefix + ".s16 is shorter than the video (" + std::to_string(a.size()) + " < " +
                                 std::to_string(want) + " bytes)");
    audio_.resize(want / 2);
    std::memcpy(audio_.data(), a.data(), want);
    offsetSamples_ = std::llround(cfg_.offsetMs * kSampleRate / 1000.0);
}

void ClipSource::renderVideo(uint64_t frameIndex, uint8_t* uyvy, int rowBytes) {
    const uint8_t* src = video_.data() + size_t(frameIndex % uint64_t(frames_)) * kFrameBytes;
    for (int y = 0; y < hd1080i50::kHeight; ++y)
        std::memcpy(uyvy + size_t(y) * rowBytes, src + size_t(y) * kRowBytes, kRowBytes);
}

void ClipSource::renderAudio(uint64_t firstSample, uint32_t frames, int32_t* interleaved) {
    const int64_t total = int64_t(frames_) * hd1080i50::kSamplesPerFrame;
    std::memset(interleaved, 0, size_t(frames) * 16 * sizeof(int32_t));
    for (uint32_t k = 0; k < frames; ++k) {
        const int64_t n = posMod(int64_t(firstSample) + k - offsetSamples_, total);
        const int16_t* src = audio_.data() + size_t(n) * cfg_.fileChannels;
        int32_t* dst = interleaved + size_t(k) * 16;
        for (int p : cfg_.pairs)
            for (int c = 0; c < 2; ++c) dst[(p - 1) * 2 + c] = int32_t(src[c % cfg_.fileChannels]) << 16;
    }
}

}  // namespace avsync::engine
