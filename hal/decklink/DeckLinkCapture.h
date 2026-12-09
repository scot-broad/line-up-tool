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

#include <cstdint>
#include <memory>
#include <vector>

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

    // The card's Ref (genlock) input, as the driver reports it. When locked, the card's
    // SDI output is timed to it. `known` is false if the driver does not say.
    struct Reference {
        bool known = false;
        bool locked = false;
        std::string format;  // e.g. "1080i50"; empty when nothing is detected
    };
    Reference reference() const;

    // Picture preview for monitoring only. When enabled, every 5th frame the callback
    // copies a 640x360 nearest-neighbour subsample (YUV, 3 bytes per pixel) into a
    // buffer, skipping the copy if a reader holds it. It is not part of the measurement
    // and cannot change any timestamp. latestPreview() returns false if nothing is newer
    // than `sinceSeq`.
    struct Preview {
        static constexpr int kWidth = 640, kHeight = 360;
        uint64_t seq = 0;
        std::vector<uint8_t> yuv;  // kWidth * kHeight * 3, Y U V per pixel
    };
    void enablePreview(bool on);
    bool latestPreview(Preview& out, uint64_t sinceSeq) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace avsync::hal::decklink
