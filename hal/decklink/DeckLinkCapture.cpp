// Every SDK call here was checked against the DeckLink SDK 16.6 Linux headers.

#include "hal/decklink/DeckLinkCapture.h"

#include "engine/FieldAnalyser.h"
#include "hal/decklink/Com.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace avsync::hal::decklink {
namespace {

constexpr BMDDisplayMode kMode = bmdModeHD1080i50;
constexpr BMDPixelFormat kPixelFormat = bmdFormat8BitYUV;
constexpr int kSampleRate = 48000;
constexpr int kChannels = 16;
constexpr size_t kRingSize = 64;  // 2.56 s of frames

}  // namespace

struct DeckLinkCapture::Impl {
    int deviceIndex = 0;
    std::string deviceName;
    Com<IDeckLink> device;
    Com<IDeckLinkInput> input;

    // SPSC ring: the capture callback writes at head, next() reads at tail.
    std::vector<CapturedFrame> ring;
    std::atomic<size_t> head{0}, tail{0};
    std::atomic<bool> pendingDrop{false};
    uint64_t sequence = 0;

    std::atomic<bool> wrongFormat{false};
    mutable std::mutex formatMutex;
    std::string detected;

    void onFrame(IDeckLinkVideoInputFrame* video, IDeckLinkAudioInputPacket* audio) {
        const size_t h = head.load(std::memory_order_relaxed);
        if (h - tail.load(std::memory_order_acquire) >= kRingSize) {
            pendingDrop = true;  // consumer too slow: discard, and flag the gap
            return;
        }
        CapturedFrame& f = ring[h % kRingSize];
        f.sequence = sequence++;
        f.dropped = pendingDrop.exchange(false);
        f.formatOk = !wrongFormat;
        f.hasVideo = video != nullptr;
        f.noInput = false;
        f.hasAudio = false;
        if (video) {
            BMDTimeValue t = 0, d = 0;
            video->GetStreamTime(&t, &d, kSampleRate);
            f.videoTime = t;
            f.videoDuration = d;
            f.noInput = (video->GetFlags() & bmdFrameHasNoInputSource) != 0;
            f.field[0] = f.field[1] = FieldStats{};
            if (!f.noInput) {
                Com<IDeckLinkVideoBuffer> buf;
                if (video->QueryInterface(IID_IDeckLinkVideoBuffer, buf.putVoid()) == S_OK &&
                    buf->StartAccess(bmdBufferAccessRead) == S_OK) {
                    void* bytes = nullptr;
                    if (buf->GetBytes(&bytes) == S_OK && bytes)
                        engine::analyseFields(static_cast<const uint8_t*>(bytes), int(video->GetRowBytes()),
                                              int(video->GetWidth()), int(video->GetHeight()), f.field);
                    buf->EndAccess(bmdBufferAccessRead);
                }
            }
        }
        if (audio) {
            BMDTimeValue pt = 0;
            void* bytes = nullptr;
            const long n = audio->GetSampleFrameCount();
            if (audio->GetPacketTime(&pt, kSampleRate) == S_OK && audio->GetBytes(&bytes) == S_OK && bytes && n > 0 &&
                n <= CapturedFrame::kMaxSamples) {
                f.hasAudio = true;
                f.audioTime = pt;
                f.audioFrames = uint32_t(n);
                f.channels = kChannels;
                std::memcpy(f.audio.data(), bytes, size_t(n) * kChannels * sizeof(int32_t));
            }
        }
        head.store(h + 1, std::memory_order_release);
    }

    class InputCallback : public CallbackBase<IDeckLinkInputCallback> {
    public:
        explicit InputCallback(Impl& i) : CallbackBase(IID_IDeckLinkInputCallback), impl_(i) {}
        HRESULT VideoInputFormatChanged(BMDVideoInputFormatChangedEvents, IDeckLinkDisplayMode* mode,
                                        BMDDetectedVideoInputFormatFlags) override {
            if (!mode) return S_OK;
            const char* name = nullptr;
            std::string n = mode->GetName(&name) == S_OK ? takeString(name) : fourcc(mode->GetDisplayMode());
            impl_.wrongFormat = mode->GetDisplayMode() != kMode;
            std::lock_guard<std::mutex> lock(impl_.formatMutex);
            impl_.detected = n;
            return S_OK;
        }
        HRESULT VideoInputFrameArrived(IDeckLinkVideoInputFrame* video, IDeckLinkAudioInputPacket* audio) override {
            impl_.onFrame(video, audio);
            return S_OK;
        }

    private:
        Impl& impl_;
    };
    InputCallback callback{*this};
};

DeckLinkCapture::DeckLinkCapture(int deviceIndex) : impl_(std::make_unique<Impl>()) {
    impl_->deviceIndex = deviceIndex;
    impl_->ring.resize(kRingSize);
}

DeckLinkCapture::~DeckLinkCapture() { stop(); }

std::string DeckLinkCapture::name() const { return impl_->deviceName; }
bool DeckLinkCapture::wrongFormat() const { return impl_->wrongFormat; }
std::string DeckLinkCapture::detectedFormat() const {
    std::lock_guard<std::mutex> lock(impl_->formatMutex);
    return impl_->detected;
}

bool DeckLinkCapture::start(std::string& error) {
    Impl& d = *impl_;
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
    if (d.device->QueryInterface(IID_IDeckLinkInput, d.input.putVoid()) != S_OK) {
        error = "device has no input";
        return false;
    }
    d.input->SetCallback(&d.callback);
    if (d.input->EnableVideoInput(kMode, kPixelFormat, bmdVideoInputEnableFormatDetection) != S_OK) {
        error = "EnableVideoInput failed (is another application capturing?)";
        return false;
    }
    if (d.input->EnableAudioInput(bmdAudioSampleRate48kHz, bmdAudioSampleType32bitInteger, kChannels) != S_OK) {
        d.input->DisableVideoInput();
        error = "EnableAudioInput failed";
        return false;
    }
    if (d.input->StartStreams() != S_OK) {
        d.input->DisableAudioInput();
        d.input->DisableVideoInput();
        error = "StartStreams failed";
        return false;
    }
    return true;
}

void DeckLinkCapture::stop() {
    Impl& d = *impl_;
    if (!d.input) return;
    d.input->StopStreams();
    d.input->SetCallback(nullptr);
    d.input->DisableAudioInput();
    d.input->DisableVideoInput();
    d.input.reset();
    d.device.reset();
}

bool DeckLinkCapture::next(CapturedFrame& out, int timeoutMs) {
    Impl& d = *impl_;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        const size_t t = d.tail.load(std::memory_order_relaxed);
        if (d.head.load(std::memory_order_acquire) != t) {
            out = d.ring[t % kRingSize];
            d.tail.store(t + 1, std::memory_order_release);
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

}  // namespace avsync::hal::decklink
