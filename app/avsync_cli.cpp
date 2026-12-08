// avsync_cli: command-line front end for the A/V sync and line-up tool.
// Phase 1 provides `probe`; `generate`, `measure` and `selftest` follow in Phases 2-3.

#include "hal/DeviceInfo.h"

#ifdef AVSYNC_HAVE_DECKLINK
#include "hal/decklink/DeckLinkProbe.h"
#endif

#include <nlohmann/json.hpp>

#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

using avsync::hal::DeviceInfo;
using avsync::hal::SystemInfo;
using nlohmann::json;

namespace {

constexpr int kExitOk = 0;
constexpr int kExitNoDevice = 1;
constexpr int kExitNotReady = 2;
constexpr int kExitUsage = 64;

const char* yesNo(bool b) { return b ? "yes" : "no"; }

std::string joinOrNone(const std::vector<std::string>& v) {
    if (v.empty()) return "none reported";
    std::string s;
    for (size_t i = 0; i < v.size(); ++i) s += (i ? ", " : "") + v[i];
    return s;
}

template <class T>
std::string optStr(const std::optional<T>& v) {
    return v ? std::to_string(*v) : std::string("not reported");
}

struct Check {
    std::string name;
    bool pass;
    std::string detail;
};

// What the Phase 1-3 loopback milestone needs from a device.
std::vector<Check> readiness(const DeviceInfo& d) {
    std::vector<Check> c;
    const avsync::hal::ModeSupport* m1080i50 = nullptr;
    for (const auto& m : d.modes)
        if (m.name == "1080i50") m1080i50 = &m;
    c.push_back({"1080i50 capture, 8-bit YUV, SDI", m1080i50 && m1080i50->input8, ""});
    c.push_back({"1080i50 playback, 8-bit YUV, SDI", m1080i50 && m1080i50->output8, ""});
    c.push_back({"Full duplex (simultaneous capture and playback)", d.duplex == "full", "duplex mode: " + d.duplex});
    bool enoughAudio = d.maxAudioChannels && *d.maxAudioChannels >= 2;
    c.push_back({"Embedded audio channels (at least 2)", enoughAudio,
                 "maximum: " + optStr(d.maxAudioChannels) + (d.maxAudioChannels && *d.maxAudioChannels < 16
                                                                ? " (fewer than the 16 the plan assumes)"
                                                                : "")});
    return c;
}

void printHuman(const SystemInfo& sys) {
    std::printf("Backend          : %s\n", sys.backend.c_str());
    std::printf("Driver API       : %s\n", sys.apiVersion.empty() ? "unknown" : sys.apiVersion.c_str());
    if (!sys.error.empty()) {
        std::printf("Error            : %s\n", sys.error.c_str());
        return;
    }
    std::printf("Devices found    : %zu\n", sys.devices.size());

    for (const auto& d : sys.devices) {
        std::printf("\n=== Device %d: %s\n", d.index, d.displayName.c_str());
        std::printf("  Model                    : %s\n", d.modelName.c_str());
        std::printf("  Persistent ID            : %s\n", optStr(d.persistentId).c_str());
        std::printf("  Sub-device               : %s of %s\n", optStr(d.subDeviceIndex).c_str(),
                    optStr(d.numberOfSubDevices).c_str());
        std::printf("  Capture / playback       : %s / %s\n", yesNo(d.canCapture), yesNo(d.canPlayback));
        std::printf("  Duplex mode              : %s\n", d.duplex.c_str());
        if (d.profiles.empty()) {
            std::printf("  Profiles                 : single fixed profile\n");
        } else {
            for (size_t i = 0; i < d.profiles.size(); ++i)
                std::printf("  %-25s: %s%s\n", i == 0 ? "Profiles" : "", d.profiles[i].name.c_str(),
                            d.profiles[i].active ? "  (active)" : "");
        }
        std::printf("  Max embedded audio ch.   : %s\n", optStr(d.maxAudioChannels).c_str());
        std::printf("  Minimum preroll frames   : %s\n", optStr(d.minimumPrerollFrames).c_str());
        std::printf("  Reference input          : %s\n", yesNo(d.hasReferenceInput));
        std::printf("  Input format detection   : %s\n", yesNo(d.supportsInputFormatDetection));
        std::printf("  Video inputs             : %s\n", joinOrNone(d.videoInputConnections).c_str());
        std::printf("  Video outputs            : %s\n", joinOrNone(d.videoOutputConnections).c_str());

        std::printf("\n  SDI mode support           input 8/10-bit    output 8/10-bit\n");
        for (const auto& m : d.modes)
            std::printf("    %-14s%s          %-3s / %-3s         %-3s / %-3s\n", m.name.c_str(),
                        m.required ? "*" : " ", yesNo(m.input8), yesNo(m.input10), yesNo(m.output8),
                        yesNo(m.output10));
        std::printf("    (* needed for the loopback milestone)\n");

        std::printf("\n  Live status\n");
        if (d.inputSignalLocked)
            std::printf("    SDI input              : %s%s%s\n", *d.inputSignalLocked ? "signal locked" : "no signal",
                        d.detectedInputMode.empty() ? "" : ", detected ",
                        d.detectedInputMode.c_str());
        else
            std::printf("    SDI input              : not reported\n");
        if (d.referenceLocked)
            std::printf("    Reference              : %s%s%s\n", *d.referenceLocked ? "locked" : "not locked",
                        d.referenceMode.empty() ? "" : ", ", d.referenceMode.c_str());
        else
            std::printf("    Reference              : not reported\n");
        if (d.busyFlags) std::printf("    In use by another app  : %s\n", *d.busyFlags ? "yes" : "no");
        if (d.pcieLinkWidth)
            std::printf("    PCIe link              : x%lld, gen %s\n", static_cast<long long>(*d.pcieLinkWidth),
                        optStr(d.pcieLinkSpeed).c_str());

        std::printf("\n  Loopback milestone readiness\n");
        for (const auto& c : readiness(d))
            std::printf("    [%s] %s%s%s\n", c.pass ? "PASS" : "FAIL", c.name.c_str(), c.detail.empty() ? "" : " - ",
                        c.detail.c_str());
    }
}

json toJson(const SystemInfo& sys) {
    json j;
    j["backend"] = sys.backend;
    j["apiVersion"] = sys.apiVersion;
    if (!sys.error.empty()) j["error"] = sys.error;
    j["devices"] = json::array();
    auto opt = [](const auto& v) { return v ? json(*v) : json(nullptr); };
    for (const auto& d : sys.devices) {
        json dj;
        dj["index"] = d.index;
        dj["displayName"] = d.displayName;
        dj["modelName"] = d.modelName;
        dj["persistentId"] = opt(d.persistentId);
        dj["subDeviceIndex"] = opt(d.subDeviceIndex);
        dj["numberOfSubDevices"] = opt(d.numberOfSubDevices);
        dj["canCapture"] = d.canCapture;
        dj["canPlayback"] = d.canPlayback;
        dj["duplex"] = d.duplex;
        dj["profiles"] = json::array();
        for (const auto& p : d.profiles) dj["profiles"].push_back({{"name", p.name}, {"active", p.active}});
        dj["maxAudioChannels"] = opt(d.maxAudioChannels);
        dj["minimumPrerollFrames"] = opt(d.minimumPrerollFrames);
        dj["hasReferenceInput"] = d.hasReferenceInput;
        dj["supportsInputFormatDetection"] = d.supportsInputFormatDetection;
        dj["videoInputConnections"] = d.videoInputConnections;
        dj["videoOutputConnections"] = d.videoOutputConnections;
        dj["modes"] = json::array();
        for (const auto& m : d.modes)
            dj["modes"].push_back({{"name", m.name},
                                   {"required", m.required},
                                   {"input8", m.input8},
                                   {"input10", m.input10},
                                   {"output8", m.output8},
                                   {"output10", m.output10}});
        dj["status"] = {{"inputSignalLocked", opt(d.inputSignalLocked)},
                        {"detectedInputMode", d.detectedInputMode},
                        {"referenceLocked", opt(d.referenceLocked)},
                        {"referenceMode", d.referenceMode},
                        {"busyFlags", opt(d.busyFlags)},
                        {"pcieLinkWidth", opt(d.pcieLinkWidth)},
                        {"pcieLinkSpeed", opt(d.pcieLinkSpeed)}};
        dj["readiness"] = json::array();
        for (const auto& c : readiness(d))
            dj["readiness"].push_back({{"check", c.name}, {"pass", c.pass}, {"detail", c.detail}});
        j["devices"].push_back(dj);
    }
    return j;
}

int cmdProbe(const std::vector<std::string>& args) {
    bool asJson = false;
    for (const auto& a : args) {
        if (a == "--json") {
            asJson = true;
        } else {
            std::fprintf(stderr, "probe: unknown option '%s'\n", a.c_str());
            return kExitUsage;
        }
    }

#ifdef AVSYNC_HAVE_DECKLINK
    SystemInfo sys = avsync::hal::decklink::probe();
#else
    SystemInfo sys;
    sys.backend = "none";
    sys.error = "This build has no hardware backend (configure with -DDECKLINK_SDK_DIR=...)";
#endif

    if (asJson)
        std::cout << toJson(sys).dump(2) << '\n';
    else
        printHuman(sys);

    if (!sys.error.empty() || sys.devices.empty()) return kExitNoDevice;
    for (const auto& d : sys.devices) {
        bool ok = true;
        for (const auto& c : readiness(d)) ok = ok && c.pass;
        if (ok) return kExitOk;  // at least one device can run the loopback milestone
    }
    return kExitNotReady;
}

void usage() {
    std::fprintf(stderr,
                 "Usage: avsync_cli <command> [options]\n"
                 "\n"
                 "Commands:\n"
                 "  probe [--json]   Report devices, capabilities and live input/reference status.\n"
                 "                   Read-only: opens no streams and changes no settings.\n"
                 "\n"
                 "Exit status for probe: 0 ready for loopback, 1 no device or driver,\n"
                 "                       2 device found but a readiness check failed.\n");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || std::string(argv[1]) == "-h" || std::string(argv[1]) == "--help") {
        usage();
        return argc < 2 ? kExitUsage : kExitOk;
    }
    std::string cmd = argv[1];
    std::vector<std::string> args(argv + 2, argv + argc);
    if (cmd == "probe") return cmdProbe(args);
    std::fprintf(stderr, "Unknown command '%s'\n\n", cmd.c_str());
    usage();
    return kExitUsage;
}
