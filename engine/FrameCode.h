// Machine-readable field counter strip, burnt into the top of the picture.
//
// Each field carries its own code: field index = 2 x frame index + (0 for field 1, 1 for field 2).
// The strip is 32 boxes of 48 px from x = 192, on frame lines 8-39 (16 lines per field).
// The first 4 boxes are the sync pattern 1010; the remaining 28 are the field index, MSB first.
// White box = 1, black box = 0. Works on 8-bit UYVY frames.
#pragma once

#include <cstdint>
#include <optional>

namespace avsync::engine::framecode {

constexpr int kX0 = 192;
constexpr int kBoxWidth = 48;
constexpr int kLineTop = 8;
constexpr int kLineBottom = 40;  // exclusive
constexpr int kSyncBits = 4;
constexpr uint32_t kSyncPattern = 0b1010;
constexpr int kDataBits = 28;
constexpr uint32_t kDataMask = (1u << kDataBits) - 1;
constexpr int kBoxes = kSyncBits + kDataBits;

// Writes the codes for both fields of frame `frameIndex`.
void encode(uint8_t* uyvy, int rowBytes, uint64_t frameIndex);

// Reads the code from one field (0 = field 1 / even lines, 1 = field 2 / odd lines).
// Returns the field index modulo 2^28, or nothing if the sync pattern is not found.
std::optional<uint32_t> decodeField(const uint8_t* uyvy, int rowBytes, int field);

}  // namespace avsync::engine::framecode
