// avsyncd configuration (YAML). See deploy/config.example.yaml for every key.
// The daemon rewrites the file when the calibration changes; other keys are kept.
#pragma once

#include "engine/Readout.h"

#include <string>
#include <vector>

namespace avsync::daemon {

struct Calibration {
    double loopbackCorrectionMs = 0;  // added to every raw reading; -(mean raw loopback reading)
    std::string measured;             // ISO 8601 time, empty if never calibrated
    int readings = 0;
    double sdMs = 0;
    std::string driver;               // driver version when measured
};

struct Config {
    int device = 0;
    std::string httpAddress = "0.0.0.0";
    int httpPort = 80;
    std::string webRoot = "/home/broadcasting/avsync/web";
    std::vector<int> channels;        // measured channels; default 1-16
    engine::SyncStandard standard;    // sync limits for the colours (default EBU R37)
    bool preview = true;              // send a picture preview to the browser
    std::string clip;                 // prefix for the generator's clip mode (scripts/prepare_clip.sh)
    Calibration calibration;
};

// Throws std::runtime_error with a readable message on a bad file. A missing file gives
// the defaults (and `existed` = false).
Config loadConfig(const std::string& path, bool& existed);
// Writes atomically (temp file + rename). Throws on failure.
void saveConfig(const std::string& path, const Config& c);

std::string defaultConfigPath();

}  // namespace avsync::daemon
