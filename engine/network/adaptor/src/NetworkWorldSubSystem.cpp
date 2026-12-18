//
// Created on 2026/12/13.
//

#include <network/world/NetworkWorldSubSystem.h>

#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <network/world/DynamicReplicatedComponent.h>
#include <network/world/NetIdentityComponent.h>

#include <cmath>
#include <memory>

namespace sky::net {

    void RegisterNetworkWorldMeta(SerializationContext *context)
    {
        if (context == nullptr) {
            return;
        }
        context->Register<NetworkWorldConfig>("NetworkWorldConfig")
            .Member<&NetworkWorldConfig::server>("server")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("Run As Server")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Session")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(10))
            .Member<&NetworkWorldConfig::transportName>("transportName")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("Transport")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Session")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(20))
            .Member<&NetworkWorldConfig::bindAddress>("bindAddress")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("Bind Address")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Session")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(30))
            .Member<&NetworkWorldConfig::connectAddress>("connectAddress")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("Connect Address")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Session")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(40))
            .Member<&NetworkWorldConfig::tickRateHz>("tickRateHz")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("Tick Rate (Hz)")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Replication")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(50))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(1.0))
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX), Any(240.0))
            .Member<&NetworkWorldConfig::maxConnections>("maxConnections")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("Max Connections")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Session")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(60))
            .Member<&NetworkWorldConfig::requireEncryption>("requireEncryption")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("Require Encryption")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Security")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(70))
            .Member<&NetworkWorldConfig::enableCompression>("enableCompression")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("LZ4 Compression")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Replication")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(80))
            .Member<&NetworkWorldConfig::aoiCellSize>("aoiCellSize")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("AoI Cell Size")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Spatial AoI")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(90))
            .Member<&NetworkWorldConfig::aoiEnterRadius>("aoiEnterRadius")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("AoI Enter Radius")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Spatial AoI")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(100))
            .Member<&NetworkWorldConfig::aoiExitRadius>("aoiExitRadius")
            .Property(static_cast<uint32_t>(CommonPropertyKey::LABEL), Any(std::string("AoI Exit Radius")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::CATEGORY), Any(std::string("Spatial AoI")))
            .Property(static_cast<uint32_t>(CommonPropertyKey::ORDER), Any(110));

        NetIdentityComponent::Reflect(context);
        DynamicReplicatedComponent::Reflect(context);
    }

    bool RegisterNetworkWorldSubSystem()
    {
        WorldSubSystemRegistration registration;
        registration.configType        = TypeInfoObj<NetworkWorldConfig>::Get()->RtInfo();
        registration.makeDefaultConfig = []() { return Any(NetworkWorldConfig{}); };
        registration.validate          = [](const Any &cfg, std::string &error) {
            if (!cfg) {
                return true;
            }
            const auto *typed = cfg.GetAsConst<NetworkWorldConfig>();
            if (typed == nullptr) {
                error = "NetworkWorldConfig type mismatch";
                return false;
            }
            if (typed->tickRateHz == 0 || typed->tickRateHz > 240u) {
                error = "tickRateHz must be in [1, 240]";
                return false;
            }
            if (typed->server && typed->maxConnections == 0u) {
                error = "maxConnections must be > 0 in server mode";
                return false;
            }
            if (!std::isfinite(typed->aoiCellSize) || typed->aoiCellSize <= 0.0f) {
                error = "aoiCellSize must be finite and > 0";
                return false;
            }
            if (!std::isfinite(typed->aoiEnterRadius) || typed->aoiEnterRadius < 0.0f) {
                error = "aoiEnterRadius must be finite and >= 0";
                return false;
            }
            if (!std::isfinite(typed->aoiExitRadius) || typed->aoiExitRadius < typed->aoiEnterRadius) {
                error = "aoiExitRadius must be finite and >= aoiEnterRadius";
                return false;
            }
            return true;
        };
        registration.factory = [](World &, const Any &cfg) -> std::unique_ptr<IWorldSubSystem> {
            NetworkWorldConfig resolved;
            if (const auto *typed = cfg.GetAsConst<NetworkWorldConfig>()) {
                resolved = *typed;
            }
            return std::make_unique<NetworkWorldSubSystem>(resolved);
        };
        return WorldSubSystemRegistry::Get().Register(Name(NETWORK_WORLD_SUBSYSTEM_NAME.data()),
                                                      std::move(registration));
    }

    void UnregisterNetworkWorldSubSystem()
    {
        WorldSubSystemRegistry::Get().Unregister(Name(NETWORK_WORLD_SUBSYSTEM_NAME.data()));
    }

    NetworkWorldSubSystem::NetworkWorldSubSystem(const NetworkWorldConfig &config) : config(config) {}

    NetworkWorldSubSystem::~NetworkWorldSubSystem() { session.Stop(); }

    void NetworkWorldSubSystem::OnAttachToWorld(World &world)
    {
        ownerWorld = &world;
        if (world.IsSimulating()) {
            StartSimulation();
        }
    }

    void NetworkWorldSubSystem::OnDetachFromWorld(World & /*world*/)
    {
        session.Stop();
        ownerWorld = nullptr;
    }

    void NetworkWorldSubSystem::OnWorldReset(World & /*world*/)
    {
        session.OnWorldReset();
        session.Stop();
    }

    void NetworkWorldSubSystem::StartSimulation()
    {
        if (ownerWorld == nullptr || session.GetHost() != nullptr) {
            return;
        }
        NetworkWorldSessionConfig sessionCfg;
        sessionCfg.server            = config.server;
        sessionCfg.requireEncryption = config.requireEncryption;
        sessionCfg.enableCompression = config.enableCompression;
        sessionCfg.tickRateHz        = config.tickRateHz;
        sessionCfg.maxConnections    = config.maxConnections;
        sessionCfg.aoiCellSize       = config.aoiCellSize;
        sessionCfg.aoiEnterRadius    = config.aoiEnterRadius;
        sessionCfg.aoiExitRadius     = config.aoiExitRadius;
        sessionCfg.transportName     = config.transportName;
        sessionCfg.bindAddress       = config.bindAddress;
        sessionCfg.connectAddress    = config.connectAddress;
        (void)session.Start(*ownerWorld, sessionCfg, nullptr, false);
    }

    void NetworkWorldSubSystem::StopSimulation() { session.Stop(); }

    void NetworkWorldSubSystem::PreTick(float /*time*/)
    {
        if (session.GetHost() == nullptr) {
            return;
        }
        session.PreWorldTick();
        session.PostTickApply();
    }

    void NetworkWorldSubSystem::Tick(float time)
    {
        if (session.GetHost() == nullptr) {
            return;
        }
        session.PostWorldTick(static_cast<double>(time), true);
    }

} // namespace sky::net
