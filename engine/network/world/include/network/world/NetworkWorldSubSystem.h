//
// Created on 2026/12/13.
//

#pragma once

#include <framework/world/World.h>
#include <network/world/NetworkWorldSession.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace sky {
    class SerializationContext;
} // namespace sky

namespace sky::net {

    inline constexpr std::string_view NETWORK_WORLD_SUBSYSTEM_NAME = "NetworkWorld";

    struct NetworkWorldConfig {
        bool        server         = true;
        uint32_t    tickRateHz     = 30;
        uint32_t    maxConnections = 64;
        float       aoiCellSize    = 32.0f;
        float       aoiEnterRadius = 100.0f;
        float       aoiExitRadius  = 115.0f;
        std::string bindAddress;
        std::string connectAddress;
    };

    // Sole reflection metadata entry point for NetworkWorldConfig (called once by metadata owner / test env).
    void RegisterNetworkWorldMeta(SerializationContext *context);

    // Registers / unregisters the NetworkWorld subsystem factory with WorldSubSystemRegistry.
    bool RegisterNetworkWorldSubSystem();
    void UnregisterNetworkWorldSubSystem();

    // World subsystem delegating its networking pipeline to NetworkWorldSession.
    class NetworkWorldSubSystem final : public IWorldSubSystem {
    public:
        explicit NetworkWorldSubSystem(const NetworkWorldConfig &config = {});
        ~NetworkWorldSubSystem() override;

        void OnAttachToWorld(World &world) override;
        void OnDetachFromWorld(World &world) override;
        void Tick(float time) override;

        // Caller MUST invoke after World::Tick() on the main thread to apply buffered actor spawn/despawn.
        uint32_t PostTickApply();

        const NetworkWorldConfig &GetConfig() const { return config; }
        NetworkHost              *GetHost() const { return session.GetHost(); }
        ActorReplicationSource   *GetSource() const { return session.GetSource(); }
        ReplicationHost          *GetReplicationHost() const { return session.GetReplicationHost(); }
        NetworkWorldHost         *GetWorldHost() const { return session.GetWorldHost(); }
        UniformGridInterestIndex *GetSpatialIndex() const { return session.GetSpatialIndex(); }

    private:
        NetworkWorldConfig  config;
        NetworkWorldSession session;
    };

} // namespace sky::net
