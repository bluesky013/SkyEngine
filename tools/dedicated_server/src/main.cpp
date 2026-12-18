//
// Created on 2026/12/13.
//

#include <dedicated_server/DedicatedServerHost.h>
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
#include <dedicated_server/control/AsioControlServer.h>
#endif

#include <framework/serialization/SerializationContext.h>
#include <network/NetworkHost.h>
#include <network/world/NetworkWorldSubSystem.h>
#ifdef SKY_DEDICATED_SERVER_UDP
#include <network/udp/UdpTransport.h>
#endif
#ifdef SKY_DEDICATED_SERVER_STREAM
#include <network/stream/StreamTransports.h>
#endif

#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <thread>

namespace {

    constexpr uint32_t MAX_WORKER_THREADS  = 256u;
    constexpr uint32_t MAX_DRAIN_TIMEOUT   = 3600000u;
    constexpr uint32_t GRACEFUL_FLUSH_MS   = 300u;

#if defined(_WIN32)
    std::atomic<int> g_shutdownSignals{0};

    void OnShutdownSignal(int)
    {
        g_shutdownSignals.fetch_add(1, std::memory_order_relaxed);
    }

    int ReadShutdownSignals()
    {
        return g_shutdownSignals.load(std::memory_order_relaxed);
    }
#else
    volatile std::sig_atomic_t g_shutdownSignals = 0;

    void OnShutdownSignal(int)
    {
        g_shutdownSignals = g_shutdownSignals + 1;
    }

    int ReadShutdownSignals()
    {
        return static_cast<int>(g_shutdownSignals);
    }
#endif

    void InstallSignalHandlers()
    {
#if defined(_WIN32)
        std::signal(SIGINT, OnShutdownSignal);
        std::signal(SIGTERM, OnShutdownSignal);
#else
        struct sigaction sa{};
        sa.sa_handler = OnShutdownSignal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        sigaction(SIGINT, &sa, nullptr);
        sigaction(SIGTERM, &sa, nullptr);
#endif
    }

    void PrintUsage()
    {
        std::fprintf(stdout,
                     "Usage: SkyDedicatedServer [options]\n"
                     "  --bind <addr>              Game bind address (default 0.0.0.0:7777)\n"
                     "  --control <addr>           HTTP control bind address (requires stream support)\n"
                     "  --admin-token <token>      Admin bearer token (or SKY_DS_ADMIN_TOKEN)\n"
                     "  --transport <name>         Game transport: udp|tcp|ws|loopback\n"
                     "  --cluster-transport <name> Cluster transport: tcp|ws|udp|loopback\n"
                     "  --cluster-bind <addr>      Cluster listen address\n"
                     "  --tick-hz <1..1000>        Simulation tick rate (default 30)\n"
                     "  --max-connections <n>      Max simultaneous game peers (default 64)\n"
                     "  --workers <0..256>         Replication worker threads (default 0)\n"
                     "  --lanes <1..%u>            I/O lanes (default 1)\n"
                     "  --drain-timeout <ms>       Graceful drain timeout ms (default 10000)\n"
                     "  --compress                 Enable snapshot LZ4 compression\n"
                     "  --require-encryption       Require encrypted transport for game & cluster\n"
                     "  --frames <n>               Exit after N frames (0 = run indefinitely)\n",
                     sky::net::NETWORK_MAX_LANES);
    }

    template <typename IntT>
    bool ParseUnsignedArg(const char *raw, IntT &out)
    {
        if (raw == nullptr || raw[0] == '\0') {
            return false;
        }
        const std::string_view sv(raw);
        IntT                   value = 0;
        const auto             res   = std::from_chars(sv.data(), sv.data() + sv.size(), value);
        if (res.ec != std::errc{} || res.ptr != sv.data() + sv.size()) {
            return false;
        }
        out = value;
        return true;
    }

} // namespace

int main(int argc, char **argv)
{
    sky::net::RegisterNetworkWorldMeta(sky::SerializationContext::Get());
#ifdef SKY_DEDICATED_SERVER_UDP
    sky::net::RegisterUdpTransportFactories();
#endif
#ifdef SKY_DEDICATED_SERVER_STREAM
    sky::net::RegisterStreamTransportFactories();
#endif

    sky::net::DedicatedServerConfig config;
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
    config.controlBindAddress = "127.0.0.1:8080";
#endif
    uint64_t maxFrames = 0;

    auto requireNext = [&](int &idx, const char *flag, const char *&out) -> bool {
        if (idx + 1 >= argc) {
            std::fprintf(stderr, "Missing value for %s\n", flag);
            return false;
        }
        out = argv[++idx];
        return true;
    };

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        const char *val = nullptr;
        if (std::strcmp(arg, "--help") == 0 || std::strcmp(arg, "-h") == 0) {
            PrintUsage();
            return 0;
        } else if (std::strcmp(arg, "--bind") == 0) {
            if (!requireNext(i, arg, val)) {
                return 2;
            }
            config.gameBindAddress = val;
        } else if (std::strcmp(arg, "--control") == 0) {
            if (!requireNext(i, arg, val)) {
                return 2;
            }
#ifndef SKY_DEDICATED_SERVER_HTTP_CONTROL
            std::fprintf(stderr, "--control requires SKY_BUILD_NETWORK_STREAM=ON\n");
            return 2;
#else
            config.controlBindAddress = val;
#endif
        } else if (std::strcmp(arg, "--admin-token") == 0) {
            if (!requireNext(i, arg, val)) {
                return 2;
            }
            config.adminBearerToken = val;
        } else if (std::strcmp(arg, "--tick-hz") == 0) {
            if (!requireNext(i, arg, val) || !ParseUnsignedArg(val, config.tickRateHz) ||
                config.tickRateHz == 0u || config.tickRateHz > 1000u) {
                std::fprintf(stderr, "Invalid --tick-hz value (expected 1..1000)\n");
                return 2;
            }
        } else if (std::strcmp(arg, "--max-connections") == 0) {
            if (!requireNext(i, arg, val) || !ParseUnsignedArg(val, config.maxConnections) ||
                config.maxConnections == 0u) {
                std::fprintf(stderr, "Invalid --max-connections value\n");
                return 2;
            }
        } else if (std::strcmp(arg, "--transport") == 0 || std::strcmp(arg, "--backend") == 0) {
            if (!requireNext(i, arg, val)) {
                return 2;
            }
            config.gameTransportName = val;
        } else if (std::strcmp(arg, "--cluster-transport") == 0) {
            if (!requireNext(i, arg, val)) {
                return 2;
            }
            config.clusterTransportName = val;
        } else if (std::strcmp(arg, "--cluster-bind") == 0) {
            if (!requireNext(i, arg, val)) {
                return 2;
            }
            config.clusterBindAddress = val;
        } else if (std::strcmp(arg, "--workers") == 0) {
            if (!requireNext(i, arg, val) || !ParseUnsignedArg(val, config.workerThreads) ||
                config.workerThreads > MAX_WORKER_THREADS) {
                std::fprintf(stderr, "Invalid --workers value (expected 0..%u)\n", MAX_WORKER_THREADS);
                return 2;
            }
        } else if (std::strcmp(arg, "--lanes") == 0) {
            if (!requireNext(i, arg, val) || !ParseUnsignedArg(val, config.ioLaneCount) ||
                config.ioLaneCount == 0u || config.ioLaneCount > sky::net::NETWORK_MAX_LANES) {
                std::fprintf(stderr, "Invalid --lanes value (expected 1..%u)\n", sky::net::NETWORK_MAX_LANES);
                return 2;
            }
        } else if (std::strcmp(arg, "--drain-timeout") == 0) {
            if (!requireNext(i, arg, val) || !ParseUnsignedArg(val, config.drainTimeoutMs) ||
                config.drainTimeoutMs == 0u || config.drainTimeoutMs > MAX_DRAIN_TIMEOUT) {
                std::fprintf(stderr, "Invalid --drain-timeout value (expected 1..%u)\n", MAX_DRAIN_TIMEOUT);
                return 2;
            }
        } else if (std::strcmp(arg, "--compress") == 0) {
            config.enableCompression = true;
        } else if (std::strcmp(arg, "--require-encryption") == 0) {
            config.requireEncryption = true;
        } else if (std::strcmp(arg, "--frames") == 0) {
            if (!requireNext(i, arg, val) || !ParseUnsignedArg(val, maxFrames)) {
                std::fprintf(stderr, "Invalid --frames value\n");
                return 2;
            }
        } else {
            std::fprintf(stderr, "Unknown argument: %s\n", arg);
            return 2;
        }
    }

    if (config.adminBearerToken.empty()) {
        if (const char *envToken = std::getenv("SKY_DS_ADMIN_TOKEN"); envToken != nullptr && envToken[0] != '\0') {
            config.adminBearerToken = envToken;
        }
    }

    InstallSignalHandlers();

    sky::net::DedicatedServerHost server(config);
    if (!server.Start()) {
        std::fprintf(stderr, "Failed to start SkyDedicatedServer on %s (transport '%s')\n",
                     config.gameBindAddress.c_str(), config.gameTransportName.c_str());
        return 1;
    }

    const double stepSec    = 1.0 / static_cast<double>(config.tickRateHz);
    const auto   tickPeriod = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double>(stepSec));
    auto     nextTick = std::chrono::steady_clock::now() + tickPeriod;
    bool     draining = false;
    uint64_t frames   = 0;

    while (server.IsRunning() && server.GetGameHost()->GetLifecycleState() != sky::net::NetworkLifecycle::Closed) {
        const int signals = ReadShutdownSignals();
        if (signals >= 2) {
            break;
        }
        if (signals >= 1 && !draining) {
            draining = true;
            server.GetGameHost()->DrainToClosed(config.drainTimeoutMs);
        }
        server.Step(stepSec);
        ++frames;
        if (maxFrames > 0u && frames >= maxFrames) {
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        if (nextTick > now) {
            std::this_thread::sleep_until(nextTick);
            nextTick += tickPeriod;
        } else {
            nextTick = now + tickPeriod;
        }
    }

    // Flush active HTTP admin responses (e.g. /admin/drain) and final redirects before tearing down sockets.
    if (server.IsRunning() && server.GetGameHost()->GetLifecycleState() == sky::net::NetworkLifecycle::Closed) {
        const auto flushDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(GRACEFUL_FLUSH_MS);
        while (std::chrono::steady_clock::now() < flushDeadline) {
            server.GetGameHost()->Update();
#ifdef SKY_DEDICATED_SERVER_HTTP_CONTROL
            if (auto *ctrl = server.GetControlServer()) {
                ctrl->Poll(5);
                if (!ctrl->HasActiveSessions()) {
                    break;
                }
            } else {
                break;
            }
#else
            break;
#endif
        }
    }
    server.Stop();

#ifdef SKY_DEDICATED_SERVER_STREAM
    sky::net::UnregisterStreamTransportFactories();
#endif
#ifdef SKY_DEDICATED_SERVER_UDP
    sky::net::UnregisterUdpTransportFactories();
#endif
    return 0;
}
