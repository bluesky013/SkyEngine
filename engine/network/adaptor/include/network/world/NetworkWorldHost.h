//
// Created on 2026/12/13.
//

#pragma once

#include <core/util/Uuid.h>
#include <framework/world/World.h>
#include <network/ConnectionId.h>
#include <network/NetworkHost.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sky::net {

    enum class WorldLifecycleMessage : uint8_t {
        ActorSpawn   = 1,
        ActorDespawn = 2,
        Count
    };

    // Host-owned actor lifecycle bridge transmitting 128-bit UUIDs with paced late-join and archetype whitelist.
    class NetworkWorldHost final : public IWorldEvent {
    public:
        static constexpr size_t   MAX_PENDING_OPS      = 4096u;
        static constexpr uint32_t DEFAULT_SPAWNS_TICK  = 32u;

        using ActorSpawnCallback = std::function<void(Actor *, uint32_t archetypeTag, SessionId ownerSession)>;

        NetworkWorldHost(NetworkHost &host, World &world);
        ~NetworkWorldHost();

        void SetServer(bool isServer) { server = isServer; }
        void SetAutoSyncOnConnect(bool enable) { autoSyncOnConnect = enable; }
        void SetMaxLateJoinSpawnsPerTick(uint32_t maxPerTick)
        {
            maxLateJoinSpawnsPerTick = maxPerTick > 0u ? maxPerTick : 1u;
        }
        void SetActorSpawnCallback(ActorSpawnCallback cb) { onActorSpawned = std::move(cb); }

        // Optional spawnable archetype whitelist (empty allows all archetypes; non-empty rejects unlisted tags).
        void AllowArchetype(uint32_t archetypeTag) { allowedArchetypes.insert(archetypeTag); }
        void ClearAllowedArchetypes() { allowedArchetypes.clear(); }

        void     SendActorSpawn(ConnectionId target, const Uuid &actorUuid, uint32_t archetypeTag = 0,
                                SessionId ownerSession = INVALID_SESSION_ID);
        void     BroadcastActorSpawn(const Uuid &actorUuid, uint32_t archetypeTag = 0,
                                     SessionId ownerSession = INVALID_SESSION_ID);
        void     BroadcastActorDespawn(const Uuid &actorUuid);
        void     TrackAuthoritativeActor(const Uuid &actorUuid, uint32_t archetypeTag = 0,
                                         SessionId ownerSession = INVALID_SESSION_ID);
        void     UntrackAuthoritativeActor(const Uuid &actorUuid);
        uint32_t SyncAllActorsTo(ConnectionId target);
        void     QueueSyncAllActorsTo(ConnectionId target);
        uint32_t PumpPendingSyncs();
        size_t   TrackedActorCount() const { return trackedActors.size(); }

        uint32_t  PostTickApply();
        SessionId GetLocalSession() const { return localSession; }
        size_t    PendingOpCount() const { return pendingOps.size(); }
        void      ClearWorldState();

        void OnActorAttached(Actor *actor) override { (void)actor; }
        void OnActorDetached(Actor *actor) override;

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

        std::vector<TrackedActor> CollectSortedTrackedActors() const;
        void HandleConnect(ConnectionId id);
        void HandleDisconnect(ConnectionId id);
        void HandleSession(ConnectionId id, SessionId session);
        void HandleMessage(ConnectionId id, ChannelId channel, MessageSequence seq, std::span<const uint8_t> payload);

        NetworkHost &host;
        World       &world;
        bool         server                   = false;
        bool         autoSyncOnConnect        = true;
        uint32_t     maxLateJoinSpawnsPerTick = DEFAULT_SPAWNS_TICK;

        ObserverToken                                                      connectObserver        = 0;
        ObserverToken                                                      disconnectObserver     = 0;
        ObserverToken                                                      sessionObserver        = 0;
        SessionId                                                          localSession           = INVALID_SESSION_ID;
        ConnectionId                                                       activeServerConnection = INVALID_CONNECTION_ID;
        std::unordered_set<ConnectionId, ConnectionIdHash>                 connections;
        std::unordered_set<ConnectionId, ConnectionIdHash>                 lateJoinSynced;
        std::unordered_map<ConnectionId, std::deque<Uuid>, ConnectionIdHash> pendingLateJoins;
        std::unordered_map<Uuid, TrackedActor>                             trackedActors;
        std::unordered_set<uint32_t>                                       allowedArchetypes;
        std::deque<PendingOp>                                              pendingOps;
        ActorSpawnCallback                                                 onActorSpawned;
    };

} // namespace sky::net
