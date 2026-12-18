//
// Created on 2026/09/25.
//

#pragma once

#include <network/NetworkTypes.h>

#include <cstdint>
#include <string>

namespace sky::net {

    enum class NetworkRole : uint8_t {
        Client = 0,
        Server,
        Cluster,
        Control,
        Count
    };

    enum class NetworkThreading : uint8_t {
        CallerPump = 0,
        OwnedThread,
        Count
    };

    struct NetworkThreadingCaps {
        bool     supportsHostThread  = false;
        bool     threadSafeSend      = false;
        bool     wakeupSupport       = false;
        bool     supportsPerLanePump = false;
        uint32_t ioThreadCount       = 1;
    };

    struct NetworkBackendCaps {
        bool reliable   = false;
        bool unreliable = false;
        bool ordered    = false;
        bool encryption = false;
        bool client     = false;
        bool server     = false;

        NetworkThreadingCaps threading{};
        uint32_t             maxPayload = 1200;

        bool Supports(DeliveryMode mode) const
        {
            switch (mode) {
            case DeliveryMode::ReliableOrdered:
                return reliable && ordered;
            case DeliveryMode::ReliableUnordered:
                return reliable;
            case DeliveryMode::UnreliableSequenced:
            case DeliveryMode::Unreliable:
                return unreliable;
            case DeliveryMode::Count:
                break;
            }
            return false;
        }
    };

    // Backend-agnostic TLS/mTLS configuration passed via TransportConfig.
    struct TransportTlsConfig {
        bool        enabled    = false;
        bool        verifyPeer = true;
        std::string certPem;
        std::string keyPem;
        std::string caPem;
        std::string certFile;
        std::string keyFile;
        std::string caFile;
        std::string expectedServerName;
    };

    // Deterministic packet-impairment configuration for LoopbackTransport and PIE testing.
    struct NetworkSimulatorConfig {
        bool     enabled       = false;
        uint32_t latencyMs     = 0;
        uint32_t jitterMs      = 0;
        float    dropRate      = 0.0f;
        float    duplicateRate = 0.0f;
        float    reorderRate   = 0.0f;
        uint64_t seed          = 0x9E3779B97F4A7C15ULL;
    };

    struct TransportConfig {
        uint32_t               ioLaneCount       = 1;
        uint32_t               maxPayload        = 0; // 0 uses backend default
        std::string            path              = "/";
        bool                   supportUnreliable = true;
        bool                   simulateEncrypted = false;
        TransportTlsConfig     tls;
        NetworkSimulatorConfig simulator;
        void                  *hub               = nullptr; // optional LoopbackHub* for "loopback"
    };

} // namespace sky::net
