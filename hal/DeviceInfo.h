// Backend-neutral description of a capture/playback device, as reported by a probe.
// No vendor SDK types appear here: the DekTec backend will fill the same structures.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace avsync::hal {

struct ModeSupport {
    std::string name;  // e.g. "1080i50"
    bool required = false;  // needed for the Phase 1-3 loopback milestone
    bool input8 = false;
    bool input10 = false;
    bool output8 = false;
    bool output10 = false;
};

struct ProfileInfo {
    std::string name;
    bool active = false;
};

struct DeviceInfo {
    int index = 0;
    std::string displayName;
    std::string modelName;

    std::optional<int64_t> persistentId;
    std::optional<int64_t> subDeviceIndex;
    std::optional<int64_t> numberOfSubDevices;

    bool canCapture = false;
    bool canPlayback = false;
    std::string duplex = "unknown";  // full | half | simplex | inactive | unknown
    std::vector<ProfileInfo> profiles;

    std::optional<int64_t> maxAudioChannels;
    std::optional<int64_t> minimumPrerollFrames;
    bool hasReferenceInput = false;
    bool supportsInputFormatDetection = false;
    std::vector<std::string> videoInputConnections;
    std::vector<std::string> videoOutputConnections;

    std::vector<ModeSupport> modes;

    // Live status at the moment of the probe
    std::optional<bool> inputSignalLocked;
    std::string detectedInputMode;
    std::optional<bool> referenceLocked;
    std::string referenceMode;
    std::optional<int64_t> busyFlags;
    std::optional<int64_t> pcieLinkWidth;
    std::optional<int64_t> pcieLinkSpeed;
};

struct SystemInfo {
    std::string backend;     // "decklink"
    std::string apiVersion;  // driver API version string
    std::string error;       // non-empty if the backend could not be used at all
    std::vector<DeviceInfo> devices;
};

}  // namespace avsync::hal
