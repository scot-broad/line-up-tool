#include "app/daemon/Config.h"

#include <yaml-cpp/yaml.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace avsync::daemon {

std::string defaultConfigPath() {
    const char* home = std::getenv("HOME");
    return std::string(home ? home : ".") + "/.config/avsync/config.yaml";
}

Config loadConfig(const std::string& path, bool& existed) {
    Config c;
    for (int i = 1; i <= 16; ++i) c.channels.push_back(i);
    existed = std::filesystem::exists(path);
    if (!existed) return c;
    try {
        const YAML::Node n = YAML::LoadFile(path);
        if (n["device"]) c.device = n["device"].as<int>();
        if (n["http_address"]) c.httpAddress = n["http_address"].as<std::string>();
        if (n["http_port"]) c.httpPort = n["http_port"].as<int>();
        if (n["web_root"]) c.webRoot = n["web_root"].as<std::string>();
        if (n["channels"]) c.channels = n["channels"].as<std::vector<int>>();
        // tolerance_ms (before the EBU R37 limits) is ignored and dropped on the next save.
        if (n["limits_name"]) c.standard.name = n["limits_name"].as<std::string>();
        auto limits = [&](const char* key, engine::SyncLimits& l) {
            if (!n[key]) return;
            const auto v = n[key].as<std::vector<double>>();
            if (v.size() != 2 || v[0] < 0 || v[1] < 0)
                throw std::runtime_error(path + ": " + key + " must be [early_ms, late_ms], both >= 0");
            l = {v[0], v[1]};
        };
        limits("stage_limits_ms", c.standard.stage);
        limits("end_to_end_limits_ms", c.standard.endToEnd);
        if (n["preview"]) c.preview = n["preview"].as<bool>();
        if (n["clip"]) c.clip = n["clip"].as<std::string>();
        if (const YAML::Node cal = n["calibration"]) {
            if (cal["loopback_correction_ms"]) c.calibration.loopbackCorrectionMs = cal["loopback_correction_ms"].as<double>();
            if (cal["measured"]) c.calibration.measured = cal["measured"].as<std::string>();
            if (cal["readings"]) c.calibration.readings = cal["readings"].as<int>();
            if (cal["sd_ms"]) c.calibration.sdMs = cal["sd_ms"].as<double>();
            if (cal["driver"]) c.calibration.driver = cal["driver"].as<std::string>();
        }
    } catch (const YAML::Exception& e) {
        throw std::runtime_error(path + ": " + e.what());
    }
    for (int ch : c.channels)
        if (ch < 1 || ch > 16) throw std::runtime_error(path + ": channels must be 1-16");
    if (c.channels.empty()) throw std::runtime_error(path + ": no channels");
    if (c.httpPort < 1 || c.httpPort > 65535) throw std::runtime_error(path + ": bad http_port");
    return c;
}

void saveConfig(const std::string& path, const Config& c) {
    YAML::Emitter out;
    out << YAML::BeginMap;
    out << YAML::Key << "device" << YAML::Value << c.device;
    out << YAML::Key << "http_address" << YAML::Value << c.httpAddress;
    out << YAML::Key << "http_port" << YAML::Value << c.httpPort;
    out << YAML::Key << "web_root" << YAML::Value << c.webRoot;
    out << YAML::Key << "channels" << YAML::Value << YAML::Flow << c.channels;
    out << YAML::Key << "limits_name" << YAML::Value << c.standard.name;
    out << YAML::Key << "stage_limits_ms" << YAML::Value << YAML::Flow
        << std::vector<double>{c.standard.stage.earlyMs, c.standard.stage.lateMs};
    out << YAML::Key << "end_to_end_limits_ms" << YAML::Value << YAML::Flow
        << std::vector<double>{c.standard.endToEnd.earlyMs, c.standard.endToEnd.lateMs};
    out << YAML::Key << "preview" << YAML::Value << c.preview;
    out << YAML::Key << "clip" << YAML::Value << c.clip;
    out << YAML::Key << "calibration" << YAML::Value << YAML::BeginMap;
    out << YAML::Key << "loopback_correction_ms" << YAML::Value << c.calibration.loopbackCorrectionMs;
    out << YAML::Key << "measured" << YAML::Value << c.calibration.measured;
    out << YAML::Key << "readings" << YAML::Value << c.calibration.readings;
    out << YAML::Key << "sd_ms" << YAML::Value << c.calibration.sdMs;
    out << YAML::Key << "driver" << YAML::Value << c.calibration.driver;
    out << YAML::EndMap;
    out << YAML::EndMap;

    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp);
        if (!f) throw std::runtime_error("cannot write " + tmp);
        f << "# avsyncd configuration. The daemon rewrites this file when the calibration changes.\n"
          << "# See deploy/config.example.yaml for what each key means.\n"
          << out.c_str() << "\n";
        if (!f) throw std::runtime_error("cannot write " + tmp);
    }
    std::filesystem::rename(tmp, path);
}

}  // namespace avsync::daemon
