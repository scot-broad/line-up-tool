// Backend-neutral capture. Frames are buffered by the backend; the measurement
// thread pulls them with next().
#pragma once

#include "hal/CapturedFrame.h"

#include <string>

namespace avsync::hal {

class ICaptureDevice {
public:
    virtual ~ICaptureDevice() = default;

    // Starts 1080i50 capture with 16 channels of 48 kHz audio.
    virtual bool start(std::string& error) = 0;
    virtual void stop() = 0;

    // Waits up to timeoutMs for the next frame. Returns false on timeout.
    virtual bool next(CapturedFrame& out, int timeoutMs) = 0;

    // True if the input carries a signal in a format other than 1080i50.
    virtual bool wrongFormat() const = 0;
    virtual std::string detectedFormat() const = 0;
    virtual std::string name() const = 0;
};

}  // namespace avsync::hal
