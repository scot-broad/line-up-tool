// DeckLink capture: 1080i50, 8-bit YUV, 16 channels of 48 kHz 32-bit audio.
//
// The capture callback does only cheap work: per-field luma statistics
// (engine/FieldAnalyser), a copy of the audio, timestamps and flags, written into a
// single-producer single-consumer lock-free ring. If the ring is full the frame is
// discarded and the next delivered frame carries dropped = true, which makes the
// engine reset rather than measure across the gap.
//
// Start-up timestamp check: on the first capture after the Desktop Video helper starts,
// the driver sometimes stamps audio packets with a random offset from the video stream
// time, and in that state the audio can also slip when the input signal is interrupted
// (see docs/loopback-baseline.md). If packet time and video time disagree on 3
// consecutive frames, next() restarts the input streams (at most 8 times per start()).
#pragma once

#include "hal/ICaptureDevice.h"

#include <memory>

namespace avsync::hal::decklink {

class DeckLinkCapture final : public ICaptureDevice {
public:
    explicit DeckLinkCapture(int deviceIndex = 0);
    ~DeckLinkCapture() override;

    bool start(std::string& error) override;
    void stop() override;
    bool next(CapturedFrame& out, int timeoutMs) override;
    bool wrongFormat() const override;
    std::string detectedFormat() const override;
    std::string name() const override;

    // How many times the input streams were restarted to clear bad audio timestamps.
    int timestampResyncs() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace avsync::hal::decklink
