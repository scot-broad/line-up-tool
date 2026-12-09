// Every SDK call here was checked against the DeckLink SDK 16.6 Linux headers.

#include "hal/decklink/DeckLinkCapture.h"

#include "engine/FieldAnalyser.h"
#include "engine/FrameCode.h"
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
constexpr int kMismatchFrames = 3;  // consecutive packet/video time mismatches before a resync
constexpr int kMaxResyncs = 8;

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
    int64_t audioCorrection = 0;  // video stream time - audio packet time (callback thread only)
    int mismatchRun = 0;          // callback thread only
    std::atomic<bool> previewOn{false};
    mutable std::mutex previewMutex;
    Preview preview;
    uint64_t previewCounter = 0;  // callback thread only

    // 2:1 subsample of a 1920x1080 UYVY frame on every 2nd frame (12.5 a second). Lines
    // are taken from one field only (every other line), so motion shows no interlace
    // combing; horizontally each UYVY macropixel gives one pixel (the two lumas averaged).
    // Called from the capture callback; skips the frame rather than wait for a reader.
    void grabPreview(const uint8_t* px, int rowBytes) {
        if (!previewOn || (previewCounter++ % 2) != 0) return;
        std::unique_lock<std::mutex> lock(previewMutex, std::try_to_lock);
        if (!lock.owns_lock()) return;
        preview.yuv.resize(size_t(Preview::kWidth) * Preview::kHeight * 3);
        uint8_t* out = preview.yuv.data();
        for (int y = 0; y < Preview::kHeight; ++y) {
            const uint8_t* mp = px + size_t(y * 2) * rowBytes;  // U Y0 V Y1, U Y0 V Y1, ...
            for (int x = 0; x < Preview::kWidth; ++x, mp += 4) {
                *out++ = uint8_t((mp[1] + mp[3] + 1) >> 1);
                *out++ = mp[0];
                *out++ = mp[2];
            }
        }
        ++preview.seq;
    }

    std::atomic<bool> resyncWanted{false};
    std::atomic<int> resyncs{0};

    bool enableAndStart() {
        if (input->EnableVideoInput(kMode, kPixelFormat, bmdVideoInputEnableFormatDetection) != S_OK) return false;
        if (input->EnableAudioInput(bmdAudioSampleRate48kHz, bmdAudioSampleType32bitInteger, kChannels) != S_OK) {
            input->DisableVideoInput();
            return false;
        }
        if (input->StartStreams() != S_OK) {
            input->DisableAudioInput();
            input->DisableVideoInput();
            return false;
        }
        return true;
    }

    // Called from next() (the consumer thread), never from the callback.
    void resync() {
        input->StopStreams();  // no callbacks run after this returns
        input->DisableAudioInput();
        input->DisableVideoInput();
        head.store(0);
        tail.store(0);
        mismatchRun = 0;
        audioCorrection = 0;
        pendingDrop = true;  // the engine must not measure across the restart
        resyncWanted = false;
        ++resyncs;
        enableAndStart();
    }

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
            f.frameCode = -1;
            f.hwTimeNs = 0;
            BMDTimeValue hw = 0, hwd = 0;
            if (video->GetHardwareReferenceTimestamp(1000000000, &hw, &hwd) == S_OK) f.hwTimeNs = hw;
            if (!f.noInput) {
                Com<IDeckLinkVideoBuffer> buf;
                if (video->QueryInterface(IID_IDeckLinkVideoBuffer, buf.putVoid()) == S_OK &&
                    buf->StartAccess(bmdBufferAccessRead) == S_OK) {
                    void* bytes = nullptr;
                    if (buf->GetBytes(&bytes) == S_OK && bytes) {
                        const auto* px = static_cast<const uint8_t*>(bytes);
                        engine::analyseFields(px, int(video->GetRowBytes()), int(video->GetWidth()),
                                              int(video->GetHeight()), f.field);
                        if (auto code = engine::framecode::decodeField(px, int(video->GetRowBytes()), 0))
                            f.frameCode = int64_t(*code / 2);
                        if (video->GetWidth() == 1920 && video->GetHeight() == 1080)
                            grabPreview(px, int(video->GetRowBytes()));
                    }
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
                // The packet delivered with a frame holds that frame's audio, but on the first
                // capture after the driver helper starts, GetPacketTime is sometimes offset from
                // the video stream time by a random amount (seen: +189, -291, -1251, -1731
                // samples) for the whole session. Use the video time as the audio time, and
                // carry the last known correction across a frame that has no video.
                if (video) {
                    audioCorrection = f.videoTime - pt;
                    if (pt != f.videoTime && !f.noInput) {
                        if (++mismatchRun >= kMismatchFrames) resyncWanted = true;
                    } else {
                        mismatchRun = 0;
                    }
                }
                f.hasAudio = true;
                f.audioPacketTime = pt;
                f.audioTime = pt + audioCorrection;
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
int DeckLinkCapture::timestampResyncs() const { return impl_->resyncs; }

void DeckLinkCapture::enablePreview(bool on) { impl_->previewOn = on; }

bool DeckLinkCapture::latestPreview(Preview& out, uint64_t sinceSeq) const {
    std::lock_guard<std::mutex> lock(impl_->previewMutex);
    if (impl_->preview.seq == 0 || impl_->preview.seq <= sinceSeq) return false;
    out = impl_->preview;
    return true;
}
DeckLinkCapture::Reference DeckLinkCapture::reference() const {
    Reference r;
    if (!impl_->device) return r;
    Com<IDeckLinkStatus> st;
    if (impl_->device->QueryInterface(IID_IDeckLinkStatus, st.putVoid()) != S_OK) return r;
    bool locked = false;
    if (st->GetFlag(bmdDeckLinkStatusReferenceSignalLocked, &locked) != S_OK) return r;
    r.known = true;
    r.locked = locked;
    int64_t v = 0;
    // The driver reports bmdModeUnknown when nothing is detected.
    if (st->GetInt(bmdDeckLinkStatusReferenceSignalMode, &v) == S_OK && v != 0 && v != bmdModeUnknown) {
        r.format = fourcc(uint32_t(v));
        Com<IDeckLinkDisplayModeIterator> it;
        if (impl_->input && impl_->input->GetDisplayModeIterator(it.put()) == S_OK) {
            Com<IDeckLinkDisplayMode> dm;
            while (it->Next(dm.put()) == S_OK) {
                if (dm->GetDisplayMode() != BMDDisplayMode(v)) continue;
                const char* name = nullptr;
                if (dm->GetName(&name) == S_OK) r.format = takeString(name);
                break;
            }
        }
    }
    return r;
}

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
    d.resyncs = 0;
    d.resyncWanted = false;
    if (!d.enableAndStart()) {
        error = "could not start capture (is another application capturing?)";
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
    if (d.resyncWanted && d.input && d.resyncs < kMaxResyncs) d.resync();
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
