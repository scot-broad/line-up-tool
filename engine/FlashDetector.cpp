#include "engine/FlashDetector.h"

#include "engine/Timebase.h"

namespace avsync::engine {

const char* toString(FlashWarning::Kind k) {
    switch (k) {
        case FlashWarning::Kind::TooLong: return "flash too long";
        case FlashWarning::Kind::TooShort: return "flash too short";
        case FlashWarning::Kind::Partial: return "partial (blended) flash";
    }
    return "?";
}

void FlashDetector::reset() {
    havePrev_ = false;
    inRun_ = false;
    runFields_ = 0;
    flashes_.clear();
    warnings_.clear();
    // The black level is a diagnostic; keep it across resets.
}

void FlashDetector::addFrame(double frameTime, const hal::FieldStats fields[2]) {
    addField(frameTime, 0, fields[0]);
    addField(frameTime + hd1080i50::kField2OffsetSamples, 1, fields[1]);
}

void FlashDetector::addField(double t, int field, const hal::FieldStats& s) {
    // A blend of white and black (e.g. 50%) falls below the white threshold everywhere,
    // so also treat a field as partial when its mean luma is well above the black level.
    const bool liftedAboveBlack = blackValid_ && s.meanLuma > blackLevel_ + 0.2 * (235.0 - blackLevel_);
    Cls cls = s.whiteFraction >= kWhiteMin                          ? Cls::White
              : (s.whiteFraction < kDarkMax && !liftedAboveBlack) ? Cls::Dark
                                                                    : Cls::Partial;

    if (cls == Cls::Dark) {
        // Slow-moving average of the black level.
        if (!blackValid_) {
            blackLevel_ = s.meanLuma;
            blackValid_ = true;
        } else {
            blackLevel_ += 0.02 * (s.meanLuma - blackLevel_);
        }
    }

    if (!inRun_) {
        if (cls != Cls::Dark) {
            inRun_ = true;
            runFields_ = 1;
            runAllWhite_ = cls == Cls::White;
            runAfterDark_ = havePrev_ && prev_ == Cls::Dark;
            runStart_ = t;
            runStartField_ = field;
        }
    } else if (cls == Cls::Dark) {
        finishRun();
    } else {
        if (runFields_ < kMaxRunFields) ++runFields_;
        runAllWhite_ = runAllWhite_ && cls == Cls::White;
    }
    prev_ = cls;
    havePrev_ = true;
}

void FlashDetector::finishRun() {
    inRun_ = false;
    // A run already in progress at reset or start-up cannot be judged.
    if (!runAfterDark_) return;
    if (runFields_ == 2 && runAllWhite_) {
        flashes_.push_back({runStart_, runStartField_});
        return;
    }
    FlashWarning w;
    w.time = runStart_;
    w.fields = runFields_;
    w.kind = !runAllWhite_ ? FlashWarning::Kind::Partial
             : runFields_ > 2 ? FlashWarning::Kind::TooLong
                              : FlashWarning::Kind::TooShort;
    warnings_.push_back(w);
}

}  // namespace avsync::engine
