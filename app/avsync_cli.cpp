// avsync_cli: command-line front end for the A/V sync and line-up tool.
// Commands: probe, duplex-test, generate, measure, selftest, loopback-study (see usage()).

#include "hal/DeviceInfo.h"

#include "engine/Measurement.h"
#include "engine/patterns/ClipSource.h"
#include "engine/patterns/FlashBeep.h"

#ifdef AVSYNC_HAVE_DECKLINK
#include "hal/decklink/DeckLinkCapture.h"
#include "hal/decklink/DeckLinkPlayback.h"
#include "hal/decklink/DeckLinkProbe.h"
#include "hal/decklink/DuplexTest.h"
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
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
    avsync::engine::ClipConfig clip;
    int device = 0;
    double seconds = 0;  // 0 = until interrupted
    try {
        for (size_t i = 0; i < args.size(); ++i) {
            const std::string& a = args[i];
            auto value = [&]() -> const std::string& {
                if (i + 1 >= args.size()) throw std::invalid_argument(a + " needs a value");
                return args[++i];
            };
            if (a == "--offset-ms") cfg.offsetMs = clip.offsetMs = std::stod(value());
            else if (a == "--period") cfg.periodSeconds = std::stod(value());
            else if (a == "--level") cfg.levelDbfs = std::stod(value());
            else if (a == "--channels") cfg.burstChannels = parseChannels(value());
            else if (a == "--clip") clip.prefix = value();
            else if (a == "--pairs") clip.pairs = parseChannels(value());
            else if (a == "--seconds") seconds = std::stod(value());
            else if (a == "--device") device = std::stoi(value());
            else throw std::invalid_argument("unknown option '" + a + "'");
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "generate: %s\n", e.what());
        return kExitUsage;
    }

    std::unique_ptr<avsync::hal::IPlaybackSource> clipSource;
    std::unique_ptr<avsync::engine::FlashBeep> pattern;
    try {
        if (!clip.prefix.empty()) {
            auto c = std::make_unique<avsync::engine::ClipSource>(clip);
            std::printf("Playing clip %s (%d frames, looped) on pair(s)", clip.prefix.c_str(), c->frames());
            for (int p : clip.pairs) std::printf(" %d", p);
            std::printf("; audio offset %+.3f ms\n", c->appliedOffsetMs());
            clipSource = std::move(c);
        } else {
            pattern = std::make_unique<avsync::engine::FlashBeep>(cfg);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "generate: %s\n", e.what());
        return kExitUsage;
    }

    avsync::hal::decklink::DeckLinkPlayback playback(device);
    std::string error;
    if (!playback.start(clipSource ? *clipSource : static_cast<avsync::hal::IPlaybackSource&>(*pattern), error)) {
        std::fprintf(stderr, "generate: %s\n", error.c_str());
        return kExitNoDevice;
    }

    std::string chans;
    for (int c : cfg.burstChannels) chans += (chans.empty() ? "" : ",") + std::to_string(c);
    if (pattern) {
    std::printf("Generating FlashBeep 1080i50 on %s\n", playback.name().c_str());
    std::printf("  Flash every %.2f s (%d frames); 1 kHz burst, 1 frame, %.1f dBFS on channel(s) %s\n",
                cfg.periodSeconds, pattern->periodFrames(), cfg.levelDbfs, chans.c_str());
    std::printf("  Intentional audio offset: %+.3f ms (%+lld samples)%s\n", pattern->appliedOffsetMs(),
                static_cast<long long>(pattern->offsetSamples()),
                pattern->appliedOffsetMs() > 0 ? ", audio late" : pattern->appliedOffsetMs() < 0 ? ", audio early" : "");
    }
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

// ---- measure / selftest -----------------------------------------------------

using avsync::engine::ChannelState;
using avsync::engine::ChannelStatus;
using avsync::engine::GlobalState;
using avsync::engine::Measurement;
using avsync::engine::MeasurementConfig;
using avsync::engine::MeasurementStatus;

std::string channelSummary(const ChannelStatus& c) {
    char b[160];
    if (c.valueMs)
        std::snprintf(b, sizeof b, "ch%-2d %-9s %+8.2f ms (%+5.2f fr) sd %.2f n %d", c.channel,
                      avsync::engine::toString(c.state), *c.valueMs, *c.valueMs / 40.0, c.stdMs, c.count);
    else
        std::snprintf(b, sizeof b, "ch%-2d %-9s %s", c.channel, avsync::engine::toString(c.state),
                      c.state == ChannelState::NoTone ? c.lastProblem.c_str() : "");
    return b;
}

void printStatusLine(const MeasurementStatus& s, double wallSeconds) {
    std::printf("%6.1fs  %-15s", wallSeconds, avsync::engine::toString(s.state));
    if (s.state == GlobalState::Measuring)
        std::printf(" period %s", s.periodKnown ? (std::to_string(int(std::lround(s.periodMs))) + " ms").c_str() : "?");
    std::printf("\n");
    if (s.state == GlobalState::Measuring)
        for (const auto& c : s.channels) std::printf("          %s\n", channelSummary(c).c_str());
    std::fflush(stdout);
}

// Feeds the next captured frame (or a timeout) into the measurement.
void pump(avsync::hal::ICaptureDevice& cap, Measurement& m, avsync::hal::CapturedFrame& f) {
    if (cap.next(f, 200))
        m.feed(f);
    else
        m.noFrame(cap.wrongFormat());
}

int cmdMeasure(const std::vector<std::string>& args) {
    MeasurementConfig mc;
    int device = 0;
    double seconds = 0;
    bool verbose = false;
    try {
        for (size_t i = 0; i < args.size(); ++i) {
            const std::string& a = args[i];
            auto value = [&]() -> const std::string& {
                if (i + 1 >= args.size()) throw std::invalid_argument(a + " needs a value");
                return args[++i];
            };
            if (a == "--channels") mc.channels = parseChannels(value());
            else if (a == "--seconds") seconds = std::stod(value());
            else if (a == "--device") device = std::stoi(value());
            else if (a == "--verbose") verbose = true;
            else throw std::invalid_argument("unknown option '" + a + "'");
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "measure: %s\n", e.what());
        return kExitUsage;
    }

    std::unique_ptr<Measurement> m;
    try {
        m = std::make_unique<Measurement>(mc);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "measure: %s\n", e.what());
        return kExitUsage;
    }
    avsync::hal::decklink::DeckLinkCapture cap(device);
    std::string error;
    if (!cap.start(error)) {
        std::fprintf(stderr, "measure: %s\n", error.c_str());
        return kExitNoDevice;
    }
    std::printf("Measuring on %s (raw readings: burst onset - flash; positive = audio late)\n", cap.name().c_str());
    std::printf("Press Ctrl+C to stop.\n\n");

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    auto frame = std::make_unique<avsync::hal::CapturedFrame>();
    const auto start = std::chrono::steady_clock::now();
    double lastPrint = -1;
    while (!gInterrupted) {
        pump(cap, *m, *frame);
        for (const auto& e : m->takeEvents()) {
            if (!verbose) continue;
            using K = avsync::engine::ChannelOutcome::Kind;
            if (e.outcome.kind == K::Reading)
                std::printf("          flash %.3f s  ch%d  %+8.3f ms  level %.1f dBFS  SNR %.0f dB  %s\n",
                            e.flashTime / 48000.0, e.channel, e.outcome.rawMs, e.outcome.tone.levelDbfs,
                            e.outcome.tone.snrDb, e.outcome.tone.polarity < 0 ? "INVERTED" : "");
            else
                std::printf("          flash %.3f s  ch%d  %s\n", e.flashTime / 48000.0, e.channel,
                            e.outcome.detail.c_str());
        }
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (seconds > 0 && t >= seconds) break;
        if (t - lastPrint >= 1.0) {
            lastPrint = t;
            printStatusLine(m->status(), t);
        }
    }
    cap.stop();
    if (cap.timestampResyncs())
        std::printf("Note: input restarted %d time(s) to clear bad driver audio timestamps (see docs/loopback-baseline.md).\n",
                    cap.timestampResyncs());

    auto s = m->status();
    std::printf("\nSummary: %s; %llu flashes, %llu malformed, %llu discontinuities, %llu resets\n",
                avsync::engine::toString(s.state), static_cast<unsigned long long>(s.flashes),
                static_cast<unsigned long long>(s.malformedFlashes), static_cast<unsigned long long>(s.discontinuities),
                static_cast<unsigned long long>(s.resets));
    for (const auto& c : s.channels) {
        std::printf("  %s\n", channelSummary(c).c_str());
        if (c.count)
            std::printf("       %s: min %+.2f  max %+.2f  mean %+.3f ms; level %.1f dBFS, SNR %.0f dB, %.1f Hz, polarity %s, "
                        "confidence %.0f%%%s\n",
                        c.pattern.c_str(), c.minMs, c.maxMs, c.meanMs, c.levelDbfs, c.snrDb, c.frequencyHz,
                        c.polarity < 0 ? "inverted" : "normal", 100 * c.confidence,
                        c.driftMsPerMin ? (", drift " + std::to_string(*c.driftMsPerMin) + " ms/min").c_str() : "");
    }
    bool locked = s.state == GlobalState::Measuring;
    for (const auto& c : s.channels) locked = locked && c.state == ChannelState::Locked;
    return locked ? kExitOk : kExitNotReady;
}

struct OffsetResult {
    double requestedMs = 0, appliedMs = 0;
    bool locked = false;
    double lockSeconds = 0;
    std::map<int, std::vector<double>> readings;  // channel -> raw ms
};

double mean(const std::vector<double>& v) {
    double s = 0;
    for (double x : v) s += x;
    return v.empty() ? 0 : s / v.size();
}
double stddev(const std::vector<double>& v) {
    if (v.size() < 2) return 0;
    double m = mean(v), s = 0;
    for (double x : v) s += (x - m) * (x - m);
    return std::sqrt(s / (v.size() - 1));
}

int cmdSelftest(const std::vector<std::string>& args) {
    std::vector<double> offsets{0, 10, -10, 20, -20, 40, -40, 100, -100};
    std::vector<int> channels;
    for (int c = 1; c <= 16; ++c) channels.push_back(c);
    int device = 0, wanted = 10;
    double timeout = 60;
    try {
        for (size_t i = 0; i < args.size(); ++i) {
            const std::string& a = args[i];
            auto value = [&]() -> const std::string& {
                if (i + 1 >= args.size()) throw std::invalid_argument(a + " needs a value");
                return args[++i];
            };
            if (a == "--offsets") {
                offsets.clear();
                std::stringstream ss(value());
                std::string part;
                while (std::getline(ss, part, ',')) offsets.push_back(std::stod(part));
            } else if (a == "--channels") channels = parseChannels(value());
            else if (a == "--readings") wanted = std::stoi(value());
            else if (a == "--timeout") timeout = std::stod(value());
            else if (a == "--device") device = std::stoi(value());
            else throw std::invalid_argument("unknown option '" + a + "'");
        }
        if (offsets.empty() || wanted < 3) throw std::invalid_argument("need offsets and at least 3 readings");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "selftest: %s\n", e.what());
        return kExitUsage;
    }

    MeasurementConfig mc;
    mc.channels = channels;
    Measurement m(mc);
    avsync::hal::decklink::DeckLinkCapture cap(device);
    std::string error;
    if (!cap.start(error)) {
        std::fprintf(stderr, "selftest: %s\n", error.c_str());
        return kExitNoDevice;
    }
    std::printf("Loopback self-test on %s: FlashBeep out, measured back in.\n", cap.name().c_str());
    std::printf("Needs an SDI cable from the output to the input. %zu offsets x %d readings on %zu channel(s).\n\n",
                offsets.size(), wanted, channels.size());
    std::fflush(stdout);
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    auto frame = std::make_unique<avsync::hal::CapturedFrame>();
    std::vector<OffsetResult> results;
    for (double off : offsets) {
        if (gInterrupted) break;
        OffsetResult r;
        r.requestedMs = off;
        avsync::engine::FlashBeepConfig gc;
        gc.offsetMs = off;
        gc.burstChannels = channels;
        std::unique_ptr<avsync::engine::FlashBeep> pattern;
        try {
            pattern = std::make_unique<avsync::engine::FlashBeep>(gc);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "selftest: offset %g: %s\n", off, e.what());
            return kExitUsage;
        }
        r.appliedMs = pattern->appliedOffsetMs();
        avsync::hal::decklink::DeckLinkPlayback playback(device);
        if (!playback.start(*pattern, error)) {
            std::fprintf(stderr, "selftest: %s\n", error.c_str());
            return kExitNoDevice;
        }

        // Let the old signal drain, then start clean.
        const auto t0 = std::chrono::steady_clock::now();
        auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
        while (elapsed() < 0.5) pump(cap, m, *frame);
        m.reset();
        m.takeEvents();

        std::printf("Offset %+7.2f ms: ", off);
        std::fflush(stdout);
        bool done = false;
        while (!done && !gInterrupted && elapsed() < timeout) {
            pump(cap, m, *frame);
            auto events = m.takeEvents();
            const auto s = m.status();
            bool allLocked = s.state == GlobalState::Measuring;
            for (const auto& c : s.channels) allLocked = allLocked && c.state == ChannelState::Locked;
            if (allLocked && !r.locked) {
                r.locked = true;
                r.lockSeconds = elapsed();
                std::printf("locked after %.1f s, collecting", r.lockSeconds);
                std::fflush(stdout);
                continue;  // count readings from the next flash on
            }
            if (!r.locked) continue;
            for (const auto& e : events)
                if (e.outcome.kind == avsync::engine::ChannelOutcome::Kind::Reading)
                    r.readings[e.channel].push_back(e.outcome.rawMs);
            done = true;
            for (int c : channels) done = done && int(r.readings[c].size()) >= wanted;
        }
        playback.stop();
        std::printf(r.locked ? (done ? " - done\n" : " - TIMED OUT\n") : "NO LOCK within %.0f s\n", timeout);
        std::fflush(stdout);
        results.push_back(std::move(r));
    }
    cap.stop();
    if (cap.timestampResyncs())
        std::printf("Note: input restarted %d time(s) to clear bad driver audio timestamps (see docs/loopback-baseline.md).\n",
                    cap.timestampResyncs());

    // Baseline: the 0 ms run (or the first run, corrected by its offset).
    const OffsetResult* base = &results.front();
    for (const auto& r : results)
        if (r.requestedMs == 0) base = &r;
    std::map<int, double> baseline;
    for (int c : channels) baseline[c] = mean(base->readings.count(c) ? base->readings.at(c) : std::vector<double>{}) - base->appliedMs;

    std::printf("\nBaseline (raw loopback reading at 0 ms):");
    for (int c : channels) std::printf(" ch%d %+.3f", c, baseline[c]);
    std::printf(" ms\n\n");
    std::printf(" Offset ms | lock s | ch1 mean   sd    error | all channels: worst sd  worst error | result\n");
    std::printf("-----------+--------+------------------------+-----------------------------------+-------\n");
    bool allPass = true;
    for (const auto& r : results) {
        double worstSd = 0, worstErr = 0;
        bool pass = r.locked;
        for (int c : channels) {
            auto it = r.readings.find(c);
            if (it == r.readings.end() || int(it->second.size()) < wanted) {
                pass = false;
                continue;
            }
            const double err = mean(it->second) - baseline[c] - r.appliedMs;
            worstSd = std::max(worstSd, stddev(it->second));
            if (std::fabs(err) > std::fabs(worstErr)) worstErr = err;
        }
        pass = pass && worstSd < 1.0 && std::fabs(worstErr) <= 1.0;
        allPass = allPass && pass;
        const int c0 = channels.front();
        auto it = r.readings.find(c0);
        if (it != r.readings.end() && !it->second.empty())
            std::printf("  %+8.2f | %6.1f | %+8.3f %5.3f %+7.3f | %21.3f %+12.3f | %s\n", r.requestedMs, r.lockSeconds,
                        mean(it->second), stddev(it->second), mean(it->second) - baseline[c0] - r.appliedMs, worstSd,
                        worstErr, pass ? "PASS" : "FAIL");
        else
            std::printf("  %+8.2f | %6s | %22s | %33s | FAIL\n", r.requestedMs, "-", "no readings", "");
    }
    std::printf("\nCriteria: locked, sd < 1 ms, and reading = baseline + offset within +/-1 ms on every channel.\n");
    std::printf("Overall: %s\n", allPass ? "PASS" : "FAIL");
    return allPass ? kExitOk : kExitNotReady;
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

// Diagnostic: run a sequence of capture/playback start/stop steps and measure the
// raw loopback reading after each M step, with timing diagnostics. Steps (space or
// comma separated): C start capture, c stop capture, P start playback, p stop
// playback, M measure, W<ms> wait, O<ms> set the audio offset for the next P.
int cmdLoopbackStudy(const std::vector<std::string>& args) {
    std::string steps = "C P M";
    int device = 0, wanted = 5;
    double timeout = 30;
    std::vector<int> channels{1};
    try {
        for (size_t i = 0; i < args.size(); ++i) {
            const std::string& a = args[i];
            auto value = [&]() -> const std::string& {
                if (i + 1 >= args.size()) throw std::invalid_argument(a + " needs a value");
                return args[++i];
            };
            if (a == "--steps") steps = value();
            else if (a == "--readings") wanted = std::stoi(value());
            else if (a == "--channels") channels = parseChannels(value());
            else if (a == "--timeout") timeout = std::stod(value());
            else if (a == "--device") device = std::stoi(value());
            else throw std::invalid_argument("unknown option '" + a + "'");
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "loopback-study: %s\n", e.what());
        return kExitUsage;
    }
    for (char& ch : steps)
        if (ch == ',') ch = ' ';
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    avsync::engine::FlashBeepConfig gc;
    gc.burstChannels = channels;
    std::unique_ptr<avsync::engine::FlashBeep> pattern;
    MeasurementConfig mc;
    mc.channels = channels;
    Measurement m(mc);
    std::unique_ptr<avsync::hal::decklink::DeckLinkCapture> cap;
    std::unique_ptr<avsync::hal::decklink::DeckLinkPlayback> play;
    auto frame = std::make_unique<avsync::hal::CapturedFrame>();
    const auto tStart = std::chrono::steady_clock::now();
    auto now = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - tStart).count(); };
    std::string error;
    int bad = 0;

    std::stringstream ss(steps);
    std::string step;
    while (ss >> step && !gInterrupted) {
        std::printf("[%7.2f] %s", now(), step.c_str());
        std::fflush(stdout);
        if (step == "C") {
            cap = std::make_unique<avsync::hal::decklink::DeckLinkCapture>(device);
            if (!cap->start(error)) { std::printf(" FAILED: %s\n", error.c_str()); return kExitNoDevice; }
        } else if (step == "c") {
            cap.reset();
        } else if (step == "P") {
            play.reset();
            pattern = std::make_unique<avsync::engine::FlashBeep>(gc);
            play = std::make_unique<avsync::hal::decklink::DeckLinkPlayback>(device);
            if (!play->start(*pattern, error)) { std::printf(" FAILED: %s\n", error.c_str()); return kExitNoDevice; }
        } else if (step == "p") {
            play.reset();
        } else if (step[0] == 'O') {
            gc.offsetMs = std::stod(step.substr(1));
        } else if (step[0] == 'W') {
            const int ms = std::stoi(step.substr(1));
            const double until = now() + ms / 1000.0;
            while (now() < until) {
                if (cap) cap->next(*frame, 50);
                else std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        } else if (step == "M") {
            if (!cap) { std::printf(" (no capture)\n"); continue; }
            const double t0 = now();
            while (now() - t0 < 0.5) pump(*cap, m, *frame);
            m.reset();
            m.takeEvents();
            std::map<int, std::vector<double>> readings;
            bool locked = false, done = false;
            double avSum = 0, avMin = 1e18, avMax = -1e18, latSum = 0, latMin = 1e18, latMax = -1e18;
            long avN = 0, latN = 0, oddPackets = 0;
            while (!done && !gInterrupted && now() - t0 < timeout) {
                if (!cap->next(*frame, 200)) { m.noFrame(cap->wrongFormat()); continue; }
                m.feed(*frame);
                const auto& f = *frame;
                if (f.hasVideo && f.hasAudio) {
                    const double d = double(f.audioPacketTime - f.videoTime);
                    avSum += d; avMin = std::min(avMin, d); avMax = std::max(avMax, d); ++avN;
                    if (f.audioFrames != 1920) ++oddPackets;
                }
                if (play && f.frameCode >= 0 && f.hwTimeNs) {
                    const auto ps = play->stats();
                    if (ps.lastCompletedFrame >= 0) {
                        const double outNs = double(ps.lastCompletedHwNs) + double(f.frameCode - ps.lastCompletedFrame) * 40e6;
                        const double lat = (double(f.hwTimeNs) - outNs) / 1e6;
                        latSum += lat; latMin = std::min(latMin, lat); latMax = std::max(latMax, lat); ++latN;
                    }
                }
                auto events = m.takeEvents();
                const auto st = m.status();
                bool all = st.state == GlobalState::Measuring;
                for (const auto& c : st.channels) all = all && c.state == ChannelState::Locked;
                if (all && !locked) { locked = true; continue; }
                if (!locked) continue;
                for (const auto& e : events)
                    if (e.outcome.kind == avsync::engine::ChannelOutcome::Kind::Reading)
                        readings[e.channel].push_back(e.outcome.rawMs);
                done = true;
                for (int c : channels) done = done && int(readings[c].size()) >= wanted;
            }
            if (!done) { std::printf(" NO READING (locked=%d)", locked); ++bad; }
            double lo = 1e9, hi = -1e9;
            for (int c : channels)
                if (!readings[c].empty()) {
                    lo = std::min(lo, mean(readings[c]) - gc.offsetMs);
                    hi = std::max(hi, mean(readings[c]) - gc.offsetMs);
                }
            if (lo <= hi) std::printf(" reading-offset %+.3f..%+.3f ms over %zu ch (ch%d sd %.3f)", lo, hi, channels.size(),
                                      channels.front(), stddev(readings[channels.front()]));
            if (avN) std::printf(" | packet-video %+.0f [%+.0f..%+.0f] smp, odd pkts %ld", avSum / avN, avMin, avMax, oddPackets);
            if (latN) std::printf(" | video loop %.3f [%.3f..%.3f] ms", latSum / latN, latMin, latMax);
            if (frame->frameCode >= 0) std::printf(" | vt-code %+lld smp", (long long)(frame->videoTime - frame->frameCode * 1920));
            std::printf(" | resyncs %d", cap->timestampResyncs());
        } else {
            std::printf(" unknown step\n");
            return kExitUsage;
        }
        std::printf("\n");
        std::fflush(stdout);
    }
    return bad ? kExitNotReady : kExitOk;
}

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
                 "  generate --clip PREFIX [--pairs LIST] [--offset-ms X] [--seconds N]\n"
                 "                   Loop a decoded clip (scripts/prepare_clip.sh) instead, e.g. the\n"
                 "                   Sync-it clip. Its stereo audio goes on each pair in LIST\n"
                 "                   (1-8, default all). X shifts the audio as above.\n"
                 "  measure [--channels LIST] [--seconds N] [--device N] [--verbose]\n"
                 "                   Measure A/V offset of a FlashBeep signal on the SDI input.\n"
                 "                   Default channels 1,2. Raw readings (no calibration yet).\n"
                 "  selftest [--offsets LIST] [--readings N] [--channels LIST] [--timeout S]\n"
                 "                   Loopback milestone: generate FlashBeep at each offset (default\n"
                 "                   0,+-10,+-20,+-40,+-100 ms), measure it back, and check each\n"
                 "                   reading = baseline + offset within +/-1 ms with sd < 1 ms.\n"
                 "  loopback-study [--steps \"C P M p P M c C M\"] [--readings N] [--channels LIST]\n"
                 "                   Diagnostic: start/stop capture (C/c) and playback (P/p), wait\n"
                 "                   (W<ms>), set the next P's offset (O<ms>), measure (M) reading-offset.\n"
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
    if (cmd == "measure") return cmdMeasure(args);
    if (cmd == "selftest") return cmdSelftest(args);
    if (cmd == "loopback-study") return cmdLoopbackStudy(args);
#endif
    std::fprintf(stderr, "Unknown command '%s'\n\n", cmd.c_str());
    usage();
    return kExitUsage;
}
