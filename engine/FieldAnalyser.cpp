#include "engine/FieldAnalyser.h"

#include <cstddef>

namespace avsync::engine {

void analyseFields(const uint8_t* uyvy, int rowBytes, int width, int height, hal::FieldStats stats[2]) {
    const int x0 = width / 4, x1 = 3 * width / 4;
    const int y0 = (height / 4) & ~3, y1 = 3 * height / 4;
    for (int field = 0; field < 2; ++field) {
        uint64_t sum = 0;
        uint32_t white = 0, count = 0;
        // Lines of this field are y0+field, y0+field+2, ...; take every 2nd of those.
        for (int y = y0 + field; y < y1; y += 4) {
            const uint8_t* row = uyvy + static_cast<size_t>(y) * rowBytes;
            for (int x = x0; x < x1; x += 4) {
                const uint8_t luma = row[2 * x + 1];
                sum += luma;
                white += luma >= kWhiteThreshold;
                ++count;
            }
        }
        stats[field].meanLuma = count ? float(double(sum) / count) : 0.f;
        stats[field].whiteFraction = count ? float(double(white) / count) : 0.f;
    }
}

}  // namespace avsync::engine
