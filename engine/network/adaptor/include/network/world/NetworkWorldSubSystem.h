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
        bool        server            = true;
        bool        requireEncryption = false;
        bool        enableCompression = false;
        uint32_t    tickRateHz        = 30;
        uint32_t    maxConnections    = 64;
        float       aoiCellSize       = 32.0f;
        float       aoiEnterRadius    = 100.0f;
        float       aoiExitRadius     = 115.0f;
        std::string transportName;
        std::string bindAddress;
        std::string connectAddress;
    };

    // Sole reflection metadata entry point for Network.World (called once by metadata owner / test env).
    void RegisterNetworkWorldMeta(SerializationContext *context);

    bool RegisterNetworkWorldSubSystem();
    void UnregisterNetworkWorldSubSystem();

    // World subsystem activating NetworkWorldSession strictly during simulation with automatic PreTick/Tick/Reset.
    class NetworkWorldSubSystem final : public IWorldSubSystem {
    public:
        explicit NetworkWorldSubSystem(const NetworkWorldConfig &config = {});
        ~NetworkWorldSubSystem() override;

        void OnAttachToWorld(World &world) override;
        void OnDetachFromWorld(World &world) override;
        void OnWorldReset(World &world) override;
        void StartSimulation() override;
        void StopSimulation() override;
        void PreTick(float time) override;
        void Tick(float time) override;

        const NetworkWorldConfig &GetConfig() const { return config; }
        NetworkWorldSession      &GetSession() { return session; }
        const NetworkWorldSession &GetSession() const { return session; }
        NetworkHost              *GetHost() const { return session.GetHost(); }
        ActorReplicationSource   *GetSource() const { return session.GetSource(); }
        ReplicationHost          *GetReplicationHost() const { return session.GetReplicationHost(); }
        NetworkWorldHost         *GetWorldHost() const { return session.GetWorldHost(); }
        NetworkRpcHost           *GetRpcHost() const { return session.GetRpcHost(); }
        UniformGridInterestIndex *GetSpatialIndex() const { return session.GetSpatialIndex(); }

    private:
        World              *ownerWorld = nullptr;
        NetworkWorldConfig  config;
        NetworkWorldSession session;
    };

} // namespace sky::net
