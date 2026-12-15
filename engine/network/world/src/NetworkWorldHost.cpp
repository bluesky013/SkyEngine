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

    NetworkWorldHost::NetworkWorldHost(NetworkHost &host, World &world) : host(host), world(world)
    {
        connectObserver    = host.AddConnectObserver([this](ConnectionId id) { HandleConnect(id); });
        disconnectObserver = host.AddDisconnectObserver([this](ConnectionId id, DisconnectReason) { HandleDisconnect(id); });
        sessionObserver = host.AddSessionObserver([this](ConnectionId, SessionId session) {
            if (!server) {
                localSession = session;
                // Refresh client proxy roles if any actors spawned before HelloAck completed.
                for (const auto &actor : this->world.GetActors()) {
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
        });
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
    }

    void NetworkWorldHost::SendActorSpawn(ConnectionId target, const Uuid &actorUuid, uint32_t archetypeTag,
                                          SessionId ownerSession)
    {
        if (!server || !IsValid(target)) {
            return;
        }
        std::vector<uint8_t> msg;
        EncodeSpawn(actorUuid, archetypeTag, ownerSession, msg);
        host.Send(target, CHANNEL_WORLD_LIFECYCLE, msg, DeliveryMode::ReliableOrdered);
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
            host.Send(conn, CHANNEL_WORLD_LIFECYCLE, msg, DeliveryMode::ReliableOrdered);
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
            host.Send(conn, CHANNEL_WORLD_LIFECYCLE, msg, DeliveryMode::ReliableOrdered);
        }
    }

    void NetworkWorldHost::TrackAuthoritativeActor(const Uuid &actorUuid, uint32_t archetypeTag, SessionId ownerSession)
    {
        trackedActors[actorUuid] = TrackedActor{actorUuid, archetypeTag, ownerSession};
    }

    void NetworkWorldHost::UntrackAuthoritativeActor(const Uuid &actorUuid)
    {
        trackedActors.erase(actorUuid);
    }

    uint32_t NetworkWorldHost::SyncAllActorsTo(ConnectionId target)
    {
        if (!server || !IsValid(target) || trackedActors.empty()) {
            return 0u;
        }
        std::vector<TrackedActor> ordered;
        ordered.reserve(trackedActors.size());
        for (const auto &entry : trackedActors) {
            ordered.push_back(entry.second);
        }
        std::sort(ordered.begin(), ordered.end(), [](const TrackedActor &a, const TrackedActor &b) {
            return a.actorUuid.word[0] != b.actorUuid.word[0] ? a.actorUuid.word[0] < b.actorUuid.word[0]
                                                              : a.actorUuid.word[1] < b.actorUuid.word[1];
        });
        for (const auto &item : ordered) {
            SendActorSpawn(target, item.actorUuid, item.archetypeTag, item.ownerSession);
        }
        return static_cast<uint32_t>(ordered.size());
    }

    uint32_t NetworkWorldHost::PostTickApply()
    {
        uint32_t applied = 0;
        std::deque<PendingOp> ops;
        ops.swap(pendingOps);

        for (const auto &op : ops) {
            if (op.kind == WorldLifecycleMessage::ActorSpawn) {
                Actor *actor = world.GetActorByUuid(op.actorUuid);
                if (actor == nullptr) {
                    actor = world.CreateActor(op.actorUuid);
                }
                if (actor != nullptr) {
                    auto *identity = actor->GetComponent<NetIdentityComponent>();
                    if (identity == nullptr) {
                        identity = actor->AddComponent<NetIdentityComponent>();
                    }
                    if (identity != nullptr) {
                        identity->SetOwnerSession(op.ownerSession);
                        identity->SetArchetypeTag(op.archetypeTag);
                        const bool ownedLocally =
                            IsValid(localSession) && IsValid(op.ownerSession) && op.ownerSession == localSession;
                        identity->SetNetRole(ownedLocally ? NetAuthorityRole::AutonomousProxy
                                                          : NetAuthorityRole::SimulatedProxy);
                    }
                    if (onActorSpawned) {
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
            if (autoSyncOnConnect && !trackedActors.empty()) {
                SyncAllActorsTo(id);
            }
        }
    }

    void NetworkWorldHost::HandleDisconnect(ConnectionId id)
    {
        connections.erase(id);
    }

    void NetworkWorldHost::HandleMessage(ConnectionId /*id*/, ChannelId channel, MessageSequence /*seq*/,
                                         std::span<const uint8_t> payload)
    {
        if (server || channel != CHANNEL_WORLD_LIFECYCLE) {
            return;
        }
        ByteReader reader(payload);
        WorldLifecycleMessage kind = WorldLifecycleMessage::ActorSpawn;
        if (!ReadEnumChecked(reader, kind, WorldLifecycleMessage::ActorSpawn)) {
            return;
        }
        uint64_t w0 = 0;
        uint64_t w1 = 0;
        if (!reader.U64(w0) || !reader.U64(w1)) {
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
