#include "app/daemon/Daemon.h"

#include "engine/patterns/ClipSource.h"
#include "engine/patterns/FlashBeep.h"
#include "hal/decklink/DeckLinkCapture.h"
#include "hal/decklink/DeckLinkPlayback.h"
#include "hal/decklink/DeckLinkProbe.h"

#include <httplib.h>
#include <turbojpeg.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <map>
#include <cstdio>

namespace avsync::daemon {

using nlohmann::json;
using Clock = std::chrono::steady_clock;

namespace {

double seconds(Clock::duration d) { return std::chrono::duration<double>(d).count(); }

std::string isoNow() {
    std::time_t t = std::time(nullptr);
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%S%z", std::localtime(&t));
    return b;
}

json optJson(const std::optional<double>& v) { return v ? json(*v) : json(nullptr); }

}  // namespace

Daemon::Daemon(Config cfg, std::string configPath) : cfg_(std::move(cfg)), configPath_(std::move(configPath)) {
    const auto info = hal::decklink::probe();
    driverVersion_ = info.apiVersion;
}

Daemon::~Daemon() {
    stop();
    if (captureThread_.joinable()) captureThread_.join();
    if (jobThread_.joinable()) jobThread_.join();
    std::lock_guard<std::mutex> lock(genMutex_);
    if (playback_) playback_->stop();
}

void Daemon::stop() {
    running_ = false;
    if (httpServer_) static_cast<httplib::Server*>(httpServer_)->stop();
}

// ---------------------------------------------------------------- capture thread

void Daemon::captureLoop() {
    engine::MeasurementConfig mc;
    {
        std::lock_guard<std::mutex> lock(cfgMutex_);
        mc.channels = cfg_.channels;
    }
    engine::Measurement m(mc);
    auto frame = std::make_unique<hal::CapturedFrame>();
    auto lastPublish = Clock::now() - std::chrono::seconds(1);
    auto lastOwnCode = Clock::now() - std::chrono::hours(1);
    auto lastRefPoll = Clock::now() - std::chrono::hours(1);
    hal::decklink::DeckLinkCapture::Reference reference;
    std::string deviceError;

    while (running_) {
        if (!capture_) {
            auto cap = std::make_unique<hal::decklink::DeckLinkCapture>(cfg_.device);
            std::string error;
            if (cap->start(error)) {
                cap->enablePreview(cfg_.preview);
                std::lock_guard<std::mutex> lock(captureMutex_);
                capture_ = std::move(cap);
                deviceError.clear();
                m.reset();
            } else {
                deviceError = error;
                {
                    std::lock_guard<std::mutex> lock(snapMutex_);
                    snap_ = Snapshot{};
                    snap_.deviceError = error;
                }
                for (int i = 0; i < 20 && running_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
        }
        if (resetRequested_.exchange(false)) m.reset();

        if (capture_->next(*frame, 200)) {
            m.feed(*frame);
            if (frame->frameCode >= 0) lastOwnCode = Clock::now();
        } else {
            m.noFrame(capture_->wrongFormat());
        }
        auto events = m.takeEvents();
        if (!events.empty()) {
            std::lock_guard<std::mutex> lock(eventsMutex_);
            if (collectEvents_) collected_.insert(collected_.end(), events.begin(), events.end());
        }

        const auto now = Clock::now();
        if (now - lastPublish >= std::chrono::milliseconds(100)) {
            lastPublish = now;
            Snapshot s;
            s.status = m.status();
            s.detectedFormat = capture_->detectedFormat();
            s.deviceOpen = true;
            s.deviceName = capture_->name();
            s.ownSignal = seconds(now - lastOwnCode) < 1.0;
            s.resyncs = capture_->timestampResyncs();
            // The reference status is a driver query: once a second is plenty.
            if (now - lastRefPoll >= std::chrono::seconds(1)) {
                lastRefPoll = now;
                reference = capture_->reference();
            }
            s.reference = reference;
            std::lock_guard<std::mutex> lock(snapMutex_);
            snap_ = std::move(s);
        }
    }
    std::lock_guard<std::mutex> lock(captureMutex_);
    if (capture_) capture_->stop();
    capture_.reset();
}

// ---------------------------------------------------------------- status

json Daemon::statusJson() {
    Snapshot s;
    {
        std::lock_guard<std::mutex> lock(snapMutex_);
        s = snap_;
    }
    engine::ReadoutConfig rc;
    Calibration cal;
    std::vector<int> channels;
    engine::SyncStandard standard;
    {
        std::lock_guard<std::mutex> lock(cfgMutex_);
        cal = cfg_.calibration;
        rc.loopbackCorrectionMs = cal.loopbackCorrectionMs;
        rc.standard = cfg_.standard;
        channels = cfg_.channels;
        standard = cfg_.standard;
    }
    const engine::Readout r = engine::makeReadout(s.status, channels, rc, s.detectedFormat);

    json j;
    j["device"] = {{"open", s.deviceOpen}, {"name", s.deviceName}, {"error", s.deviceError}, {"driver", driverVersion_}};
    j["input"] = {{"detectedFormat", s.detectedFormat}, {"ownSignal", s.ownSignal}, {"timestampResyncs", s.resyncs}};
    j["reference"] = {{"known", s.reference.known}, {"locked", s.reference.locked}, {"format", s.reference.format}};
    j["state"] = engine::toString(r.state);
    j["headline"] = s.deviceOpen ? r.headline : "NO DEVICE";
    j["guidance"] = s.deviceOpen ? r.guidance
                                 : "The DeckLink card could not be opened (" + s.deviceError +
                                       "). If a command-line tool (avsync_cli) is running, stop it; the service "
                                       "retries every 2 s.";
    j["pattern"] = r.pattern;
    j["periodMs"] = optJson(r.periodMs);
    j["limits"] = {{"name", standard.name},
                   {"stage", {{"earlyMs", standard.stage.earlyMs}, {"lateMs", standard.stage.lateMs}}},
                   {"endToEnd", {{"earlyMs", standard.endToEnd.earlyMs}, {"lateMs", standard.endToEnd.lateMs}}}};
    j["pairsPresent"] = r.pairsPresent;
    j["pairsLocked"] = r.pairsLocked;
    json pairs = json::array();
    for (const auto& p : r.pairs) {
        auto ch = [](const engine::ChannelReadout& c) {
            return json{{"channel", c.channel},
                        {"measured", c.measured},
                        {"present", c.present},
                        {"peakDbfs", c.peakDbfs > -200 ? json(std::round(c.peakDbfs * 10) / 10) : json(nullptr)},
                        {"state", engine::toString(c.state)},
                        {"valueMs", optJson(c.valueMs)},
                        {"sdMs", c.sdMs},
                        {"pattern", c.pattern},
                        {"toneLevelDbfs", c.toneLevelDbfs},
                        {"polarity", c.polarity},
                        {"problem", c.problem}};
        };
        pairs.push_back({{"pair", p.pair},
                         {"state", engine::toString(p.state)},
                         {"valueMs", optJson(p.valueMs)},
                         {"skewMs", optJson(p.skewMs)},
                         {"grade", engine::toString(p.grade)},
                         {"text", p.text},
                         {"left", ch(p.left)},
                         {"right", ch(p.right)}});
    }
    j["pairs"] = pairs;
    j["calibration"] = {{"loopbackCorrectionMs", cal.loopbackCorrectionMs},
                        {"measured", cal.measured},
                        {"readings", cal.readings},
                        {"sdMs", cal.sdMs},
                        {"driver", cal.driver},
                        {"driverChanged", !cal.measured.empty() && cal.driver != driverVersion_}};
    j["generator"] = generatorJson();
    {
        std::lock_guard<std::mutex> lock(jobMutex_);
        j["job"] = {{"state", jobState_}, {"message", jobMessage_}, {"progress", jobProgress_}};
    }
    const auto& st = s.status;
    j["counters"] = {{"frames", st.framesProcessed}, {"flashes", st.flashes}, {"malformedFlashes", st.malformedFlashes},
                     {"discontinuities", st.discontinuities}, {"droppedFrames", st.droppedFrames},
                     {"resets", st.resets}, {"lastWarning", st.lastWarning}};
    j["preview"] = cfg_.preview;
    return j;
}

// ---------------------------------------------------------------- preview

bool Daemon::previewJpeg(std::string& out, uint64_t& seq) {
    hal::decklink::DeckLinkCapture::Preview p;
    bool fresh = false;
    {
        std::lock_guard<std::mutex> lock(captureMutex_);
        if (!capture_) return false;
        std::lock_guard<std::mutex> jl(jpegMutex_);
        fresh = capture_->latestPreview(p, jpegSeq_);
    }
    std::lock_guard<std::mutex> jl(jpegMutex_);
    if (fresh) {
        // BT.709 limited-range YUV to RGB, from lookup tables (16.16 fixed point).
        static const struct Tables {
            int y[256], rv[256], gu[256], gv[256], bu[256];
            Tables() {
                for (int i = 0; i < 256; ++i) {
                    y[i] = int(std::lround(1.164 * (i - 16) * 65536));
                    rv[i] = int(std::lround(1.793 * (i - 128) * 65536));
                    gu[i] = int(std::lround(-0.213 * (i - 128) * 65536));
                    gv[i] = int(std::lround(-0.533 * (i - 128) * 65536));
                    bu[i] = int(std::lround(2.112 * (i - 128) * 65536));
                }
            }
        } t;
        auto c8 = [](int v) { return uint8_t(std::clamp((v + 32768) >> 16, 0, 255)); };
        const int w = p.kWidth, h = p.kHeight;
        std::vector<uint8_t> rgb(size_t(w) * h * 3);
        for (size_t i = 0; i < size_t(w) * h; ++i) {
            const uint8_t Y = p.yuv[i * 3], U = p.yuv[i * 3 + 1], V = p.yuv[i * 3 + 2];
            const int y = t.y[Y];
            rgb[i * 3] = c8(y + t.rv[V]);
            rgb[i * 3 + 1] = c8(y + t.gu[U] + t.gv[V]);
            rgb[i * 3 + 2] = c8(y + t.bu[U]);
        }
        tjhandle tj = tjInitCompress();
        unsigned char* buf = nullptr;
        unsigned long size = 0;
        if (tj && tjCompress2(tj, rgb.data(), w, 0, h, TJPF_RGB, &buf, &size, TJSAMP_420, 90, TJFLAG_FASTDCT) == 0) {
            jpeg_.assign(reinterpret_cast<char*>(buf), size);
            jpegSeq_ = p.seq;
        }
        if (buf) tjFree(buf);
        if (tj) tjDestroy(tj);
    }
    if (jpeg_.empty()) return false;
    out = jpeg_;
    seq = jpegSeq_;
    return true;
}

// ---------------------------------------------------------------- generator

json Daemon::generatorJson() {
    std::lock_guard<std::mutex> lock(genMutex_);
    json j = {{"mode", genMode_}, {"offsetMs", genOffsetMs_}, {"pairs", genPairs_}, {"error", genError_}, {"clipAvailable", !cfg_.clip.empty()}};
    if (playback_) {
        const auto st = playback_->stats();
        j["framesOut"] = st.framesCompleted;
        j["late"] = st.framesLate;
        j["dropped"] = st.framesDropped;
    }
    return j;
}

bool Daemon::setGenerator(const std::string& mode, double offsetMs, std::string& error, std::vector<int> pairs) {
    if (pairs.empty()) pairs = {1, 2, 3, 4, 5, 6, 7, 8};
    for (int p : pairs)
        if (p < 1 || p > 8) {
            error = "pairs must be 1-8";
            return false;
        }
    std::lock_guard<std::mutex> switching(genSwitchMutex_);
    // Stop the current output first: only one playback can use the card's output.
    std::unique_ptr<hal::decklink::DeckLinkPlayback> oldPlayback;
    std::unique_ptr<hal::IPlaybackSource> oldSource;
    {
        std::lock_guard<std::mutex> lock(genMutex_);
        oldPlayback = std::move(playback_);
        oldSource = std::move(source_);
        genMode_ = "off";
        genError_.clear();
    }
    if (oldPlayback) oldPlayback->stop();
    oldPlayback.reset();
    oldSource.reset();
    if (mode == "off") return true;

    auto fail = [&](const std::string& e) {
        error = e;
        std::lock_guard<std::mutex> lock(genMutex_);
        genError_ = e;
        return false;
    };
    std::unique_ptr<hal::IPlaybackSource> source;
    try {
        if (mode == "flashbeep") {
            engine::FlashBeepConfig fc;
            fc.offsetMs = offsetMs;
            fc.burstChannels.clear();
            for (int p : pairs) {
                fc.burstChannels.push_back(2 * p - 1);
                fc.burstChannels.push_back(2 * p);
            }
            source = std::make_unique<engine::FlashBeep>(fc);
        } else if (mode == "clip") {
            std::string clip;
            {
                std::lock_guard<std::mutex> lock(cfgMutex_);
                clip = cfg_.clip;
            }
            if (clip.empty()) throw std::runtime_error("no clip configured (set 'clip' in the config file)");
            engine::ClipConfig cc;
            cc.prefix = clip;
            cc.offsetMs = offsetMs;
            cc.pairs = pairs;
            source = std::make_unique<engine::ClipSource>(cc);  // loads the clip: can take seconds
        } else {
            throw std::runtime_error("unknown generator mode '" + mode + "'");
        }
    } catch (const std::exception& e) {
        return fail(e.what());
    }
    auto playback = std::make_unique<hal::decklink::DeckLinkPlayback>(cfg_.device);
    if (!playback->start(*source, error)) return fail(error);
    std::lock_guard<std::mutex> lock(genMutex_);
    source_ = std::move(source);
    playback_ = std::move(playback);
    genMode_ = mode;
    genOffsetMs_ = offsetMs;
    genPairs_ = pairs;
    return true;
}

// ---------------------------------------------------------------- calibration

bool Daemon::startCalibration(std::string& error) {
    std::lock_guard<std::mutex> lock(jobMutex_);
    if (jobRunning_) {
        error = "a calibration is already running";
        return false;
    }
    if (jobThread_.joinable()) jobThread_.join();
    jobRunning_ = true;
    jobState_ = "running";
    jobMessage_ = "Starting the FlashBeep generator";
    jobProgress_ = 0;
    jobThread_ = std::thread([this] { calibrationJob(); });
    return true;
}

void Daemon::calibrationJob() {
    auto finish = [this](bool ok, const std::string& msg) {
        std::lock_guard<std::mutex> lock(jobMutex_);
        jobRunning_ = false;
        jobState_ = ok ? "done" : "failed";
        jobMessage_ = msg;
        jobProgress_ = ok ? 1 : jobProgress_;
    };
    auto progress = [this](double p, const std::string& msg) {
        std::lock_guard<std::mutex> lock(jobMutex_);
        jobProgress_ = p;
        jobMessage_ = msg;
    };

    std::string prevMode;
    double prevOffset;
    std::vector<int> prevPairs;
    {
        std::lock_guard<std::mutex> lock(genMutex_);
        prevMode = genMode_;
        prevOffset = genOffsetMs_;
        prevPairs = genPairs_;
    }
    std::string error;
    if (!setGenerator("flashbeep", 0, error)) return finish(false, "Could not start the generator: " + error);
    // Let the old signal drain, reset the engine, and only then start collecting, so no
    // reading made before the reset can be counted.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    resetRequested_ = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    {
        std::lock_guard<std::mutex> lock(eventsMutex_);
        collected_.clear();
        collectEvents_ = true;
    }

    constexpr int kWanted = 10;
    const auto t0 = Clock::now();
    bool ok = false;
    std::string why;
    std::vector<int> channels;
    {
        std::lock_guard<std::mutex> lock(cfgMutex_);
        channels = cfg_.channels;
    }
    std::vector<double> all;
    while (running_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        Snapshot s;
        {
            std::lock_guard<std::mutex> lock(snapMutex_);
            s = snap_;
        }
        if (seconds(Clock::now() - t0) > 5 && !s.ownSignal) {
            why = "The input is not this card's own output. Connect a short SDI cable from the card's output to "
                  "its input, then try again.";
            break;
        }
        std::map<int, std::vector<double>> per;
        {
            std::lock_guard<std::mutex> lock(eventsMutex_);
            for (const auto& e : collected_)
                if (e.outcome.kind == engine::ChannelOutcome::Kind::Reading) per[e.channel].push_back(e.outcome.rawMs);
        }
        size_t least = kWanted;
        for (int c : channels) least = std::min(least, per[c].size());
        progress(double(least) / kWanted, "Measuring the loopback: " + std::to_string(least) + " of " +
                                              std::to_string(kWanted) + " readings on every channel");
        if (least >= size_t(kWanted)) {
            for (int c : channels) all.insert(all.end(), per[c].begin(), per[c].end());
            ok = true;
            break;
        }
        if (seconds(Clock::now() - t0) > 60) {
            why = "Timed out after 60 s without " + std::to_string(kWanted) + " readings on every channel.";
            break;
        }
    }
    {
        std::lock_guard<std::mutex> lock(eventsMutex_);
        collectEvents_ = false;
        collected_.clear();
    }
    std::string restoreErr;
    setGenerator(prevMode, prevOffset, restoreErr, prevPairs);
    if (!ok) return finish(false, why.empty() ? "Stopped." : why);

    double mean = 0, sd = 0;
    for (double x : all) mean += x;
    mean /= double(all.size());
    for (double x : all) sd += (x - mean) * (x - mean);
    sd = std::sqrt(sd / double(all.size() - 1));
    const auto [lo, hi] = std::minmax_element(all.begin(), all.end());
    if (sd > 0.1 || *hi - *lo > 0.25) {
        char b[160];
        std::snprintf(b, sizeof b, "Loopback readings not consistent (sd %.3f ms, range %.3f ms); not saved.", sd,
                      *hi - *lo);
        return finish(false, b);
    }
    Config copy;
    {
        std::lock_guard<std::mutex> lock(cfgMutex_);
        cfg_.calibration.loopbackCorrectionMs = -mean;
        cfg_.calibration.measured = isoNow();
        cfg_.calibration.readings = int(all.size());
        cfg_.calibration.sdMs = sd;
        cfg_.calibration.driver = driverVersion_;
        copy = cfg_;
    }
    try {
        saveConfig(configPath_, copy);
    } catch (const std::exception& e) {
        return finish(false, std::string("Measured, but could not save: ") + e.what());
    }
    char b[160];
    std::snprintf(b, sizeof b, "Calibrated: loopback reads %+.3f ms (sd %.3f ms, %zu readings). Correction %+.3f ms saved.",
                  mean, sd, all.size(), -mean);
    finish(true, b);
}

// ---------------------------------------------------------------- HTTP

int Daemon::run() {
    running_ = true;
    captureThread_ = std::thread([this] { captureLoop(); });

    httplib::Server server;
    httpServer_ = &server;
    // cpp-httplib gives each open connection a worker thread for as long as the browser
    // keeps it alive, and a browser keeps several. With a small pool a few open pages
    // used every thread and new requests queued for seconds (the page showed NO
    // CONNECTION). Threads are cheap here: 64 serves about ten browsers at once, and
    // idle connections are closed after 2 s so a closed tab frees its threads quickly.
    server.new_task_queue = [] { return new httplib::ThreadPool(64); };
    server.set_keep_alive_timeout(2);
    if (!server.set_mount_point("/", cfg_.webRoot))
        std::fprintf(stderr, "avsyncd: web root %s not found; only the API is served\n", cfg_.webRoot.c_str());
    server.set_default_headers({{"Cache-Control", "no-store"}});

    auto replyJson = [](httplib::Response& res, const json& j, int status = 200) {
        res.status = status;
        res.set_content(j.dump(), "application/json");
    };
    auto body = [](const httplib::Request& req) {
        try {
            return req.body.empty() ? json::object() : json::parse(req.body);
        } catch (...) {
            return json::object();
        }
    };

    server.Get("/api/status", [&](const httplib::Request&, httplib::Response& res) { replyJson(res, statusJson()); });
    // ?since=N (the X-Frame header of the last picture received) answers 304 when there is
    // no newer frame, so a still picture is not sent again 12 times a second.
    server.Get("/api/preview.jpg", [&](const httplib::Request& req, httplib::Response& res) {
        std::string jpg;
        uint64_t seq = 0;
        if (!cfg_.preview || !previewJpeg(jpg, seq)) {
            res.status = 204;
            return;
        }
        if (req.has_param("since")) {
            try {
                if (std::stoull(req.get_param_value("since")) == seq) {
                    res.status = 304;
                    return;
                }
            } catch (...) {
            }
        }
        res.set_header("X-Frame", std::to_string(seq));
        res.set_content(jpg, "image/jpeg");
    });
    server.Post("/api/generator", [&](const httplib::Request& req, httplib::Response& res) {
        const json b = body(req);
        std::string error;
        std::vector<int> pairs;
        if (b.contains("pairs") && b["pairs"].is_array())
            for (const auto& p : b["pairs"])
                if (p.is_number_integer()) pairs.push_back(p.get<int>());
        const bool ok = setGenerator(b.value("mode", "off"), b.value("offsetMs", 0.0), error, pairs);
        replyJson(res, {{"ok", ok}, {"error", error}, {"generator", generatorJson()}}, ok ? 200 : 400);
    });
    server.Post("/api/calibrate", [&](const httplib::Request&, httplib::Response& res) {
        std::string error;
        const bool ok = startCalibration(error);
        replyJson(res, {{"ok", ok}, {"error", error}}, ok ? 202 : 409);
    });
    server.Post("/api/calibration/clear", [&](const httplib::Request&, httplib::Response& res) {
        Config copy;
        {
            std::lock_guard<std::mutex> lock(cfgMutex_);
            cfg_.calibration = Calibration{};
            copy = cfg_;
        }
        try {
            saveConfig(configPath_, copy);
            replyJson(res, {{"ok", true}});
        } catch (const std::exception& e) {
            replyJson(res, {{"ok", false}, {"error", e.what()}}, 500);
        }
    });
    server.Post("/api/reset", [&](const httplib::Request&, httplib::Response& res) {
        resetRequested_ = true;
        replyJson(res, {{"ok", true}});
    });

    std::printf("avsyncd: serving http://%s:%d/ (web root %s, config %s)\n", cfg_.httpAddress.c_str(), cfg_.httpPort,
                cfg_.webRoot.c_str(), configPath_.c_str());
    std::fflush(stdout);
    const bool listened = server.listen(cfg_.httpAddress, cfg_.httpPort);
    httpServer_ = nullptr;
    running_ = false;
    if (captureThread_.joinable()) captureThread_.join();
    if (jobThread_.joinable()) jobThread_.join();
    {
        std::lock_guard<std::mutex> lock(genMutex_);
        if (playback_) playback_->stop();
        playback_.reset();
    }
    if (!listened) {
        std::fprintf(stderr, "avsyncd: cannot listen on %s:%d (port in use, or no permission for ports below 1024)\n",
                     cfg_.httpAddress.c_str(), cfg_.httpPort);
        return 1;
    }
    return 0;
}

}  // namespace avsync::daemon
