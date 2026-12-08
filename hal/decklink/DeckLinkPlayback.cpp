// Every SDK call here was checked against the DeckLink SDK 16.6 Linux headers.
//
// Locking rule (as in DuplexTest): our mutex guards statistics only and is never
// held while calling into the SDK. Video scheduling state is touched only by the
// video completion callback, audio scheduling state only by the audio callback,
// each after a single-threaded preroll.

#include "hal/decklink/DeckLinkPlayback.h"

#include "hal/decklink/Com.h"

#include <atomic>
#include <map>
#include <mutex>
#include <vector>

namespace avsync::hal::decklink {
namespace {

constexpr BMDDisplayMode kMode = bmdModeHD1080i50;
constexpr BMDPixelFormat kPixelFormat = bmdFormat8BitYUV;
constexpr int kWidth = 1920;
constexpr int kHeight = 1080;
constexpr int kSampleRate = 48000;
constexpr uint32_t kAudioChunk = 1920;       // one frame's worth per ScheduleAudioSamples call
constexpr uint32_t kAudioTarget = 48000 / 5;  // keep 200 ms of audio buffered
constexpr int kPoolSize = 6;                  // 240 ms of video preroll

}  // namespace

struct DeckLinkPlayback::Impl {
    int deviceIndex = 0;
    std::string deviceName;

    Com<IDeckLink> device;
    Com<IDeckLinkOutput> output;
    std::vector<Com<IDeckLinkMutableVideoFrame>> pool;

    IPlaybackSource* source = nullptr;
    BMDTimeValue frameDuration = 0;
    BMDTimeScale timeScale = 0;
    int channels = 0;
    std::atomic<bool> running{false};
    std::atomic<bool> stopping{false};

    uint64_t nextFrame = 0;   // video callback thread only (after preroll)
    uint64_t nextSample = 0;  // audio callback thread only (after preroll)
    std::vector<int32_t> audioBlock;
    std::map<IDeckLinkVideoFrame*, uint64_t> frameIndex;  // pool frame -> index it carries (video thread)

    mutable std::mutex statsMutex;
    PlaybackStats st;

    bool renderAndSchedule(IDeckLinkVideoFrame* frame) {
        Com<IDeckLinkVideoBuffer> buf;
        if (frame->QueryInterface(IID_IDeckLinkVideoBuffer, buf.putVoid()) != S_OK) return false;
        if (buf->StartAccess(bmdBufferAccessWrite) != S_OK) return false;
        void* bytes = nullptr;
        bool ok = buf->GetBytes(&bytes) == S_OK && bytes;
        if (ok) source->renderVideo(nextFrame, static_cast<uint8_t*>(bytes), static_cast<int>(frame->GetRowBytes()));
        buf->EndAccess(bmdBufferAccessWrite);
        if (!ok) return false;
        frameIndex[frame] = nextFrame;
        if (output->ScheduleVideoFrame(frame, BMDTimeValue(nextFrame) * frameDuration, frameDuration, timeScale) != S_OK)
            return false;
        ++nextFrame;
        std::lock_guard<std::mutex> lock(statsMutex);
        ++st.framesScheduled;
        return true;
    }

    void topUpAudio() {
        uint32_t buffered = 0;
        if (output->GetBufferedAudioSampleFrameCount(&buffered) != S_OK) return;
        uint64_t total = 0;
        while (buffered < kAudioTarget && !stopping) {
            source->renderAudio(nextSample, kAudioChunk, audioBlock.data());
            uint32_t written = 0;
            if (output->ScheduleAudioSamples(audioBlock.data(), kAudioChunk, BMDTimeValue(nextSample), kSampleRate,
                                             &written) != S_OK ||
                written == 0)
                break;
            // If fewer were taken, the rest is re-rendered next time from the right index.
            nextSample += written;
            buffered += written;
            total += written;
        }
        std::lock_guard<std::mutex> lock(statsMutex);
        st.audioSamplesScheduled += total;
    }

    class VideoCallback : public CallbackBase<IDeckLinkVideoOutputCallback> {
    public:
        explicit VideoCallback(Impl& i) : CallbackBase(IID_IDeckLinkVideoOutputCallback), impl_(i) {}
        HRESULT ScheduledFrameCompleted(IDeckLinkVideoFrame* frame, BMDOutputFrameCompletionResult result) override {
            BMDTimeValue hw = 0;
            const bool haveHw = impl_.output->GetFrameCompletionReferenceTimestamp(frame, 1000000000, &hw) == S_OK;
            auto it = impl_.frameIndex.find(frame);
            {
                std::lock_guard<std::mutex> lock(impl_.statsMutex);
                if (haveHw && it != impl_.frameIndex.end()) {
                    impl_.st.lastCompletedFrame = int64_t(it->second);
                    impl_.st.lastCompletedHwNs = hw;
                }
                switch (result) {
                    case bmdOutputFrameCompleted: ++impl_.st.framesCompleted; break;
                    case bmdOutputFrameDisplayedLate: ++impl_.st.framesLate; break;
                    case bmdOutputFrameDropped: ++impl_.st.framesDropped; break;
                    default: break;
                }
            }
            if (!impl_.stopping) impl_.renderAndSchedule(frame);
            return S_OK;
        }
        HRESULT ScheduledPlaybackHasStopped() override { return S_OK; }

    private:
        Impl& impl_;
    };

    class AudioCallback : public CallbackBase<IDeckLinkAudioOutputCallback> {
    public:
        explicit AudioCallback(Impl& i) : CallbackBase(IID_IDeckLinkAudioOutputCallback), impl_(i) {}
        HRESULT RenderAudioSamples(bool) override {
            impl_.topUpAudio();
            return S_OK;
        }

    private:
        Impl& impl_;
    };

    VideoCallback videoCb{*this};
    AudioCallback audioCb{*this};
};

DeckLinkPlayback::DeckLinkPlayback(int deviceIndex) : impl_(std::make_unique<Impl>()) {
    impl_->deviceIndex = deviceIndex;
}

DeckLinkPlayback::~DeckLinkPlayback() { stop(); }

std::string DeckLinkPlayback::name() const { return impl_->deviceName; }

PlaybackStats DeckLinkPlayback::stats() const {
    std::lock_guard<std::mutex> lock(impl_->statsMutex);
    return impl_->st;
}

bool DeckLinkPlayback::start(IPlaybackSource& source, std::string& error) {
    Impl& d = *impl_;
    if (d.running) {
        error = "playback already running";
        return false;
    }

    Com<IDeckLinkIterator> iter(CreateDeckLinkIteratorInstance());
    if (!iter) {
        error = "DeckLink driver library not found (is Desktop Video installed?)";
        return false;
    }
    for (int i = 0; i <= d.deviceIndex; ++i)
        if (iter->Next(d.device.put()) != S_OK) {
            error = "no DeckLink device at index " + std::to_string(d.deviceIndex);
            return false;
        }
    const char* name = nullptr;
    if (d.device->GetDisplayName(&name) == S_OK) d.deviceName = takeString(name);
    if (d.device->QueryInterface(IID_IDeckLinkOutput, d.output.putVoid()) != S_OK) {
        error = "device has no output";
        return false;
    }

    Com<IDeckLinkDisplayMode> mode;
    if (d.output->GetDisplayMode(kMode, mode.put()) != S_OK || mode->GetFrameRate(&d.frameDuration, &d.timeScale) != S_OK) {
        error = "1080i50 not available on output";
        return false;
    }

    d.source = &source;
    d.channels = source.audioChannels();
    d.audioBlock.assign(size_t(kAudioChunk) * d.channels, 0);
    d.nextFrame = 0;
    d.nextSample = 0;
    d.frameIndex.clear();
    d.stopping = false;
    {
        std::lock_guard<std::mutex> lock(d.statsMutex);
        d.st = {};
    }

    if (d.output->EnableVideoOutput(kMode, bmdVideoOutputFlagDefault) != S_OK) {
        error = "EnableVideoOutput failed (is another application using the card?)";
        return false;
    }
    if (d.output->EnableAudioOutput(bmdAudioSampleRate48kHz, bmdAudioSampleType32bitInteger, uint32_t(d.channels),
                                    bmdAudioOutputStreamTimestamped) != S_OK) {
        d.output->DisableVideoOutput();
        error = "EnableAudioOutput failed";
        return false;
    }
    d.output->SetScheduledFrameCompletionCallback(&d.videoCb);

    int32_t rowBytes = 0;
    d.output->RowBytesForPixelFormat(kPixelFormat, kWidth, &rowBytes);
    d.pool.clear();
    d.pool.resize(kPoolSize);
    for (auto& f : d.pool) {
        if (d.output->CreateVideoFrame(kWidth, kHeight, rowBytes, kPixelFormat, bmdFrameFlagDefault, f.put()) != S_OK ||
            !d.renderAndSchedule(f.get())) {
            error = "could not create or schedule preroll frames";
            stop();
            return false;
        }
    }
    d.output->BeginAudioPreroll();
    d.topUpAudio();
    d.output->EndAudioPreroll();
    d.output->SetAudioCallback(&d.audioCb);

    if (d.output->StartScheduledPlayback(0, d.timeScale, 1.0) != S_OK) {
        error = "StartScheduledPlayback failed";
        stop();
        return false;
    }
    d.running = true;
    return true;
}

void DeckLinkPlayback::stop() {
    Impl& d = *impl_;
    if (!d.output) return;
    d.stopping = true;
    BMDTimeValue stoppedAt = 0;
    d.output->StopScheduledPlayback(0, &stoppedAt, d.timeScale);
    d.output->SetScheduledFrameCompletionCallback(nullptr);
    d.output->SetAudioCallback(nullptr);
    d.output->DisableAudioOutput();
    d.output->DisableVideoOutput();
    d.pool.clear();
    d.output.reset();
    d.device.reset();
    d.running = false;
}

}  // namespace avsync::hal::decklink
