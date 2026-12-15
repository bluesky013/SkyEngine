//
// Created on 2026/12/13.
//

#pragma once

#include <core/util/Uuid.h>
#include <network/ConnectionId.h>
#include <network/NetworkHost.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace sky {
    class Actor;
    class World;
} // namespace sky

namespace sky::net {

    enum class WorldLifecycleMessage : uint8_t {
        ActorSpawn   = 1,
        ActorDespawn = 2,
        Count
    };

    // Host-owned actor lifecycle bridge: transmits full 128-bit actor UUIDs over a reliable channel and
    // applies structural World mutations strictly in PostTickApply() outside World::Tick().
    class NetworkWorldHost {
    public:
        using ActorSpawnCallback = std::function<void(Actor *, uint32_t archetypeTag, SessionId ownerSession)>;

        NetworkWorldHost(NetworkHost &host, World &world);
        ~NetworkWorldHost();

        void SetServer(bool isServer) { server = isServer; }
        void SetAutoSyncOnConnect(bool enable) { autoSyncOnConnect = enable; }
        void SetActorSpawnCallback(ActorSpawnCallback cb) { onActorSpawned = std::move(cb); }

        // Server: send authoritative actor spawn/despawn to one connection or all connected peers.
        void     SendActorSpawn(ConnectionId target, const Uuid &actorUuid, uint32_t archetypeTag = 0,
                                SessionId ownerSession = INVALID_SESSION_ID);
        void     BroadcastActorSpawn(const Uuid &actorUuid, uint32_t archetypeTag = 0,
                                     SessionId ownerSession = INVALID_SESSION_ID);
        void     BroadcastActorDespawn(const Uuid &actorUuid);
        void     TrackAuthoritativeActor(const Uuid &actorUuid, uint32_t archetypeTag = 0,
                                         SessionId ownerSession = INVALID_SESSION_ID);
        void     UntrackAuthoritativeActor(const Uuid &actorUuid);
        uint32_t SyncAllActorsTo(ConnectionId target);
        size_t   TrackedActorCount() const { return trackedActors.size(); }

        // Client: apply buffered spawn/despawn operations on the main thread after World::Tick().
        uint32_t  PostTickApply();
        SessionId GetLocalSession() const { return localSession; }

        size_t PendingOpCount() const { return pendingOps.size(); }

    private:
        struct PendingOp {
            WorldLifecycleMessage kind         = WorldLifecycleMessage::ActorSpawn;
            Uuid                  actorUuid{};
            uint32_t              archetypeTag = 0;
            SessionId             ownerSession = INVALID_SESSION_ID;
        };

        struct TrackedActor {
            Uuid      actorUuid{};
            uint32_t  archetypeTag = 0;
            SessionId ownerSession = INVALID_SESSION_ID;
        };

        void HandleConnect(ConnectionId id);
        void HandleDisconnect(ConnectionId id);
        void HandleMessage(ConnectionId id, ChannelId channel, MessageSequence seq, std::span<const uint8_t> payload);

        NetworkHost &host;
        World       &world;
        bool         server            = false;
        bool         autoSyncOnConnect = true;

        NetworkHost::ObserverToken connectObserver    = 0;
        NetworkHost::ObserverToken disconnectObserver = 0;
        NetworkHost::ObserverToken sessionObserver    = 0;
        SessionId                  localSession       = INVALID_SESSION_ID;
        std::unordered_set<ConnectionId, ConnectionIdHash> connections;
        std::unordered_map<Uuid, TrackedActor>             trackedActors;
        std::deque<PendingOp>                              pendingOps;
        ActorSpawnCallback                                 onActorSpawned;
    };

} // namespace sky::net
