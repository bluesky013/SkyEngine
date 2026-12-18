//
// Created on 2026/12/13.
//

#include <network/world/NetworkWorldHost.h>

#include <framework/world/Actor.h>
#include <framework/world/World.h>
#include <network/detail/ByteCodec.h>
#include <network/world/NetIdentityComponent.h>

#include <algorithm>
#include <vector>

namespace sky::net {

    namespace {

        void EncodeSpawn(const Uuid &actorUuid, uint32_t archetypeTag, SessionId ownerSession, std::vector<uint8_t> &out)
        {
            out.clear();
            ByteWriter writer(out);
            writer.U8(static_cast<uint8_t>(WorldLifecycleMessage::ActorSpawn));
            writer.U64(actorUuid.word[0]);
            writer.U64(actorUuid.word[1]);
            writer.U32(archetypeTag);
            writer.U64(ownerSession.value);
        }

        void EncodeDespawn(const Uuid &actorUuid, std::vector<uint8_t> &out)
        {
            out.clear();
            ByteWriter writer(out);
            writer.U8(static_cast<uint8_t>(WorldLifecycleMessage::ActorDespawn));
            writer.U64(actorUuid.word[0]);
            writer.U64(actorUuid.word[1]);
        }

    } // namespace

    NetworkWorldHost::NetworkWorldHost(NetworkHost &host, World &world)
        : host(host), world(world), server(host.IsServer())
    {
        for (const ConnectionId id : host.GetActiveConnections()) {
            if (server) {
                connections.insert(id);
            } else {
                activeServerConnection = id;
            }
        }
        WorldEvent::Connect(&world, this);
        connectObserver = host.AddConnectObserver([this](ConnectionId id) { HandleConnect(id); });
        disconnectObserver =
            host.AddDisconnectObserver([this](ConnectionId id, DisconnectReason) { HandleDisconnect(id); });
        sessionObserver = host.AddSessionObserver([this](ConnectionId id, SessionId session) { HandleSession(id, session); });
        host.RegisterChannelHandler(CHANNEL_WORLD_LIFECYCLE,
                                    [this](ConnectionId id, ChannelId channel, MessageSequence seq,
                                           std::span<const uint8_t> payload) {
                                        HandleMessage(id, channel, seq, payload);
                                    });
    }

    NetworkWorldHost::~NetworkWorldHost()
    {
        host.UnregisterChannelHandler(CHANNEL_WORLD_LIFECYCLE);
        host.RemoveSessionObserver(sessionObserver);
        host.RemoveConnectObserver(connectObserver);
        host.RemoveDisconnectObserver(disconnectObserver);
        WorldEvent::DisConnect(this);
    }

    void NetworkWorldHost::ClearWorldState()
    {
        trackedActors.clear();
        pendingOps.clear();
        pendingLateJoins.clear();
        lateJoinSynced.clear();
    }

    void NetworkWorldHost::OnActorDetached(Actor *actor)
    {
        if (actor != nullptr) {
            trackedActors.erase(actor->GetUuid());
        }
    }

    void NetworkWorldHost::SendActorSpawn(ConnectionId target, const Uuid &actorUuid, uint32_t archetypeTag,
                                          SessionId ownerSession)
    {
        if (!server || !IsValid(target)) {
            return;
        }
        std::vector<uint8_t> msg;
        EncodeSpawn(actorUuid, archetypeTag, ownerSession, msg);
        (void)host.Send(target, CHANNEL_WORLD_LIFECYCLE, msg, DeliveryMode::ReliableOrdered);
    }

    void NetworkWorldHost::BroadcastActorSpawn(const Uuid &actorUuid, uint32_t archetypeTag, SessionId ownerSession)
    {
        if (!server) {
            return;
        }
        TrackAuthoritativeActor(actorUuid, archetypeTag, ownerSession);
        std::vector<uint8_t> msg;
        EncodeSpawn(actorUuid, archetypeTag, ownerSession, msg);
        for (const ConnectionId conn : connections) {
            if (host.IsAuthenticated(conn)) {
                (void)host.Send(conn, CHANNEL_WORLD_LIFECYCLE, msg, DeliveryMode::ReliableOrdered);
            }
        }
    }

    void NetworkWorldHost::BroadcastActorDespawn(const Uuid &actorUuid)
    {
        if (!server) {
            return;
        }
        UntrackAuthoritativeActor(actorUuid);
        std::vector<uint8_t> msg;
        EncodeDespawn(actorUuid, msg);
        for (const ConnectionId conn : connections) {
            if (host.IsAuthenticated(conn)) {
                (void)host.Send(conn, CHANNEL_WORLD_LIFECYCLE, msg, DeliveryMode::ReliableOrdered);
            }
        }
    }

    void NetworkWorldHost::TrackAuthoritativeActor(const Uuid &actorUuid, uint32_t archetypeTag, SessionId ownerSession)
    {
        if (actorUuid == Uuid{}) {
            return;
        }
        trackedActors[actorUuid] = TrackedActor{actorUuid, archetypeTag, ownerSession};
        if (Actor *actor = world.GetActorByUuid(actorUuid)) {
            auto *identity = actor->GetComponent<NetIdentityComponent>();
            if (identity == nullptr) {
                identity = actor->AddComponent<NetIdentityComponent>();
            }
            if (identity != nullptr) {
                identity->SetNetRole(NetAuthorityRole::Authority);
                identity->SetArchetypeTag(archetypeTag);
                identity->SetOwnerSession(ownerSession);
            }
        }
    }

    void NetworkWorldHost::UntrackAuthoritativeActor(const Uuid &actorUuid)
    {
        trackedActors.erase(actorUuid);
    }

    std::vector<NetworkWorldHost::TrackedActor> NetworkWorldHost::CollectSortedTrackedActors() const
    {
        std::vector<TrackedActor> ordered;
        ordered.reserve(trackedActors.size());
        for (const auto &entry : trackedActors) {
            ordered.push_back(entry.second);
        }
        std::sort(ordered.begin(), ordered.end(),
                  [](const TrackedActor &a, const TrackedActor &b) { return a.actorUuid < b.actorUuid; });
        return ordered;
    }

    uint32_t NetworkWorldHost::SyncAllActorsTo(ConnectionId target)
    {
        if (!server || !IsValid(target) || trackedActors.empty()) {
            return 0u;
        }
        const auto ordered = CollectSortedTrackedActors();
        for (const auto &item : ordered) {
            SendActorSpawn(target, item.actorUuid, item.archetypeTag, item.ownerSession);
        }
        return static_cast<uint32_t>(ordered.size());
    }

    void NetworkWorldHost::QueueSyncAllActorsTo(ConnectionId target)
    {
        if (!server || !IsValid(target) || trackedActors.empty()) {
            return;
        }
        const auto ordered = CollectSortedTrackedActors();
        auto      &queue   = pendingLateJoins[target];
        queue.clear();
        for (const auto &item : ordered) {
            queue.push_back(item.actorUuid);
        }
    }

    uint32_t NetworkWorldHost::PumpPendingSyncs()
    {
        if (!server || pendingLateJoins.empty()) {
            return 0u;
        }
        uint32_t sentTotal = 0u;
        for (auto it = pendingLateJoins.begin(); it != pendingLateJoins.end();) {
            if (connections.find(it->first) == connections.end()) {
                it = pendingLateJoins.erase(it);
                continue;
            }
            uint32_t sentForConn = 0u;
            while (!it->second.empty() && sentForConn < maxLateJoinSpawnsPerTick) {
                const Uuid actorUuid = it->second.front();
                it->second.pop_front();
                const auto liveIt = trackedActors.find(actorUuid);
                if (liveIt == trackedActors.end()) {
                    continue;
                }
                // Always read current authoritative metadata so live updates are never clobbered by stale copies.
                SendActorSpawn(it->first, liveIt->second.actorUuid, liveIt->second.archetypeTag,
                               liveIt->second.ownerSession);
                ++sentForConn;
                ++sentTotal;
            }
            if (it->second.empty()) {
                it = pendingLateJoins.erase(it);
            } else {
                ++it;
            }
        }
        return sentTotal;
    }

    uint32_t NetworkWorldHost::PostTickApply()
    {
        uint32_t              applied = 0;
        std::deque<PendingOp> ops;
        ops.swap(pendingOps);

        for (const auto &op : ops) {
            if (op.kind == WorldLifecycleMessage::ActorSpawn) {
                if (!allowedArchetypes.empty() && allowedArchetypes.find(op.archetypeTag) == allowedArchetypes.end()) {
                    continue;
                }
                Actor     *actor      = world.GetActorByUuid(op.actorUuid);
                const bool newlySpawn = (actor == nullptr);
                if (newlySpawn) {
                    actor = world.CreateActor(op.actorUuid);
                }
                if (actor != nullptr) {
                    auto *identity = actor->GetComponent<NetIdentityComponent>();
                    if (identity == nullptr) {
                        identity = actor->AddComponent<NetIdentityComponent>();
                    }
                    if (identity != nullptr && !identity->HasAuthority()) {
                        identity->SetOwnerSession(op.ownerSession);
                        identity->SetArchetypeTag(op.archetypeTag);
                        const bool ownedLocally =
                            IsValid(localSession) && IsValid(op.ownerSession) && op.ownerSession == localSession;
                        identity->SetNetRole(ownedLocally ? NetAuthorityRole::AutonomousProxy
                                                          : NetAuthorityRole::SimulatedProxy);
                    }
                    if (newlySpawn && onActorSpawned) {
                        onActorSpawned(actor, op.archetypeTag, op.ownerSession);
                    }
                }
                ++applied;
            } else if (op.kind == WorldLifecycleMessage::ActorDespawn) {
                if (Actor *actor = world.GetActorByUuid(op.actorUuid)) {
                    auto owned = world.DetachFromWorld(actor);
                    (void)owned;
                }
                ++applied;
            }
        }
        return applied;
    }

    void NetworkWorldHost::HandleConnect(ConnectionId id)
    {
        if (server) {
            connections.insert(id);
            if (autoSyncOnConnect && !trackedActors.empty() && host.IsAuthenticated(id) &&
                lateJoinSynced.insert(id).second) {
                QueueSyncAllActorsTo(id);
                PumpPendingSyncs();
            }
        } else {
            activeServerConnection = id;
        }
    }

    void NetworkWorldHost::HandleDisconnect(ConnectionId id)
    {
        connections.erase(id);
        pendingLateJoins.erase(id);
        lateJoinSynced.erase(id);
        if (!server && id == activeServerConnection) {
            activeServerConnection = INVALID_CONNECTION_ID;
            localSession           = INVALID_SESSION_ID;
        }
    }

    void NetworkWorldHost::HandleSession(ConnectionId id, SessionId session)
    {
        if (server) {
            connections.insert(id);
            if (autoSyncOnConnect && !trackedActors.empty() && lateJoinSynced.insert(id).second) {
                QueueSyncAllActorsTo(id);
                PumpPendingSyncs();
            }
            return;
        }
        activeServerConnection = id;
        localSession           = session;
        for (const auto &actor : world.GetActors()) {
            if (auto *identity = actor->GetComponent<NetIdentityComponent>()) {
                if (!identity->HasAuthority()) {
                    const bool ownedLocally = IsValid(localSession) && IsValid(identity->GetOwnerSession()) &&
                                              identity->GetOwnerSession() == localSession;
                    identity->SetNetRole(ownedLocally ? NetAuthorityRole::AutonomousProxy
                                                      : NetAuthorityRole::SimulatedProxy);
                }
            }
        }
    }

    void NetworkWorldHost::HandleMessage(ConnectionId id, ChannelId channel, MessageSequence /*seq*/,
                                         std::span<const uint8_t> payload)
    {
        if (server || channel != CHANNEL_WORLD_LIFECYCLE) {
            return;
        }
        if (pendingOps.size() >= MAX_PENDING_OPS) {
            host.Disconnect(id, DisconnectReason::Backpressure);
            return;
        }
        ByteReader            reader(payload);
        WorldLifecycleMessage kind = WorldLifecycleMessage::ActorSpawn;
        if (!ReadEnumChecked(reader, kind, WorldLifecycleMessage::ActorSpawn)) {
            return;
        }
        uint64_t w0 = 0;
        uint64_t w1 = 0;
        if (!reader.U64(w0) || !reader.U64(w1) || (w0 == 0ull && w1 == 0ull)) {
            return;
        }
        PendingOp op;
        op.kind              = kind;
        op.actorUuid.word[0] = w0;
        op.actorUuid.word[1] = w1;
        if (kind == WorldLifecycleMessage::ActorSpawn) {
            uint32_t archetypeTag = 0;
            uint64_t ownerSession = 0;
            if (!reader.U32(archetypeTag) || !reader.U64(ownerSession)) {
                return;
            }
            op.archetypeTag = archetypeTag;
            op.ownerSession = SessionId{ownerSession};
        }
        if (!reader.Rest().empty()) {
            return;
        }
        pendingOps.push_back(op);
    }

} // namespace sky::net
