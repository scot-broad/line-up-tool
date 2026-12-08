// avsyncd: A/V sync measurement service with a web interface.
//
//   avsyncd [--config FILE] [--port N] [--web-root DIR]
//
// Default config: ~/.config/avsync/config.yaml (created with defaults if missing).
// Runs until SIGINT/SIGTERM. Normally run by systemd (deploy/avsyncd.service).

#include "app/daemon/Config.h"
#include "app/daemon/Daemon.h"

#include <pthread.h>
#include <signal.h>

#include <cstdio>
#include <string>
#include <thread>

int main(int argc, char** argv) {
    std::string path = avsync::daemon::defaultConfigPath();
    int port = 0;
    std::string webRoot;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if ((a == "--config" || a == "--port" || a == "--web-root") && i + 1 < argc) {
            const std::string v = argv[++i];
            if (a == "--config") path = v;
            else if (a == "--port") port = std::stoi(v);
            else webRoot = v;
        } else {
            std::fprintf(stderr, "Usage: avsyncd [--config FILE] [--port N] [--web-root DIR]\n");
            return 64;
        }
    }

    avsync::daemon::Config cfg;
    try {
        bool existed = false;
        cfg = avsync::daemon::loadConfig(path, existed);
        if (!existed) {
            avsync::daemon::saveConfig(path, cfg);
            std::printf("avsyncd: wrote default config to %s\n", path.c_str());
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "avsyncd: %s\n", e.what());
        return 78;  // EX_CONFIG
    }
    if (port) cfg.httpPort = port;
    if (!webRoot.empty()) cfg.webRoot = webRoot;

    // Block SIGINT/SIGTERM in every thread; one thread waits for them and stops the daemon.
    sigset_t sigs;
    sigemptyset(&sigs);
    sigaddset(&sigs, SIGINT);
    sigaddset(&sigs, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &sigs, nullptr);

    avsync::daemon::Daemon d(cfg, path);
    std::thread waiter([&] {
        int sig = 0;
        sigwait(&sigs, &sig);
        std::printf("avsyncd: signal %d, stopping\n", sig);
        std::fflush(stdout);
        d.stop();
    });
    waiter.detach();
    return d.run();
}
