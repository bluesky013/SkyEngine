//
// Created on 2026/12/13.
//

#include <dedicated_server/DedicatedServerHost.h>

#include <network/NetworkHost.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace {
    std::atomic<bool> g_drainRequested{false};

    void OnShutdownSignal(int)
    {
        g_drainRequested.store(true);
    }
} // namespace

int main(int argc, char **argv)
{
    sky::net::DedicatedServerConfig config;
    uint64_t maxFrames = 0;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--bind") == 0 && i + 1 < argc) {
            config.gameBindAddress = argv[++i];
        } else if (std::strcmp(argv[i], "--control") == 0 && i + 1 < argc) {
            config.controlBindAddress = argv[++i];
        } else if (std::strcmp(argv[i], "--admin-token") == 0 && i + 1 < argc) {
            config.adminBearerToken = argv[++i];
        } else if (std::strcmp(argv[i], "--tick-hz") == 0 && i + 1 < argc) {
            config.tickRateHz = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            if (config.tickRateHz == 0u) {
                std::fprintf(stderr, "Invalid --tick-hz value (must be > 0)\n");
                return 2;
            }
        } else if (std::strcmp(argv[i], "--max-connections") == 0 && i + 1 < argc) {
            config.maxConnections = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            const char *name = argv[++i];
            if (std::strcmp(name, "gns") == 0) {
                config.gameBackend = sky::net::DedicatedGameBackend::Gns;
            } else if (std::strcmp(name, "enet") == 0) {
                config.gameBackend = sky::net::DedicatedGameBackend::Enet;
            } else if (std::strcmp(name, "ws") == 0) {
                config.gameBackend = sky::net::DedicatedGameBackend::WebSocket;
            } else {
                std::fprintf(stderr, "Unknown --backend '%s' (expected 'enet', 'gns', or 'ws')\n", name);
                return 2;
            }
        } else if (std::strcmp(argv[i], "--cluster-bind") == 0 && i + 1 < argc) {
            config.clusterBindAddress = argv[++i];
        } else if (std::strcmp(argv[i], "--workers") == 0 && i + 1 < argc) {
            config.workerThreads = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--lanes") == 0 && i + 1 < argc) {
            config.ioLaneCount = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--compress") == 0) {
            config.enableCompression = true;
        } else if (std::strcmp(argv[i], "--require-encryption") == 0) {
            config.requireEncryption = true;
        } else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            maxFrames = static_cast<uint64_t>(std::strtoull(argv[++i], nullptr, 10));
        } else {
            std::fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    std::signal(SIGINT, OnShutdownSignal);
    std::signal(SIGTERM, OnShutdownSignal);

    sky::net::DedicatedServerHost server(config);
    if (!server.Start()) {
        std::fprintf(stderr, "Failed to start SkyDedicatedServer on %s (control %s)\n",
                     config.gameBindAddress.c_str(), config.controlBindAddress.c_str());
        return 1;
    }

    const double stepSec = 1.0 / static_cast<double>(config.tickRateHz);
    const auto sleepDur  = std::chrono::milliseconds(static_cast<int>(stepSec * 1000.0));
    uint64_t frames = 0;
    while (server.IsRunning() && server.GetGameHost()->GetLifecycleState() != sky::net::NetworkLifecycle::Closed) {
        if (g_drainRequested.exchange(false)) {
            server.GetGameHost()->DrainToClosed(config.drainTimeoutMs);
        }
        server.Step(stepSec);
        ++frames;
        if (maxFrames > 0 && frames >= maxFrames) {
            break;
        }
        std::this_thread::sleep_for(sleepDur);
    }
    server.Stop();
    return 0;
}
