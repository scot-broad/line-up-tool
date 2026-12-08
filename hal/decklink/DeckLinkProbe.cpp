// DeckLink implementation of the read-only device probe.
// Every call here was checked against the DeckLink SDK 16.6 Linux headers.

#include "hal/decklink/DeckLinkProbe.h"

#include <DeckLinkAPI.h>

#include <cstdlib>
#include <string>
#include <utility>

namespace avsync::hal::decklink {
namespace {

// Minimal owning pointer for DeckLink COM-style interfaces.
template <class T>
class Com {
public:
    Com() = default;
    explicit Com(T* p) : p_(p) {}
    ~Com() { reset(); }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    Com(Com&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}

    T* get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    T** put() { reset(); return &p_; }
    void** putVoid() { return reinterpret_cast<void**>(put()); }
    void reset() {
        if (p_) {
            p_->Release();
            p_ = nullptr;
        }
    }

private:
    T* p_ = nullptr;
};

// On Linux the SDK returns strings allocated with malloc; the caller frees them.
std::string take(const char* s) {
    if (!s) return {};
    std::string out(s);
    std::free(const_cast<char*>(s));
    return out;
}

std::string fourcc(uint32_t v) {
    std::string s;
    for (int shift = 24; shift >= 0; shift -= 8) {
        char c = static_cast<char>((v >> shift) & 0xFF);
        s += (c >= 32 && c < 127) ? c : '?';
    }
    return s;
}

std::string duplexName(int64_t v) {
    switch (static_cast<BMDDuplexMode>(v)) {
        case bmdDuplexFull: return "full";
        case bmdDuplexHalf: return "half";
        case bmdDuplexSimplex: return "simplex";
        case bmdDuplexInactive: return "inactive";
        default: return "unknown (" + fourcc(static_cast<uint32_t>(v)) + ")";
    }
}

std::string profileName(int64_t v) {
    switch (static_cast<BMDProfileID>(v)) {
        case bmdProfileOneSubDeviceFullDuplex: return "one sub-device, full duplex";
        case bmdProfileOneSubDeviceHalfDuplex: return "one sub-device, half duplex";
        case bmdProfileTwoSubDevicesFullDuplex: return "two sub-devices, full duplex";
        case bmdProfileTwoSubDevicesHalfDuplex: return "two sub-devices, half duplex";
        case bmdProfileFourSubDevicesHalfDuplex: return "four sub-devices, half duplex";
        default: return "unknown (" + fourcc(static_cast<uint32_t>(v)) + ")";
    }
}

std::vector<std::string> connectionNames(int64_t bits) {
    std::vector<std::string> out;
    if (bits & bmdVideoConnectionSDI) out.emplace_back("SDI");
    if (bits & bmdVideoConnectionHDMI) out.emplace_back("HDMI");
    if (bits & bmdVideoConnectionOpticalSDI) out.emplace_back("optical SDI");
    if (bits & bmdVideoConnectionComponent) out.emplace_back("component");
    if (bits & bmdVideoConnectionComposite) out.emplace_back("composite");
    if (bits & bmdVideoConnectionSVideo) out.emplace_back("S-Video");
    return out;
}

struct ModeQuery {
    BMDDisplayMode mode;
    const char* name;
    bool required;
};

// 1080i50 is the milestone format; the others are informational.
constexpr ModeQuery kModes[] = {
    {bmdModeHD1080i50, "1080i50", true},
    {bmdModeHD1080p25, "1080p25", false},
    {bmdModeHD720p50, "720p50", false},
    {bmdModeHD1080i5994, "1080i59.94", false},
    {bmdModePAL, "625i50 (PAL)", false},
};

bool inputSupports(IDeckLinkInput* in, BMDDisplayMode mode, BMDPixelFormat fmt) {
    if (!in) return false;
    bool supported = false;
    BMDDisplayMode actual = 0;
    HRESULT hr = in->DoesSupportVideoMode(bmdVideoConnectionSDI, mode, fmt, bmdNoVideoInputConversion,
                                          bmdSupportedVideoModeDefault, &actual, &supported);
    return hr == S_OK && supported;
}

bool outputSupports(IDeckLinkOutput* out, BMDDisplayMode mode, BMDPixelFormat fmt) {
    if (!out) return false;
    bool supported = false;
    BMDDisplayMode actual = 0;
    HRESULT hr = out->DoesSupportVideoMode(bmdVideoConnectionSDI, mode, fmt, bmdNoVideoOutputConversion,
                                           bmdSupportedVideoModeDefault, &actual, &supported);
    return hr == S_OK && supported;
}

std::string modeName(IDeckLinkInput* in, BMDDisplayMode mode) {
    if (in) {
        Com<IDeckLinkDisplayModeIterator> it;
        if (in->GetDisplayModeIterator(it.put()) == S_OK) {
            Com<IDeckLinkDisplayMode> dm;
            while (it->Next(dm.put()) == S_OK) {
                if (dm->GetDisplayMode() == mode) {
                    const char* name = nullptr;
                    if (dm->GetName(&name) == S_OK) return take(name);
                }
            }
        }
    }
    return fourcc(mode);
}

std::optional<int64_t> getInt(IDeckLinkProfileAttributes* a, BMDDeckLinkAttributeID id) {
    int64_t v = 0;
    if (a && a->GetInt(id, &v) == S_OK) return v;
    return std::nullopt;
}

bool getFlag(IDeckLinkProfileAttributes* a, BMDDeckLinkAttributeID id) {
    bool v = false;
    return a && a->GetFlag(id, &v) == S_OK && v;
}

void readProfiles(IDeckLink* dl, DeviceInfo& info) {
    Com<IDeckLinkProfileManager> mgr;
    if (dl->QueryInterface(IID_IDeckLinkProfileManager, mgr.putVoid()) != S_OK) return;  // single-profile device
    Com<IDeckLinkProfileIterator> it;
    if (mgr->GetProfiles(it.put()) != S_OK) return;
    Com<IDeckLinkProfile> profile;
    while (it->Next(profile.put()) == S_OK) {
        ProfileInfo p;
        Com<IDeckLinkProfileAttributes> pa;
        if (profile->QueryInterface(IID_IDeckLinkProfileAttributes, pa.putVoid()) == S_OK) {
            if (auto id = getInt(pa.get(), BMDDeckLinkProfileID)) p.name = profileName(*id);
        }
        bool active = false;
        if (profile->IsActive(&active) == S_OK) p.active = active;
        info.profiles.push_back(std::move(p));
    }
}

void readStatus(IDeckLink* dl, IDeckLinkInput* in, DeviceInfo& info) {
    Com<IDeckLinkStatus> st;
    if (dl->QueryInterface(IID_IDeckLinkStatus, st.putVoid()) != S_OK) return;
    bool flag = false;
    int64_t v = 0;
    if (st->GetFlag(bmdDeckLinkStatusVideoInputSignalLocked, &flag) == S_OK) info.inputSignalLocked = flag;
    // The driver reports bmdModeUnknown ('iunk') when nothing is detected.
    if (st->GetInt(bmdDeckLinkStatusDetectedVideoInputMode, &v) == S_OK && v != 0 && v != bmdModeUnknown)
        info.detectedInputMode = modeName(in, static_cast<BMDDisplayMode>(v));
    if (st->GetFlag(bmdDeckLinkStatusReferenceSignalLocked, &flag) == S_OK) info.referenceLocked = flag;
    if (st->GetInt(bmdDeckLinkStatusReferenceSignalMode, &v) == S_OK && v != 0 && v != bmdModeUnknown)
        info.referenceMode = modeName(in, static_cast<BMDDisplayMode>(v));
    if (st->GetInt(bmdDeckLinkStatusBusy, &v) == S_OK) info.busyFlags = v;
    if (st->GetInt(bmdDeckLinkStatusPCIExpressLinkWidth, &v) == S_OK) info.pcieLinkWidth = v;
    if (st->GetInt(bmdDeckLinkStatusPCIExpressLinkSpeed, &v) == S_OK) info.pcieLinkSpeed = v;
}

}  // namespace

SystemInfo probe() {
    SystemInfo sys;
    sys.backend = "decklink";

    Com<IDeckLinkAPIInformation> api(CreateDeckLinkAPIInformationInstance());
    if (!api) {
        sys.error = "DeckLink driver library not found (is Desktop Video installed?)";
        return sys;
    }
    const char* ver = nullptr;
    if (api->GetString(BMDDeckLinkAPIVersion, &ver) == S_OK) sys.apiVersion = take(ver);

    Com<IDeckLinkIterator> iter(CreateDeckLinkIteratorInstance());
    if (!iter) {
        sys.error = "Could not create DeckLink iterator";
        return sys;
    }

    Com<IDeckLink> dl;
    int index = 0;
    while (iter->Next(dl.put()) == S_OK) {
        DeviceInfo info;
        info.index = index++;

        const char* s = nullptr;
        if (dl->GetDisplayName(&s) == S_OK) info.displayName = take(s);
        s = nullptr;
        if (dl->GetModelName(&s) == S_OK) info.modelName = take(s);

        Com<IDeckLinkProfileAttributes> attr;
        dl->QueryInterface(IID_IDeckLinkProfileAttributes, attr.putVoid());
        if (attr) {
            info.persistentId = getInt(attr.get(), BMDDeckLinkPersistentID);
            info.subDeviceIndex = getInt(attr.get(), BMDDeckLinkSubDeviceIndex);
            info.numberOfSubDevices = getInt(attr.get(), BMDDeckLinkNumberOfSubDevices);
            if (auto io = getInt(attr.get(), BMDDeckLinkVideoIOSupport)) {
                info.canCapture = (*io & bmdDeviceSupportsCapture) != 0;
                info.canPlayback = (*io & bmdDeviceSupportsPlayback) != 0;
            }
            if (auto d = getInt(attr.get(), BMDDeckLinkDuplex)) info.duplex = duplexName(*d);
            info.maxAudioChannels = getInt(attr.get(), BMDDeckLinkMaximumAudioChannels);
            info.minimumPrerollFrames = getInt(attr.get(), BMDDeckLinkMinimumPrerollFrames);
            info.hasReferenceInput = getFlag(attr.get(), BMDDeckLinkHasReferenceInput);
            info.supportsInputFormatDetection = getFlag(attr.get(), BMDDeckLinkSupportsInputFormatDetection);
            if (auto c = getInt(attr.get(), BMDDeckLinkVideoInputConnections))
                info.videoInputConnections = connectionNames(*c);
            if (auto c = getInt(attr.get(), BMDDeckLinkVideoOutputConnections))
                info.videoOutputConnections = connectionNames(*c);
        }

        readProfiles(dl.get(), info);

        // Querying these interfaces does not open a stream.
        Com<IDeckLinkInput> in;
        Com<IDeckLinkOutput> out;
        if (info.canCapture) dl->QueryInterface(IID_IDeckLinkInput, in.putVoid());
        if (info.canPlayback) dl->QueryInterface(IID_IDeckLinkOutput, out.putVoid());

        for (const auto& q : kModes) {
            ModeSupport m;
            m.name = q.name;
            m.required = q.required;
            m.input8 = inputSupports(in.get(), q.mode, bmdFormat8BitYUV);
            m.input10 = inputSupports(in.get(), q.mode, bmdFormat10BitYUV);
            m.output8 = outputSupports(out.get(), q.mode, bmdFormat8BitYUV);
            m.output10 = outputSupports(out.get(), q.mode, bmdFormat10BitYUV);
            info.modes.push_back(std::move(m));
        }

        readStatus(dl.get(), in.get(), info);
        sys.devices.push_back(std::move(info));
    }
    return sys;
}

}  // namespace avsync::hal::decklink
