// Field-accurate flash detection.
//
// Each field is classed as WHITE (white fraction >= 90%), DARK (< 20% and mean luma
// within 20% of the black-to-white range above the tracked black level) or PARTIAL.
// A run of non-dark fields is a valid flash only if it is exactly 2 fields long,
// both WHITE, and preceded by a DARK field. It may start on field 1 (a whole white
// frame) or on field 2 (field 2 of one frame and field 1 of the next). The run is
// judged when the first dark field after it arrives, so the decision lags by one field.
//
// Anything else that starts after a dark field is a malformed flash: no reading is
// made, and it is reported as a warning:
//   - too long  (more than 2 fields: frozen frame, repeated frame, wrong pattern)
//   - too short (1 field)
//   - partial   (a field between 20% and 90% white: a frame blended by a converter)
//
// The black level (mean luma of dark fields) is tracked for diagnostics.
#pragma once

#include "hal/CapturedFrame.h"

#include <cstdint>
#include <vector>

namespace avsync::engine {

struct FlashEvent {
    double time = 0;     // flash start on the 48 kHz timebase (start of its first field)
    int startField = 0;  // 0 = starts on field 1, 1 = starts on field 2
};

struct FlashWarning {
    enum class Kind { TooLong, TooShort, Partial };
    Kind kind = Kind::TooLong;
    double time = 0;
    int fields = 0;
};

const char* toString(FlashWarning::Kind k);

class FlashDetector {
public:
    static constexpr float kWhiteMin = 0.90f;
    static constexpr float kDarkMax = 0.20f;
    static constexpr int kMaxRunFields = 1000;  // stop counting a stuck-white picture here

    void reset();

    // Adds both fields of a frame that starts at `frameTime` (48 kHz samples).
    void addFrame(double frameTime, const hal::FieldStats fields[2]);

    // Events found since the last call (the caller drains them).
    std::vector<FlashEvent>& flashes() { return flashes_; }
    std::vector<FlashWarning>& warnings() { return warnings_; }

    double blackLevel() const { return blackLevel_; }
    bool seenDark() const { return blackValid_; }

private:
    enum class Cls { Dark, White, Partial };
    void addField(double t, int field, const hal::FieldStats& s);
    void finishRun();

    bool havePrev_ = false;
    Cls prev_ = Cls::Dark;

    bool inRun_ = false;
    int runFields_ = 0;
    bool runAllWhite_ = true;
    bool runAfterDark_ = false;
    double runStart_ = 0;
    int runStartField_ = 0;

    double blackLevel_ = 0;
    bool blackValid_ = false;

    std::vector<FlashEvent> flashes_;
    std::vector<FlashWarning> warnings_;
};

}  // namespace avsync::engine
