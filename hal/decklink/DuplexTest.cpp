// Phase 1 duplex loopback test. See DuplexTest.h.
// Every SDK call here was checked against the DeckLink SDK 16.6 Linux headers.

#include "hal/decklink/DuplexTest.h"

#include "hal/decklink/Com.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <optional>
#include <thread>

namespace avsync::hal::decklink {
namespace {

using Clock = std::chrono::steady_clock;

// ---- Signal definition -----------------------------------------------------

constexpr BMDDisplayMode kMode = bmdModeHD1080i50;
constexpr BMDPixelFormat kPixelFormat = bmdFormat8BitYUV;  // UYVY, 2 bytes per pixel
constexpr int kWidth = 1920;
constexpr int kHeight = 1080;

constexpr int kSampleRate = 48000;
constexpr int kChannels = 16;
constexpr int kSamplesPerFrame = 1920;  // 1080i50: 25 frames/s
constexpr int kToneSamplesPerCycle = 48;  // 1 kHz at 48 kHz: exact
constexpr double kFullScale = 2147483647.0;

// Channel n (1-based) carries 1 kHz at -(17 + n) dBFS: -18 dBFS on ch 1 down to -33 dBFS on ch 16.
// dBFS here is sine-peak referenced: a full-scale sine is 0 dBFS.
double expectedDbfs(int channel) { return -(17.0 + channel); }

// Frame counter code: a row of 24 boxes, each 64 px wide, on lines 200-263 (both fields).
// The first 4 boxes are the sync pattern 1010; the next 20 are the counter, MSB first.
constexpr int kCodeX0 = 192;
constexpr int kCodeBoxW = 64;
constexpr int kCodeY0 = 200;
constexpr int kCodeY1 = 264;
constexpr int kSyncBits = 4;
constexpr uint32_t kSyncPattern = 0b1010;
constexpr int kCounterBits = 20;
constexpr uint32_t kCounterMask = (1u << kCounterBits) - 1;
constexpr int kCodeBoxes = kSyncBits + kCounterBits;
constexpr int kReadLineField1 = 232;  // even line: field 1
constexpr int kReadLineField2 = 233;  // odd line: field 2

constexpr uint8_t kBlackY = 16, kWhiteY = 235, kNeutralC = 128;

void fillBlack(uint8_t* bytes, int rowBytes) {
    for (int y = 0; y < kHeight; ++y) {
        uint8_t* row = bytes + static_cast<size_t>(y) * rowBytes;
        for (int x = 0; x < kWidth * 2; x += 2) {
            row[x] = kNeutralC;
            row[x + 1] = kBlackY;
        }
    }
}

void writeCounter(uint8_t* bytes, int rowBytes, uint32_t counter) {
    uint32_t word = (kSyncPattern << kCounterBits) | (counter & kCounterMask);
    for (int b = 0; b < kCodeBoxes; ++b) {
        bool bit = (word >> (kCodeBoxes - 1 - b)) & 1;
        uint8_t yv = bit ? kWhiteY : kBlackY;
        for (int y = kCodeY0; y < kCodeY1; ++y) {
            uint8_t* row = bytes + static_cast<size_t>(y) * rowBytes;
            for (int x = kCodeX0 + b * kCodeBoxW; x < kCodeX0 + (b + 1) * kCodeBoxW; ++x) row[2 * x + 1] = yv;
        }
    }
}

std::optional<uint32_t> readCounter(const uint8_t* bytes, int rowBytes, int line) {
    const uint8_t* row = bytes + static_cast<size_t>(line) * rowBytes;
    uint32_t word = 0;
    for (int b = 0; b < kCodeBoxes; ++b) {
        int x = kCodeX0 + b * kCodeBoxW + kCodeBoxW / 2;
        word = (word << 1) | (row[2 * x + 1] > 128 ? 1u : 0u);
    }
    if ((word >> kCounterBits) != kSyncPattern) return std::nullopt;
    return word & kCounterMask;
}

// ---- Shared state ----------------------------------------------------------

// Locking rule: `m` guards the results and input state only, and is never held while
// calling into the SDK, so driver-internal locks cannot deadlock against it.
// Video scheduling state is touched only by the video completion callback, and audio
// scheduling state only by the audio callback (each after a lock-free preroll).
struct State {
    std::mutex m;
    DuplexTestResult r;
    Clock::time_point start;
    std::atomic<bool> stopping{false};

    // output (fixed before streams start)
    IDeckLinkOutput* output = nullptr;
    BMDTimeValue frameDuration = 0;
    BMDTimeScale timeScale = 0;
    int32_t tone[kToneSamplesPerCycle][kChannels]{};

    // video scheduling: video callback thread only
    uint64_t nextFrameIndex = 0;
    // audio scheduling: audio callback thread only
    uint64_t nextSampleIndex = 0;

    // input (guarded by m)
    bool locked = false;
    std::optional<uint32_t> lastCounter;
    std::optional<BMDTimeValue> lastVideoTime, lastVideoDuration;
    std::optional<BMDTimeValue> lastAudioTime;
    long lastAudioCount = 0;
    double sumSq[kChannels]{};
    uint64_t levelSamples = 0;
    uint64_t settleFrames = 0;
};

// ---- Output callbacks ------------------------------------------------------

// Writes audio until `target` sample frames are buffered. Audio thread (or preroll) only; no lock held.
void topUpAudio(State& s, uint32_t target) {
    uint32_t buffered = 0;
    if (s.output->GetBufferedAudioSampleFrameCount(&buffered) != S_OK) return;
    static thread_local int32_t block[kSamplesPerFrame * kChannels];
    uint64_t total = 0;
    while (buffered < target && !s.stopping) {
        for (int i = 0; i < kSamplesPerFrame; ++i) {
            const int32_t* src = s.tone[(s.nextSampleIndex + i) % kToneSamplesPerCycle];
            std::copy(src, src + kChannels, block + i * kChannels);
        }
        uint32_t written = 0;
        if (s.output->ScheduleAudioSamples(block, kSamplesPerFrame, static_cast<BMDTimeValue>(s.nextSampleIndex),
                                           kSampleRate, &written) != S_OK ||
            written == 0)
            break;
        s.nextSampleIndex += written;
        total += written;
        buffered += written;
    }
    std::lock_guard<std::mutex> lock(s.m);
    s.r.audioSamplesScheduled += total;
}

class VideoOutCallback : public CallbackBase<IDeckLinkVideoOutputCallback> {
public:
    explicit VideoOutCallback(State& s) : CallbackBase(IID_IDeckLinkVideoOutputCallback), s_(s) {}

    HRESULT ScheduledFrameCompleted(IDeckLinkVideoFrame* frame, BMDOutputFrameCompletionResult result) override {
        {
            std::lock_guard<std::mutex> lock(s_.m);
            switch (result) {
                case bmdOutputFrameCompleted: ++s_.r.framesCompleted; break;
                case bmdOutputFrameDisplayedLate: ++s_.r.framesLate; break;
                case bmdOutputFrameDropped: ++s_.r.framesDropped; break;
                default: break;  // flushed during stop
            }
        }
        if (s_.stopping) return S_OK;
        // Reuse the completed frame for the next slot.
        Com<IDeckLinkVideoBuffer> buf;
        if (frame->QueryInterface(IID_IDeckLinkVideoBuffer, buf.putVoid()) == S_OK &&
            buf->StartAccess(bmdBufferAccessWrite) == S_OK) {
            void* bytes = nullptr;
            if (buf->GetBytes(&bytes) == S_OK)
                writeCounter(static_cast<uint8_t*>(bytes), static_cast<int>(frame->GetRowBytes()),
                             static_cast<uint32_t>(s_.nextFrameIndex));
            buf->EndAccess(bmdBufferAccessWrite);
        }
        if (s_.output->ScheduleVideoFrame(frame, static_cast<BMDTimeValue>(s_.nextFrameIndex) * s_.frameDuration,
                                          s_.frameDuration, s_.timeScale) == S_OK) {
            ++s_.nextFrameIndex;
            std::lock_guard<std::mutex> lock(s_.m);
            ++s_.r.framesScheduled;
        }
        return S_OK;
    }
    HRESULT ScheduledPlaybackHasStopped() override { return S_OK; }

private:
    State& s_;
};

class AudioOutCallback : public CallbackBase<IDeckLinkAudioOutputCallback> {
public:
    explicit AudioOutCallback(State& s) : CallbackBase(IID_IDeckLinkAudioOutputCallback), s_(s) {}
    HRESULT RenderAudioSamples(bool /*preroll*/) override {
        topUpAudio(s_, kSampleRate / 5);  // keep 200 ms buffered
        return S_OK;
    }

private:
    State& s_;
};

// ---- Input callback --------------------------------------------------------

class InputCallback : public CallbackBase<IDeckLinkInputCallback> {
public:
    explicit InputCallback(State& s) : CallbackBase(IID_IDeckLinkInputCallback), s_(s) {}

    HRESULT VideoInputFormatChanged(BMDVideoInputFormatChangedEvents, IDeckLinkDisplayMode* mode,
                                    BMDDetectedVideoInputFormatFlags) override {
        std::lock_guard<std::mutex> lock(s_.m);
        ++s_.r.formatChanges;
        if (mode) {
            const char* name = nullptr;
            if (mode->GetName(&name) == S_OK) s_.r.detectedMode = takeString(name);
        }
        return S_OK;
    }

    HRESULT VideoInputFrameArrived(IDeckLinkVideoInputFrame* video, IDeckLinkAudioInputPacket* audio) override {
        if (s_.stopping) return S_OK;
        // Output position, read before taking our lock (see the locking rule on State).
        std::optional<BMDTimeValue> outTime;
        {
            BMDTimeValue t = 0;
            double speed = 0;
            if (s_.output->GetScheduledStreamTime(s_.timeScale, &t, &speed) == S_OK) outTime = t;
        }
        std::lock_guard<std::mutex> lock(s_.m);
        auto& r = s_.r;
        std::optional<BMDTimeValue> videoTime48k;

        if (video) {
            ++r.framesIn;
            BMDTimeValue t = 0, d = 0;
            if (video->GetStreamTime(&t, &d, s_.timeScale) == S_OK) {
                if (s_.lastVideoTime && t != *s_.lastVideoTime + *s_.lastVideoDuration) ++r.videoTimeDiscontinuities;
                s_.lastVideoTime = t;
                s_.lastVideoDuration = d;
            }
            BMDTimeValue t48 = 0, d48 = 0;
            if (video->GetStreamTime(&t48, &d48, kSampleRate) == S_OK) videoTime48k = t48;

            if (video->GetFlags() & bmdFrameHasNoInputSource) {
                ++r.framesNoSignal;
            } else {
                decodeCounter(video, outTime);
            }
        }

        if (audio) {
            ++r.audioPackets;
            long n = audio->GetSampleFrameCount();
            r.minPacketSamples = r.audioPackets == 1 ? n : std::min(r.minPacketSamples, n);
            r.maxPacketSamples = r.audioPackets == 1 ? n : std::max(r.maxPacketSamples, n);
            if (n != kSamplesPerFrame) ++r.audioWrongSize;
            BMDTimeValue pt = 0;
            if (audio->GetPacketTime(&pt, kSampleRate) == S_OK) {
                if (s_.lastAudioTime && pt != *s_.lastAudioTime + s_.lastAudioCount) ++r.audioDiscontinuities;
                s_.lastAudioTime = pt;
                s_.lastAudioCount = n;
                if (videoTime48k && s_.locked) {
                    int64_t off = pt - *videoTime48k;
                    if (!r.avOffsetValid) {
                        r.avOffsetMinSamples = r.avOffsetMaxSamples = off;
                        r.avOffsetValid = true;
                    } else {
                        r.avOffsetMinSamples = std::min(r.avOffsetMinSamples, off);
                        r.avOffsetMaxSamples = std::max(r.avOffsetMaxSamples, off);
                    }
                }
            }
            // Levels only once the loop has settled, so start-up transients are excluded.
            void* bytes = nullptr;
            if (s_.locked && s_.settleFrames >= 10 && audio->GetBytes(&bytes) == S_OK && bytes) {
                const int32_t* p = static_cast<const int32_t*>(bytes);
                for (long i = 0; i < n; ++i)
                    for (int c = 0; c < kChannels; ++c) {
                        double v = p[i * kChannels + c];
                        s_.sumSq[c] += v * v;
                    }
                s_.levelSamples += static_cast<uint64_t>(n);
            }
        }
        return S_OK;
    }

private:
    // Caller holds s_.m. Touches only the captured frame, never the output.
    void decodeCounter(IDeckLinkVideoInputFrame* video, std::optional<BMDTimeValue> outTime) {
        auto& r = s_.r;
        Com<IDeckLinkVideoBuffer> buf;
        if (video->QueryInterface(IID_IDeckLinkVideoBuffer, buf.putVoid()) != S_OK) return;
        if (buf->StartAccess(bmdBufferAccessRead) != S_OK) return;
        void* bytes = nullptr;
        std::optional<uint32_t> c1, c2;
        if (buf->GetBytes(&bytes) == S_OK && bytes) {
            int rowBytes = static_cast<int>(video->GetRowBytes());
            c1 = readCounter(static_cast<const uint8_t*>(bytes), rowBytes, kReadLineField1);
            c2 = readCounter(static_cast<const uint8_t*>(bytes), rowBytes, kReadLineField2);
        }
        buf->EndAccess(bmdBufferAccessRead);

        if (s_.locked) {
            ++r.framesAfterLock;
            ++s_.settleFrames;
        }
        if (!c1 || !c2) {
            if (s_.locked) ++r.counterInvalid;
            return;
        }
        if (*c1 != *c2) {
            ++r.fieldMismatches;
            return;
        }
        uint32_t c = *c1;
        if (!s_.locked) {
            s_.locked = true;
            r.firstLockSeconds = std::chrono::duration<double>(Clock::now() - s_.start).count();
            ++r.framesAfterLock;
        }
        ++r.counterDecoded;
        if (s_.lastCounter && c != ((*s_.lastCounter + 1) & kCounterMask)) ++r.counterDiscontinuities;
        s_.lastCounter = c;

        if (outTime && s_.frameDuration > 0) {
            int delay = static_cast<int>(*outTime / s_.frameDuration) - static_cast<int>(c);
            if (!r.loopDelayValid) {
                r.loopDelayMinFrames = r.loopDelayMaxFrames = delay;
                r.loopDelayValid = true;
            } else {
                r.loopDelayMinFrames = std::min(r.loopDelayMinFrames, delay);
                r.loopDelayMaxFrames = std::max(r.loopDelayMaxFrames, delay);
            }
        }
    }

    State& s_;
};

std::string fmt(const char* f, double a) {
    char b[64];
    std::snprintf(b, sizeof b, f, a);
    return b;
}

void evaluate(DuplexTestResult& r) {
    auto add = [&](std::string name, bool pass, std::string detail) {
        r.checks.push_back({std::move(name), pass, std::move(detail)});
    };
    add("SDI input receives our output (frame counter decoded)", r.counterDecoded > 0,
        r.firstLockSeconds >= 0 ? fmt("first decoded after %.2f s", r.firstLockSeconds) : "never decoded");
    double decodedShare = r.framesAfterLock ? double(r.counterDecoded) / double(r.framesAfterLock) : 0;
    add("Counter readable on every frame after lock", r.counterDecoded > 0 && r.counterInvalid == 0 && r.fieldMismatches == 0,
        std::to_string(r.counterDecoded) + " of " + std::to_string(r.framesAfterLock) + " frames (" +
            fmt("%.1f%%", 100.0 * decodedShare) + "), field mismatches " + std::to_string(r.fieldMismatches));
    add("No dropped or repeated frames through the loop", r.counterDecoded > 0 && r.counterDiscontinuities == 0,
        std::to_string(r.counterDiscontinuities) + " counter discontinuities");
    add("Output timing: no late or dropped frames", r.framesLate == 0 && r.framesDropped == 0,
        std::to_string(r.framesLate) + " late, " + std::to_string(r.framesDropped) + " dropped of " +
            std::to_string(r.framesCompleted + r.framesLate + r.framesDropped));
    add("Video stream time continuous", r.framesIn > 0 && r.videoTimeDiscontinuities == 0,
        std::to_string(r.videoTimeDiscontinuities) + " discontinuities");
    add("Audio packets continuous, 1920 samples each",
        r.audioPackets > 0 && r.audioDiscontinuities == 0 && r.audioWrongSize == 0,
        std::to_string(r.audioPackets) + " packets, " + std::to_string(r.audioDiscontinuities) +
            " discontinuities, sizes " + std::to_string(r.minPacketSamples) + "-" + std::to_string(r.maxPacketSamples));
    add("Audio packet time locked to video stream time", r.avOffsetValid && r.avOffsetMinSamples == r.avOffsetMaxSamples,
        r.avOffsetValid ? "offset " + std::to_string(r.avOffsetMinSamples) + " to " + std::to_string(r.avOffsetMaxSamples) +
                              " samples" +
                              (r.avOffsetMinSamples != 0 ? " (non-zero: driver start-up timestamp offset; "
                                                           "measure/selftest anchor audio to video time)"
                                                         : "")
                        : "not measured");
    bool levelsOk = !r.levels.empty();
    double worst = 0;
    for (const auto& l : r.levels) {
        double err = std::fabs(l.measuredDbfs - l.expectedDbfs);
        worst = std::max(worst, err);
        if (!(err <= 0.5)) levelsOk = false;
    }
    add("All 16 channels arrive on the right channel at the right level (+/-0.5 dB)", levelsOk,
        r.levels.empty() ? "no audio measured" : fmt("worst error %.2f dB", worst));

    r.pass = true;
    for (const auto& c : r.checks) r.pass = r.pass && c.pass;
}

}  // namespace

DuplexTestResult runDuplexTest(const DuplexTestOptions& opts) {
    State s;
    s.r.seconds = opts.seconds;
    auto fail = [&](std::string msg) {
        s.r.error = std::move(msg);
        return s.r;
    };

    Com<IDeckLinkIterator> iter(CreateDeckLinkIteratorInstance());
    if (!iter) return fail("DeckLink driver library not found (is Desktop Video installed?)");
    Com<IDeckLink> dl;
    for (int i = 0; i <= opts.deviceIndex; ++i)
        if (iter->Next(dl.put()) != S_OK) return fail("No DeckLink device at index " + std::to_string(opts.deviceIndex));
    const char* name = nullptr;
    if (dl->GetDisplayName(&name) == S_OK) s.r.deviceName = takeString(name);

    Com<IDeckLinkOutput> output;
    Com<IDeckLinkInput> input;
    if (dl->QueryInterface(IID_IDeckLinkOutput, output.putVoid()) != S_OK) return fail("Device has no output interface");
    if (dl->QueryInterface(IID_IDeckLinkInput, input.putVoid()) != S_OK) return fail("Device has no input interface");
    s.output = output.get();

    Com<IDeckLinkDisplayMode> mode;
    if (output->GetDisplayMode(kMode, mode.put()) != S_OK) return fail("1080i50 not available on output");
    if (mode->GetFrameRate(&s.frameDuration, &s.timeScale) != S_OK) return fail("Could not read 1080i50 frame rate");

    // Tone table: one 1 kHz cycle for every channel.
    for (int i = 0; i < kToneSamplesPerCycle; ++i)
        for (int c = 0; c < kChannels; ++c) {
            double amp = kFullScale * std::pow(10.0, expectedDbfs(c + 1) / 20.0);
            s.tone[i][c] = static_cast<int32_t>(std::lround(amp * std::sin(2.0 * M_PI * i / kToneSamplesPerCycle)));
        }

    // ---- Output setup
    if (output->EnableVideoOutput(kMode, bmdVideoOutputFlagDefault) != S_OK)
        return fail("EnableVideoOutput failed (is another application using the card?)");
    if (output->EnableAudioOutput(bmdAudioSampleRate48kHz, bmdAudioSampleType32bitInteger, kChannels,
                                  bmdAudioOutputStreamTimestamped) != S_OK) {
        output->DisableVideoOutput();
        return fail("EnableAudioOutput failed");
    }
    VideoOutCallback videoCb(s);
    AudioOutCallback audioCb(s);
    output->SetScheduledFrameCompletionCallback(&videoCb);  // fires only once playback starts

    int32_t rowBytes = 0;
    output->RowBytesForPixelFormat(kPixelFormat, kWidth, &rowBytes);

    // Pool of frames, each recycled when it completes. 6 frames = 240 ms of preroll.
    // Preroll runs before any callback can fire, so it needs no locking.
    constexpr int kPoolSize = 6;
    std::vector<Com<IDeckLinkMutableVideoFrame>> pool(kPoolSize);
    {
        for (auto& f : pool) {
            if (output->CreateVideoFrame(kWidth, kHeight, rowBytes, kPixelFormat, bmdFrameFlagDefault, f.put()) != S_OK)
                return fail("CreateVideoFrame failed");
            Com<IDeckLinkVideoBuffer> buf;
            if (f->QueryInterface(IID_IDeckLinkVideoBuffer, buf.putVoid()) != S_OK ||
                buf->StartAccess(bmdBufferAccessWrite) != S_OK)
                return fail("Could not access output frame buffer");
            void* bytes = nullptr;
            buf->GetBytes(&bytes);
            fillBlack(static_cast<uint8_t*>(bytes), rowBytes);
            writeCounter(static_cast<uint8_t*>(bytes), rowBytes, static_cast<uint32_t>(s.nextFrameIndex));
            buf->EndAccess(bmdBufferAccessWrite);
            if (output->ScheduleVideoFrame(f.get(), static_cast<BMDTimeValue>(s.nextFrameIndex) * s.frameDuration,
                                           s.frameDuration, s.timeScale) != S_OK)
                return fail("ScheduleVideoFrame failed during preroll");
            ++s.nextFrameIndex;
            ++s.r.framesScheduled;
        }
        output->BeginAudioPreroll();
        topUpAudio(s, kSampleRate / 5);
    }
    output->EndAudioPreroll();
    output->SetAudioCallback(&audioCb);  // from here on, only the audio callback schedules audio

    // ---- Input setup
    InputCallback inputCb(s);
    input->SetCallback(&inputCb);
    if (input->EnableVideoInput(kMode, kPixelFormat, bmdVideoInputEnableFormatDetection) != S_OK)
        return fail("EnableVideoInput failed (is another application using the card?)");
    if (input->EnableAudioInput(bmdAudioSampleRate48kHz, bmdAudioSampleType32bitInteger, kChannels) != S_OK)
        return fail("EnableAudioInput failed");

    s.start = Clock::now();
    if (output->StartScheduledPlayback(0, s.timeScale, 1.0) != S_OK) return fail("StartScheduledPlayback failed");
    if (input->StartStreams() != S_OK) return fail("StartStreams failed");

    // ---- Run
    const auto end = s.start + std::chrono::duration<double>(opts.seconds);
    int second = 0;
    while (Clock::now() < end) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        double t = std::chrono::duration<double>(Clock::now() - s.start).count();
        if (opts.progress && t >= second + 1) {
            ++second;
            std::lock_guard<std::mutex> lock(s.m);
            std::fprintf(stderr, "  %2ds  out %5llu frames (late %llu, dropped %llu)  in %5llu frames, %s, counter errors %llu, audio gaps %llu\n",
                         second, static_cast<unsigned long long>(s.r.framesCompleted),
                         static_cast<unsigned long long>(s.r.framesLate), static_cast<unsigned long long>(s.r.framesDropped),
                         static_cast<unsigned long long>(s.r.framesIn), s.locked ? "loop locked" : "no loop signal",
                         static_cast<unsigned long long>(s.r.counterDiscontinuities + s.r.counterInvalid),
                         static_cast<unsigned long long>(s.r.audioDiscontinuities));
        }
    }

    // ---- Stop
    {
        std::lock_guard<std::mutex> lock(s.m);
        s.stopping = true;
    }
    input->StopStreams();
    input->SetCallback(nullptr);
    input->DisableAudioInput();
    input->DisableVideoInput();
    BMDTimeValue stoppedAt = 0;
    output->StopScheduledPlayback(0, &stoppedAt, s.timeScale);
    output->SetScheduledFrameCompletionCallback(nullptr);
    output->SetAudioCallback(nullptr);
    output->DisableAudioOutput();
    output->DisableVideoOutput();

    std::lock_guard<std::mutex> lock(s.m);
    if (s.levelSamples > 0) {
        for (int c = 0; c < kChannels; ++c) {
            double rms = std::sqrt(s.sumSq[c] / double(s.levelSamples));
            double dbfs = rms > 0 ? 20.0 * std::log10(rms * std::sqrt(2.0) / kFullScale) : -200.0;
            s.r.levels.push_back({c + 1, expectedDbfs(c + 1), dbfs});
        }
    }
    if (s.r.detectedMode.empty() && s.locked) s.r.detectedMode = "1080i50 (as enabled; no format change reported)";
    evaluate(s.r);
    return s.r;
}

}  // namespace avsync::hal::decklink
