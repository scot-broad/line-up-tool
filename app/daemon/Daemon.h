// avsyncd: the measurement service behind the web interface.
//
// Threads
//   capture   owns the DeckLink input and the Measurement. It is the only thread that
//             touches either, and publishes a status snapshot about every 100 ms.
//             If the card cannot be opened it retries every 2 s.
//   http      cpp-httplib's worker pool. Handlers read the latest snapshot (never the
//             live engine), so a slow or stuck client cannot delay measurement.
//   calib     the loopback calibration job, while one runs.
// The generator (the card's SDI output) is started and stopped from HTTP handlers under
// its own mutex. The picture preview is copied in the capture callback at 1/5 frame
// rate and JPEG-encoded on request; it never touches the measurement data.
#pragma once

#include "app/daemon/Config.h"
#include "engine/Measurement.h"
#include "engine/Readout.h"
#include "hal/decklink/DeckLinkCapture.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace avsync::hal::decklink {
class DeckLinkCapture;
class DeckLinkPlayback;
}  // namespace avsync::hal::decklink
namespace avsync::hal {
class IPlaybackSource;
}

namespace avsync::daemon {

class Daemon {
public:
    Daemon(Config cfg, std::string configPath);
    ~Daemon();

    // Runs until stop() (or SIGINT/SIGTERM via the caller). Returns a process exit code.
    int run();
    void stop();

private:
    struct Snapshot {
        engine::MeasurementStatus status;
        std::string detectedFormat;
        bool deviceOpen = false;
        std::string deviceError;
        std::string deviceName;
        bool ownSignal = false;  // our own FlashBeep frame code is on the input (loopback)
        int resyncs = 0;
        hal::decklink::DeckLinkCapture::Reference reference;
    };

    void captureLoop();
    nlohmann::json statusJson();
    // The latest preview as JPEG, and its frame number. False if there is no picture.
    bool previewJpeg(std::string& out, uint64_t& seq);

    // Generator. mode: "off", "flashbeep", "clip".
    // `pairs` (1-8) selects which audio pairs carry the test audio; empty = all.
    bool setGenerator(const std::string& mode, double offsetMs, std::string& error, std::vector<int> pairs = {});
    nlohmann::json generatorJson();

    bool startCalibration(std::string& error);
    void calibrationJob();

    Config cfg_;
    std::string configPath_;
    std::string driverVersion_;
    std::atomic<bool> running_{false};

    // capture thread
    std::thread captureThread_;
    std::unique_ptr<hal::decklink::DeckLinkCapture> capture_;  // capture thread only, except preview reads
    std::mutex captureMutex_;                                  // guards capture_ pointer for preview reads
    std::atomic<bool> resetRequested_{false};

    std::mutex snapMutex_;
    Snapshot snap_;

    // Reading events for the calibration job (capture thread appends while collecting).
    std::mutex eventsMutex_;
    bool collectEvents_ = false;
    std::vector<engine::ReadingEvent> collected_;

    // generator. genSwitchMutex_ serialises changes, which can be slow (loading a clip,
    // starting playback); genMutex_ guards the state and is only held briefly, so the
    // status page never waits for a change.
    std::mutex genSwitchMutex_;
    std::mutex genMutex_;
    std::unique_ptr<hal::decklink::DeckLinkPlayback> playback_;
    std::unique_ptr<hal::IPlaybackSource> source_;
    std::string genMode_ = "off";
    double genOffsetMs_ = 0;
    std::vector<int> genPairs_;
    std::string genError_;

    // calibration job
    std::mutex jobMutex_;
    std::thread jobThread_;
    bool jobRunning_ = false;
    std::string jobState_ = "idle";  // idle, running, done, failed
    std::string jobMessage_;
    double jobProgress_ = 0;

    // config (calibration may change at run time)
    std::mutex cfgMutex_;

    // preview
    std::mutex jpegMutex_;
    uint64_t jpegSeq_ = 0;
    std::string jpeg_;

    void* httpServer_ = nullptr;  // httplib::Server, kept opaque here
};

}  // namespace avsync::daemon
