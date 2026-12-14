//
// Created on 2026/12/13.
//

#pragma once

#include <network/NetworkHostConfig.h>
#include <network/NetworkTypes.h>

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace sky {
    class SerializationContext;
}

namespace sky::net {
    class NetworkHost;
    class NetworkRpcHost;
    class PredictionHost;
} // namespace sky::net

namespace sky::net::editor {

    enum class NetworkHealthLevel : uint8_t {
        Healthy = 0,
        Warning,
        Critical,
        Count
    };

    // Reflected editor diagnostics configuration (bound directly by ReflectedFormView).
    struct NetworkDiagnosticsConfig {
        uint32_t sampleHistoryLimit = 300;
        float    rttWarnMs          = 100.0f;
        float    rttCriticalMs      = 250.0f;
        float    replTickWarnMs     = 3.0f;
        bool     autoSampleEnabled  = true;
    };

    // Unique reflection metadata owner for Network.Editor configuration types.
    void RegisterNetworkEditorMeta(sky::SerializationContext *context);

    struct NetworkDiagnosticsSample {
        uint64_t         sequence                  = 0;
        uint64_t         timestampMs               = 0;
        double           deltaSeconds              = 0.0;
        NetworkLifecycle lifecycle                 = NetworkLifecycle::Accepting;
        uint32_t         activeConnections         = 0;
        uint32_t         laneCount                 = 1;
        uint32_t         rttMs                     = 0;
        uint64_t         bytesInTotal              = 0;
        uint64_t         bytesOutTotal             = 0;
        double           bytesInPerSec             = 0.0;
        double           bytesOutPerSec            = 0.0;
        uint64_t         messagesDropped           = 0;
        uint64_t         protocolErrors            = 0;
        uint64_t         poolHits                  = 0;
        uint64_t         poolMisses                = 0;
        double           poolHitRatio              = 0.0;
        double           replTickMs                = 0.0;
        uint32_t         replicatedEntities        = 0;
        uint64_t         predictionReconciliations = 0;
        uint64_t         predictionSnaps           = 0;
        uint64_t         rpcSent                   = 0;
        uint64_t         rpcReceived               = 0;
        uint64_t         rpcRejected               = 0;
        uint32_t         maxLaneQueueDepth         = 0;
    };

    // Toolkit-independent rolling diagnostics model for real-time network monitoring in Sandbox/EditorCore.
    class NetworkDiagnosticsModel {
    public:
        explicit NetworkDiagnosticsModel(const NetworkDiagnosticsConfig &cfg = {});

        void SampleFrom(const NetworkHost &host, double deltaSeconds, double replTickMs = 0.0,
                        uint32_t replicatedEntities = 0, const PredictionHost *prediction = nullptr,
                        const NetworkRpcHost *rpc = nullptr);
        void PushSample(const NetworkDiagnosticsSample &sample);
        void Reset();

        const NetworkDiagnosticsConfig &Config() const { return config; }
        NetworkDiagnosticsConfig       &MutableConfig() { return config; }
        void                            SetConfig(const NetworkDiagnosticsConfig &cfg);

        bool                                       HasSamples() const { return !history.empty(); }
        uint64_t                                   SampleCount() const { return sampleCount; }
        const NetworkDiagnosticsSample            &Latest() const { return latest; }
        const std::deque<NetworkDiagnosticsSample> &History() const { return history; }

        double             SmoothedRttMs() const { return smoothedRttMs; }
        double             SmoothedBytesInPerSec() const { return smoothedBytesInPerSec; }
        double             SmoothedBytesOutPerSec() const { return smoothedBytesOutPerSec; }
        NetworkHealthLevel HealthLevel() const;

        // Time-series helpers for Sandbox chart widgets.
        std::vector<double> GetRttSeries() const;
        std::vector<double> GetThroughputOutSeries() const;
        std::vector<double> GetReplTickMsSeries() const;

        std::string FormatSummaryText() const;

    private:
        NetworkDiagnosticsConfig             config;
        std::deque<NetworkDiagnosticsSample> history;
        NetworkDiagnosticsSample             latest;
        uint64_t                             sampleCount            = 0;
        uint64_t                             prevBytesIn            = 0;
        uint64_t                             prevBytesOut           = 0;
        bool                                 hasPrevBytes           = false;
        double                               smoothedRttMs          = 0.0;
        double                               smoothedBytesInPerSec  = 0.0;
        double                               smoothedBytesOutPerSec = 0.0;
    };

} // namespace sky::net::editor
