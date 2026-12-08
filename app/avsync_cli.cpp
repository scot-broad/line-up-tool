// avsync_cli: command-line front end for the A/V sync and line-up tool.
// Phase 1 provides `probe`; `generate`, `measure` and `selftest` follow in Phases 2-3.

#include "hal/DeviceInfo.h"

#include "engine/patterns/FlashBeep.h"

#ifdef AVSYNC_HAVE_DECKLINK
#include "hal/decklink/DeckLinkPlayback.h"
#include "hal/decklink/DeckLinkProbe.h"
#include "hal/decklink/DuplexTest.h"
#endif

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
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

std::atomic<bool> gInterrupted{false};
extern "C" void onSignal(int) { gInterrupted = true; }

// Parses "1,2", "1-4,9" or "all" into 1-based channel numbers.
std::vector<int> parseChannels(const std::string& spec) {
    std::vector<int> out;
    if (spec == "all") {
        for (int c = 1; c <= 16; ++c) out.push_back(c);
        return out;
    }
    std::stringstream ss(spec);
    std::string part;
    while (std::getline(ss, part, ',')) {
        auto dash = part.find('-');
        if (dash == std::string::npos) {
            out.push_back(std::stoi(part));
        } else {
            int a = std::stoi(part.substr(0, dash)), b = std::stoi(part.substr(dash + 1));
            if (a > b) throw std::invalid_argument("bad channel range");
            for (int c = a; c <= b; ++c) out.push_back(c);
        }
    }
    return out;
}

#ifdef AVSYNC_HAVE_DECKLINK
int cmdGenerate(const std::vector<std::string>& args) {
    avsync::engine::FlashBeepConfig cfg;
    int device = 0;
    double seconds = 0;  // 0 = until interrupted
    try {
        for (size_t i = 0; i < args.size(); ++i) {
            const std::string& a = args[i];
            auto value = [&]() -> const std::string& {
                if (i + 1 >= args.size()) throw std::invalid_argument(a + " needs a value");
                return args[++i];
            };
            if (a == "--offset-ms") cfg.offsetMs = std::stod(value());
            else if (a == "--period") cfg.periodSeconds = std::stod(value());
            else if (a == "--level") cfg.levelDbfs = std::stod(value());
            else if (a == "--channels") cfg.burstChannels = parseChannels(value());
            else if (a == "--seconds") seconds = std::stod(value());
            else if (a == "--device") device = std::stoi(value());
            else throw std::invalid_argument("unknown option '" + a + "'");
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "generate: %s\n", e.what());
        return kExitUsage;
    }

    std::unique_ptr<avsync::engine::FlashBeep> pattern;
    try {
        pattern = std::make_unique<avsync::engine::FlashBeep>(cfg);
    } catch (const std::invalid_argument& e) {
        std::fprintf(stderr, "generate: %s\n", e.what());
        return kExitUsage;
    }

    avsync::hal::decklink::DeckLinkPlayback playback(device);
    std::string error;
    if (!playback.start(*pattern, error)) {
        std::fprintf(stderr, "generate: %s\n", error.c_str());
        return kExitNoDevice;
    }

    std::string chans;
    for (int c : cfg.burstChannels) chans += (chans.empty() ? "" : ",") + std::to_string(c);
    std::printf("Generating FlashBeep 1080i50 on %s\n", playback.name().c_str());
    std::printf("  Flash every %.2f s (%d frames); 1 kHz burst, 1 frame, %.1f dBFS on channel(s) %s\n",
                cfg.periodSeconds, pattern->periodFrames(), cfg.levelDbfs, chans.c_str());
    std::printf("  Intentional audio offset: %+.3f ms (%+lld samples)%s\n", pattern->appliedOffsetMs(),
                static_cast<long long>(pattern->offsetSamples()),
                pattern->appliedOffsetMs() > 0 ? ", audio late" : pattern->appliedOffsetMs() < 0 ? ", audio early" : "");
    std::printf("  %s. Press Ctrl+C to stop.\n\n",
                seconds > 0 ? ("Running for " + std::to_string(int(seconds)) + " s").c_str() : "Running");
    std::fflush(stdout);

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    const auto start = std::chrono::steady_clock::now();
    int lastReport = 0;
    while (!gInterrupted) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (seconds > 0 && t >= seconds) break;
        if (int(t) >= lastReport + 5) {
            lastReport = int(t);
            auto s = playback.stats();
            std::printf("  %5ds  frames out %7llu  late %llu  dropped %llu\n", lastReport,
                        static_cast<unsigned long long>(s.framesCompleted), static_cast<unsigned long long>(s.framesLate),
                        static_cast<unsigned long long>(s.framesDropped));
            std::fflush(stdout);
        }
    }
    playback.stop();
    auto s = playback.stats();
    std::printf("\nStopped. %llu frames played, %llu late, %llu dropped.\n",
                static_cast<unsigned long long>(s.framesCompleted), static_cast<unsigned long long>(s.framesLate),
                static_cast<unsigned long long>(s.framesDropped));
    return (s.framesLate || s.framesDropped) ? kExitNotReady : kExitOk;
}

int cmdDuplexTest(const std::vector<std::string>& args) {
    avsync::hal::decklink::DuplexTestOptions opts;
    bool asJson = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--json") {
            asJson = true;
        } else if ((a == "--seconds" || a == "--device") && i + 1 < args.size()) {
            try {
                if (a == "--seconds")
                    opts.seconds = std::stod(args[++i]);
                else
                    opts.deviceIndex = std::stoi(args[++i]);
            } catch (...) {
                std::fprintf(stderr, "duplex-test: bad value for %s\n", a.c_str());
                return kExitUsage;
            }
        } else {
            std::fprintf(stderr, "duplex-test: unknown option '%s'\n", a.c_str());
            return kExitUsage;
        }
    }
    if (opts.seconds < 2 || opts.seconds > 3600) {
        std::fprintf(stderr, "duplex-test: --seconds must be between 2 and 3600\n");
        return kExitUsage;
    }

    if (!asJson)
        std::fprintf(stderr, "Playing 1080i50 and capturing over the loopback for %.0f s...\n", opts.seconds);
    opts.progress = !asJson;
    auto r = avsync::hal::decklink::runDuplexTest(opts);

    if (asJson) {
        json j;
        j["device"] = r.deviceName;
        if (!r.error.empty()) j["error"] = r.error;
        j["seconds"] = r.seconds;
        j["output"] = {{"framesScheduled", r.framesScheduled}, {"framesCompleted", r.framesCompleted},
                       {"framesLate", r.framesLate}, {"framesDropped", r.framesDropped},
                       {"audioSamplesScheduled", r.audioSamplesScheduled}};
        j["video"] = {{"framesIn", r.framesIn}, {"framesNoSignal", r.framesNoSignal},
                      {"formatChanges", r.formatChanges}, {"detectedMode", r.detectedMode},
                      {"firstLockSeconds", r.firstLockSeconds}, {"framesAfterLock", r.framesAfterLock},
                      {"counterDecoded", r.counterDecoded}, {"counterInvalid", r.counterInvalid},
                      {"counterDiscontinuities", r.counterDiscontinuities}, {"fieldMismatches", r.fieldMismatches},
                      {"streamTimeDiscontinuities", r.videoTimeDiscontinuities}};
        j["audio"] = {{"packets", r.audioPackets}, {"discontinuities", r.audioDiscontinuities},
                      {"wrongSize", r.audioWrongSize}, {"minPacketSamples", r.minPacketSamples},
                      {"maxPacketSamples", r.maxPacketSamples}, {"avOffsetValid", r.avOffsetValid},
                      {"avOffsetMinSamples", r.avOffsetMinSamples}, {"avOffsetMaxSamples", r.avOffsetMaxSamples}};
        j["audio"]["levels"] = json::array();
        for (const auto& l : r.levels)
            j["audio"]["levels"].push_back(
                {{"channel", l.channel}, {"expectedDbfs", l.expectedDbfs}, {"measuredDbfs", l.measuredDbfs}});
        j["loopDelayFrames"] = r.loopDelayValid ? json{{"min", r.loopDelayMinFrames}, {"max", r.loopDelayMaxFrames}}
                                                : json(nullptr);
        j["checks"] = json::array();
        for (const auto& c : r.checks) j["checks"].push_back({{"check", c.name}, {"pass", c.pass}, {"detail", c.detail}});
        j["pass"] = r.pass;
        std::cout << j.dump(2) << '\n';
    } else if (!r.error.empty()) {
        std::printf("Error: %s\n", r.error.c_str());
    } else {
        std::printf("\nDevice: %s\n", r.deviceName.c_str());
        std::printf("\nOutput   : %llu frames completed, %llu late, %llu dropped; %.1f s of audio scheduled\n",
                    static_cast<unsigned long long>(r.framesCompleted), static_cast<unsigned long long>(r.framesLate),
                    static_cast<unsigned long long>(r.framesDropped), r.audioSamplesScheduled / 48000.0);
        std::printf("Input    : %llu frames (%llu without signal), detected %s\n",
                    static_cast<unsigned long long>(r.framesIn), static_cast<unsigned long long>(r.framesNoSignal),
                    r.detectedMode.empty() ? "nothing" : r.detectedMode.c_str());
        if (r.loopDelayValid)
            std::printf("Loop delay (approximate, software-sampled): %d to %d frames\n", r.loopDelayMinFrames,
                        r.loopDelayMaxFrames);
        if (r.avOffsetValid)
            std::printf("Audio packet time - video stream time: %lld to %lld samples\n",
                        static_cast<long long>(r.avOffsetMinSamples), static_cast<long long>(r.avOffsetMaxSamples));
        if (!r.levels.empty()) {
            std::printf("\n  Ch  expected  measured  error\n");
            for (const auto& l : r.levels)
                std::printf("  %2d  %6.2f    %6.2f    %+5.2f dB\n", l.channel, l.expectedDbfs, l.measuredDbfs,
                            l.measuredDbfs - l.expectedDbfs);
            std::printf("  (dBFS, sine-peak referenced)\n");
        }
        std::printf("\nChecks\n");
        for (const auto& c : r.checks)
            std::printf("  [%s] %s - %s\n", c.pass ? "PASS" : "FAIL", c.name.c_str(), c.detail.c_str());
        std::printf("\nResult: %s\n", r.pass ? "PASS" : "FAIL");
    }
    if (!r.error.empty()) return kExitNoDevice;
    return r.pass ? kExitOk : kExitNotReady;
}
#endif

void usage() {
    std::fprintf(stderr,
                 "Usage: avsync_cli <command> [options]\n"
                 "\n"
                 "Commands:\n"
                 "  probe [--json]   Report devices, capabilities and live input/reference status.\n"
                 "                   Read-only: opens no streams and changes no settings.\n"
                 "  duplex-test [--seconds N] [--device N] [--json]\n"
                 "                   Needs an SDI cable from the card's output to its input.\n"
                 "                   Plays 1080i50 with a frame counter and 16 channels of 1 kHz tone\n"
                 "                   (ch n at -(17+n) dBFS) while capturing, and checks the loop.\n"
                 "                   Default 10 s.\n"
                 "  generate [--offset-ms X] [--period S] [--level DBFS] [--channels LIST]\n"
                 "           [--seconds N] [--device N]\n"
                 "                   Play the FlashBeep pattern: a white frame every S seconds\n"
                 "                   (default 2) with a one-frame 1 kHz burst at DBFS (default -18)\n"
                 "                   on LIST (e.g. 1,2 or 1-16 or all; default 1,2). X shifts the\n"
                 "                   audio, in ms; positive = audio late. Runs until Ctrl+C unless\n"
                 "                   --seconds is given.\n"
                 "\n"
                 "Exit status: 0 pass/ready, 1 no device or driver, 2 a check failed, 64 usage error.\n");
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
#ifdef AVSYNC_HAVE_DECKLINK
    if (cmd == "duplex-test") return cmdDuplexTest(args);
    if (cmd == "generate") return cmdGenerate(args);
#endif
    std::fprintf(stderr, "Unknown command '%s'\n\n", cmd.c_str());
    usage();
    return kExitUsage;
}
