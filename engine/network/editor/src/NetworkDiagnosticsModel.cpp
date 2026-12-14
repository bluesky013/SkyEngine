//
// Created on 2026/12/13.
//

#include <network/editor/NetworkDiagnosticsModel.h>

#include <network/NetworkHost.h>
#include <network/prediction/PredictionHost.h>
#include <network/world/NetworkRpcHost.h>

#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>

#include <algorithm>
#include <cstdio>

namespace sky::net::editor {

    namespace {

        constexpr double EWMA_ALPHA = 0.2;

        const char *HealthToString(NetworkHealthLevel level)
        {
            switch (level) {
            case NetworkHealthLevel::Healthy:
                return "Healthy";
            case NetworkHealthLevel::Warning:
                return "Warning";
            case NetworkHealthLevel::Critical:
                return "Critical";
            case NetworkHealthLevel::Count:
                break;
            }
            return "Unknown";
        }

        const char *LifecycleToString(NetworkLifecycle state)
        {
            switch (state) {
            case NetworkLifecycle::Accepting:
                return "Accepting";
            case NetworkLifecycle::Draining:
                return "Draining";
            case NetworkLifecycle::Closed:
                return "Closed";
            case NetworkLifecycle::Count:
                break;
            }
            return "Unknown";
        }

    } // namespace

    void RegisterNetworkEditorMeta(sky::SerializationContext *context)
    {
        if (context == nullptr) {
            return;
        }
        context->Register<NetworkDiagnosticsConfig>("NetworkDiagnosticsConfig")
            .Member<&NetworkDiagnosticsConfig::autoSampleEnabled>("autoSampleEnabled")
                .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("Auto Sample")))
                .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Sampling")))
                .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(1))
            .Member<&NetworkDiagnosticsConfig::sampleHistoryLimit>("sampleHistoryLimit")
                .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("History Limit")))
                .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Sampling")))
                .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(2))
                .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(16.0))
                .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(3600.0))
                .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_STEP), Any(16.0))
            .Member<&NetworkDiagnosticsConfig::rttWarnMs>("rttWarnMs")
                .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("RTT Warning (ms)")))
                .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Thresholds")))
                .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(3))
                .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(10.0))
                .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(1000.0))
            .Member<&NetworkDiagnosticsConfig::rttCriticalMs>("rttCriticalMs")
                .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("RTT Critical (ms)")))
                .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Thresholds")))
                .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(4))
                .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(20.0))
                .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(2000.0))
            .Member<&NetworkDiagnosticsConfig::replTickWarnMs>("replTickWarnMs")
                .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("Replication Tick Warn (ms)")))
                .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Thresholds")))
                .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(5))
                .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.5))
                .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(33.0));
    }

    NetworkDiagnosticsModel::NetworkDiagnosticsModel(const NetworkDiagnosticsConfig &cfg) : config(cfg) {}

    void NetworkDiagnosticsModel::SetConfig(const NetworkDiagnosticsConfig &cfg)
    {
        config = cfg;
        const size_t limit = std::max<size_t>(1u, config.sampleHistoryLimit);
        while (history.size() > limit) {
            history.pop_front();
        }
    }

    void NetworkDiagnosticsModel::SampleFrom(const NetworkHost &host, double deltaSeconds, double replTickMs,
                                             uint32_t replicatedEntities, const PredictionHost *prediction,
                                             const NetworkRpcHost *rpc)
    {
        if (!config.autoSampleEnabled) {
            return;
        }
        const NetworkHostStats stats = host.GetStats();
        NetworkDiagnosticsSample sample;
        sample.timestampMs        = host.Now();
        sample.deltaSeconds       = deltaSeconds;
        sample.lifecycle          = host.GetLifecycleState();
        sample.activeConnections  = stats.activeConnections;
        sample.laneCount          = stats.laneCount;
        sample.rttMs              = stats.rttMs;
        sample.bytesInTotal       = stats.bytesIn;
        sample.bytesOutTotal      = stats.bytesOut;
        sample.messagesDropped    = stats.messagesDropped;
        sample.protocolErrors     = stats.protocolErrors;
        sample.poolHits           = stats.poolHits;
        sample.poolMisses         = stats.poolMisses;
        sample.replTickMs         = replTickMs;
        sample.replicatedEntities = replicatedEntities;
        for (uint32_t l = 0; l < stats.laneCount; ++l) {
            sample.maxLaneQueueDepth = std::max(sample.maxLaneQueueDepth, stats.lanes[l].queuedInbound);
        }

        const uint64_t poolTotal = stats.poolHits + stats.poolMisses;
        sample.poolHitRatio = poolTotal > 0u ? static_cast<double>(stats.poolHits) / static_cast<double>(poolTotal) : 0.0;

        if (hasPrevBytes && deltaSeconds > 0.0) {
            const uint64_t dIn  = stats.bytesIn >= prevBytesIn ? (stats.bytesIn - prevBytesIn) : 0u;
            const uint64_t dOut = stats.bytesOut >= prevBytesOut ? (stats.bytesOut - prevBytesOut) : 0u;
            sample.bytesInPerSec  = static_cast<double>(dIn) / deltaSeconds;
            sample.bytesOutPerSec = static_cast<double>(dOut) / deltaSeconds;
        }
        prevBytesIn  = stats.bytesIn;
        prevBytesOut = stats.bytesOut;
        hasPrevBytes = true;

        if (prediction != nullptr) {
            const PredictionStats &predStats = prediction->GetStats();
            sample.predictionReconciliations = predStats.reconciliations;
            sample.predictionSnaps           = predStats.snapCorrections;
        }
        if (rpc != nullptr) {
            const NetworkRpcStats &rpcStats = rpc->GetStats();
            sample.rpcSent     = rpcStats.sent;
            sample.rpcReceived = rpcStats.received;
            sample.rpcRejected = rpcStats.rejected;
        }

        PushSample(sample);
    }

    void NetworkDiagnosticsModel::PushSample(const NetworkDiagnosticsSample &inSample)
    {
        NetworkDiagnosticsSample sample = inSample;
        sample.sequence                 = ++sampleCount;
        latest                          = sample;

        if (sampleCount == 1u) {
            smoothedRttMs          = static_cast<double>(sample.rttMs);
            smoothedBytesInPerSec  = sample.bytesInPerSec;
            smoothedBytesOutPerSec = sample.bytesOutPerSec;
        } else {
            smoothedRttMs          += EWMA_ALPHA * (static_cast<double>(sample.rttMs) - smoothedRttMs);
            smoothedBytesInPerSec  += EWMA_ALPHA * (sample.bytesInPerSec - smoothedBytesInPerSec);
            smoothedBytesOutPerSec += EWMA_ALPHA * (sample.bytesOutPerSec - smoothedBytesOutPerSec);
        }

        history.push_back(sample);
        const size_t limit = std::max<size_t>(1u, config.sampleHistoryLimit);
        while (history.size() > limit) {
            history.pop_front();
        }
    }

    void NetworkDiagnosticsModel::Reset()
    {
        history.clear();
        latest                 = {};
        sampleCount            = 0;
        prevBytesIn            = 0;
        prevBytesOut           = 0;
        hasPrevBytes           = false;
        smoothedRttMs          = 0.0;
        smoothedBytesInPerSec  = 0.0;
        smoothedBytesOutPerSec = 0.0;
    }

    NetworkHealthLevel NetworkDiagnosticsModel::HealthLevel() const
    {
        if (history.empty()) {
            return NetworkHealthLevel::Healthy;
        }
        if (static_cast<float>(latest.rttMs) >= config.rttCriticalMs || latest.protocolErrors > 0u) {
            return NetworkHealthLevel::Critical;
        }
        if (static_cast<float>(latest.rttMs) >= config.rttWarnMs ||
            static_cast<float>(latest.replTickMs) > config.replTickWarnMs || latest.messagesDropped > 0u) {
            return NetworkHealthLevel::Warning;
        }
        return NetworkHealthLevel::Healthy;
    }

    std::vector<double> NetworkDiagnosticsModel::GetRttSeries() const
    {
        std::vector<double> series;
        series.reserve(history.size());
        for (const auto &s : history) {
            series.push_back(static_cast<double>(s.rttMs));
        }
        return series;
    }

    std::vector<double> NetworkDiagnosticsModel::GetThroughputOutSeries() const
    {
        std::vector<double> series;
        series.reserve(history.size());
        for (const auto &s : history) {
            series.push_back(s.bytesOutPerSec);
        }
        return series;
    }

    std::vector<double> NetworkDiagnosticsModel::GetReplTickMsSeries() const
    {
        std::vector<double> series;
        series.reserve(history.size());
        for (const auto &s : history) {
            series.push_back(s.replTickMs);
        }
        return series;
    }

    std::string NetworkDiagnosticsModel::FormatSummaryText() const
    {
        char buf[640] = {};
        std::snprintf(buf, sizeof(buf),
                      "Health=%s Lifecycle=%s Conns=%u Lanes=%u(maxQ=%u) RTT=%ums(avg %.1f) "
                      "In=%.1fB/s Out=%.1fB/s PoolHit=%.1f%% Repl=%.2fms(%u) RPC=%llu/%llu(rej=%llu) "
                      "Drops=%llu ProtoErr=%llu",
                      HealthToString(HealthLevel()), LifecycleToString(latest.lifecycle), latest.activeConnections,
                      latest.laneCount, latest.maxLaneQueueDepth, latest.rttMs, smoothedRttMs, smoothedBytesInPerSec,
                      smoothedBytesOutPerSec, latest.poolHitRatio * 100.0, latest.replTickMs,
                      latest.replicatedEntities, static_cast<unsigned long long>(latest.rpcSent),
                      static_cast<unsigned long long>(latest.rpcReceived),
                      static_cast<unsigned long long>(latest.rpcRejected),
                      static_cast<unsigned long long>(latest.messagesDropped),
                      static_cast<unsigned long long>(latest.protocolErrors));
        return std::string(buf);
    }

} // namespace sky::net::editor
