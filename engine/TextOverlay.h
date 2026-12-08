// Burnt-in, human-readable text using a small 5x7 bitmap font, for 8-bit UYVY frames.
// Supports digits, space, : . + - / and the capital letters used by the test patterns;
// any other character is drawn as a blank.
#pragma once

#include <cstdint>
#include <string>

namespace avsync::engine::text {

constexpr int kGlyphW = 5;
constexpr int kGlyphH = 7;

// Draws `s` with its top-left corner at (x, y). Each font pixel becomes a scale x scale block.
// Glyphs advance by 6 x scale pixels. Only the glyph's lit pixels are written.
void draw(uint8_t* uyvy, int rowBytes, int width, int height, int x, int y, int scale, const std::string& s,
          uint8_t luma);

// Width in pixels that `draw` would use for `s`.
int widthOf(const std::string& s, int scale);

}  // namespace avsync::engine::text
