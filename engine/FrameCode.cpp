#include "engine/FrameCode.h"

namespace avsync::engine::framecode {
namespace {

constexpr uint8_t kBlack = 16;
constexpr uint8_t kWhite = 235;
constexpr uint8_t kThreshold = 126;  // midway between black and white

void writeLine(uint8_t* row, uint32_t word) {
    for (int b = 0; b < kBoxes; ++b) {
        bool bit = (word >> (kBoxes - 1 - b)) & 1u;
        uint8_t y = bit ? kWhite : kBlack;
        const int x0 = kX0 + b * kBoxWidth;
        for (int x = x0; x < x0 + kBoxWidth; ++x) {
            row[2 * x] = 128;  // chroma neutral
            row[2 * x + 1] = y;
        }
    }
}

}  // namespace

void encode(uint8_t* uyvy, int rowBytes, uint64_t frameIndex) {
    for (int field = 0; field < 2; ++field) {
        uint32_t index = static_cast<uint32_t>((frameIndex * 2 + field) & kDataMask);
        uint32_t word = (kSyncPattern << kDataBits) | index;
        // Field 1 is the even frame lines, field 2 the odd ones.
        for (int line = kLineTop + field; line < kLineBottom; line += 2)
            writeLine(uyvy + static_cast<size_t>(line) * rowBytes, word);
    }
}

std::optional<uint32_t> decodeField(const uint8_t* uyvy, int rowBytes, int field) {
    // Read the middle line of the strip in this field.
    int line = (kLineTop + kLineBottom) / 2;
    if ((line & 1) != field) ++line;
    const uint8_t* row = uyvy + static_cast<size_t>(line) * rowBytes;
    uint32_t word = 0;
    for (int b = 0; b < kBoxes; ++b) {
        int x = kX0 + b * kBoxWidth + kBoxWidth / 2;
        word = (word << 1) | (row[2 * x + 1] > kThreshold ? 1u : 0u);
    }
    if ((word >> kDataBits) != kSyncPattern) return std::nullopt;
    return word & kDataMask;
}

}  // namespace avsync::engine::framecode
