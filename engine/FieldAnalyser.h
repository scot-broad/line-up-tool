// Per-field luma statistics, cheap enough to run inside the capture callback.
//
// Region: the central half of the picture (x 25-75%, lines 25-75%), so burnt-in
// text, counters and safe-area graphics are excluded. Within it, every 4th pixel of
// every 2nd line of each field is read. White threshold: Y >= 180 (8-bit), about
// 75% of the way from black (16) to 100% white (235), so moderate gain errors in
// the chain do not stop a white field counting as white.
#pragma once

#include "hal/CapturedFrame.h"

#include <cstdint>

namespace avsync::engine {

constexpr uint8_t kWhiteThreshold = 180;

// Fills stats[0] (field 1, even lines) and stats[1] (field 2, odd lines) from an 8-bit UYVY frame.
void analyseFields(const uint8_t* uyvy, int rowBytes, int width, int height, hal::FieldStats stats[2]);

}  // namespace avsync::engine
