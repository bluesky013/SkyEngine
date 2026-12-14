//
// Created on 2026/12/13.
//

#include <network/world/NetworkWorldSubSystem.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <network/world/DynamicReplicatedComponent.h>
#include <network/world/NetIdentityComponent.h>
#include <network/world/NetworkScriptFacade.h>

#include <memory>

namespace sky::net {

    void RegisterNetworkWorldMeta(SerializationContext *context)
    {
        if (context == nullptr) {
            return;
        }
        context->Register<NetworkWorldConfig>("NetworkWorldConfig")
            .Member<&NetworkWorldConfig::server>("server")
            .Member<&NetworkWorldConfig::tickRateHz>("tickRateHz")
            .Member<&NetworkWorldConfig::maxConnections>("maxConnections")
            .Member<&NetworkWorldConfig::aoiCellSize>("aoiCellSize")
            .Member<&NetworkWorldConfig::aoiEnterRadius>("aoiEnterRadius")
            .Member<&NetworkWorldConfig::aoiExitRadius>("aoiExitRadius")
            .Member<&NetworkWorldConfig::bindAddress>("bindAddress")
            .Member<&NetworkWorldConfig::connectAddress>("connectAddress");

        context->Register<ScriptNetworkEvent>("ScriptNetworkEvent")
            .Member<&ScriptNetworkEvent::kind>("kind")
            .Member<&ScriptNetworkEvent::connectionHandle>("connectionHandle")
            .Member<&ScriptNetworkEvent::sessionId>("sessionId")
            .Member<&ScriptNetworkEvent::entityId>("entityId")
            .Member<&ScriptNetworkEvent::channel>("channel")
            .Member<&ScriptNetworkEvent::rpcId>("rpcId")
            .Member<&ScriptNetworkEvent::reason>("reason")
            .Member<&ScriptNetworkEvent::fieldName>("fieldName")
            .Member<&ScriptNetworkEvent::payload>("payload");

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
            if (typed->tickRateHz == 0) {
                error = "tickRateHz must be > 0";
                return false;
            }
            if (typed->aoiCellSize <= 0.0f) {
                error = "aoiCellSize must be > 0";
                return false;
            }
            if (typed->aoiExitRadius < typed->aoiEnterRadius) {
                error = "aoiExitRadius must be >= aoiEnterRadius";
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

    NetworkWorldSubSystem::~NetworkWorldSubSystem()
    {
        session.Stop();
    }

    void NetworkWorldSubSystem::OnAttachToWorld(World &world)
    {
        NetworkWorldSessionConfig sessionCfg;
        sessionCfg.server         = config.server;
        sessionCfg.tickRateHz     = config.tickRateHz;
        sessionCfg.maxConnections = config.maxConnections;
        sessionCfg.aoiCellSize    = config.aoiCellSize;
        sessionCfg.bindAddress    = config.bindAddress;
        sessionCfg.connectAddress = config.connectAddress;
        session.Start(world, sessionCfg, nullptr, false);
    }

    void NetworkWorldSubSystem::OnDetachFromWorld(World & /*world*/)
    {
        session.Stop();
    }

    void NetworkWorldSubSystem::Tick(float time)
    {
        if (session.GetHost() == nullptr) {
            return;
        }
        session.PreWorldTick();
        session.PostWorldTick(static_cast<double>(time), false);
    }

    uint32_t NetworkWorldSubSystem::PostTickApply()
    {
        return session.PostTickApply();
    }

} // namespace sky::net
