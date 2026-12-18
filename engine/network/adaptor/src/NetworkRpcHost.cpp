//
// Created on 2026/12/15.
//

#include <network/world/NetworkRpcHost.h>

#include <core/hash/Fnv1a.h>
#include <framework/world/Actor.h>
#include <network/detail/ByteCodec.h>
#include <network/replication/ReplicationHost.h>
#include <network/world/ActorReplicationSource.h>
#include <network/world/NetIdentityComponent.h>

#include <vector>

namespace sky::net {

    namespace {

        constexpr size_t MAX_RPC_PAYLOAD_BYTES = 0xFFFFu;

        bool EncodeRpcFrame(RpcKind kind, ReplicatedEntityId entity, uint32_t rpcId, std::span<const uint8_t> payload,
                            std::vector<uint8_t> &out)
        {
            if (payload.size() > MAX_RPC_PAYLOAD_BYTES) {
                return false;
            }
            out.clear();
            out.reserve(1u + 8u + 4u + 2u + payload.size());
            ByteWriter writer(out);
            writer.U8(static_cast<uint8_t>(kind));
            writer.U64(entity);
            writer.U32(rpcId);
            writer.U16(static_cast<uint16_t>(payload.size()));
            writer.Bytes(payload);
            return true;
        }

    } // namespace

    uint32_t NetworkRpcHost::RpcIdFor(std::string_view name) { return sky::Fnv1a32(name); }

    NetworkRpcHost::NetworkRpcHost(NetworkHost &host, World &world) : host(host), server(host.IsServer())
    {
        for (const auto &actor : world.GetActors()) {
            actorIndex[ActorReplicationSource::EntityIdFor(actor->GetUuid())] = actor.get();
        }
        for (const ConnectionId id : host.GetActiveConnections()) {
            if (server) {
                connections.insert(id);
            } else {
                clientConnection = id;
            }
        }
        WorldEvent::Connect(&world, this);

        connectObserver = host.AddConnectObserver([this](ConnectionId id) { HandleConnect(id); });
        disconnectObserver =
            host.AddDisconnectObserver([this](ConnectionId id, DisconnectReason) { HandleDisconnect(id); });
        host.RegisterChannelHandler(CHANNEL_GAMEPLAY_RPC,
                                    [this](ConnectionId id, ChannelId channel, MessageSequence seq,
                                           std::span<const uint8_t> payload) {
                                        HandleMessage(id, channel, seq, payload);
                                    });
    }

    NetworkRpcHost::~NetworkRpcHost()
    {
        host.UnregisterChannelHandler(CHANNEL_GAMEPLAY_RPC);
        host.RemoveConnectObserver(connectObserver);
        host.RemoveDisconnectObserver(disconnectObserver);
        WorldEvent::DisConnect(this);
    }

    void NetworkRpcHost::RegisterHandler(uint32_t rpcId, RpcKind allowedKind, bool requireOwner, RpcHandler handler)
    {
        if (static_cast<uint8_t>(allowedKind) < static_cast<uint8_t>(RpcKind::Server) ||
            static_cast<uint8_t>(allowedKind) >= static_cast<uint8_t>(RpcKind::Count) || !handler) {
            return;
        }
        handlers[rpcId] = HandlerEntry{allowedKind, requireOwner, std::move(handler)};
    }

    void NetworkRpcHost::UnregisterHandler(uint32_t rpcId) { handlers.erase(rpcId); }

    NetResult NetworkRpcHost::CallServerRpc(ReplicatedEntityId entity, uint32_t rpcId, std::span<const uint8_t> payload,
                                            DeliveryMode mode)
    {
        if (server || !IsValid(clientConnection)) {
            return NetResult::NotConnected;
        }
        std::vector<uint8_t> wire;
        if (!EncodeRpcFrame(RpcKind::Server, entity, rpcId, payload, wire)) {
            return NetResult::PayloadTooLarge;
        }
        const NetResult res = host.Send(clientConnection, CHANNEL_GAMEPLAY_RPC, wire, mode);
        if (res == NetResult::Ok) {
            ++stats.sent;
        }
        return res;
    }

    NetResult NetworkRpcHost::CallClientRpc(ConnectionId target, ReplicatedEntityId entity, uint32_t rpcId,
                                            std::span<const uint8_t> payload, DeliveryMode mode)
    {
        if (!server || !IsValid(target) || !host.IsAuthenticated(target)) {
            return NetResult::NotConnected;
        }
        std::vector<uint8_t> wire;
        if (!EncodeRpcFrame(RpcKind::Client, entity, rpcId, payload, wire)) {
            return NetResult::PayloadTooLarge;
        }
        const NetResult res = host.Send(target, CHANNEL_GAMEPLAY_RPC, wire, mode);
        if (res == NetResult::Ok) {
            ++stats.sent;
        }
        return res;
    }

    NetResult NetworkRpcHost::CallOwnerClientRpc(ReplicatedEntityId entity, uint32_t rpcId,
                                                 std::span<const uint8_t> payload, DeliveryMode mode)
    {
        if (!server) {
            return NetResult::NotConnected;
        }
        Actor *actor = FindActor(entity);
        if (actor == nullptr) {
            return NetResult::NotFound;
        }
        const auto *identity = actor->GetComponent<NetIdentityComponent>();
        if (identity == nullptr || !IsValid(identity->GetOwnerSession())) {
            return NetResult::NotFound;
        }
        const ConnectionId target = host.GetConnection(identity->GetOwnerSession());
        if (!IsValid(target)) {
            return NetResult::NotConnected;
        }
        return CallClientRpc(target, entity, rpcId, payload, mode);
    }

    uint32_t NetworkRpcHost::CallMulticastRpc(ReplicatedEntityId entity, uint32_t rpcId,
                                              std::span<const uint8_t> payload, DeliveryMode mode)
    {
        if (!server) {
            return 0u;
        }
        std::vector<uint8_t> wire;
        if (!EncodeRpcFrame(RpcKind::Multicast, entity, rpcId, payload, wire)) {
            return 0u;
        }
        uint32_t sentCount = 0;
        for (const ConnectionId conn : connections) {
            if (host.IsAuthenticated(conn) && host.Send(conn, CHANNEL_GAMEPLAY_RPC, wire, mode) == NetResult::Ok) {
                ++sentCount;
                ++stats.sent;
            }
        }
        return sentCount;
    }

    uint32_t NetworkRpcHost::CallMulticastRpc(ReplicatedEntityId entity, uint32_t rpcId,
                                              std::span<const uint8_t> payload, std::span<const ConnectionId> targets,
                                              DeliveryMode mode)
    {
        if (!server) {
            return 0u;
        }
        std::vector<uint8_t> wire;
        if (!EncodeRpcFrame(RpcKind::Multicast, entity, rpcId, payload, wire)) {
            return 0u;
        }
        std::unordered_set<ConnectionId, ConnectionIdHash> seen;
        seen.reserve(targets.size());
        uint32_t sentCount = 0;
        for (const ConnectionId conn : targets) {
            if (seen.insert(conn).second && connections.find(conn) != connections.end() &&
                host.IsAuthenticated(conn) && host.Send(conn, CHANNEL_GAMEPLAY_RPC, wire, mode) == NetResult::Ok) {
                ++sentCount;
                ++stats.sent;
            }
        }
        return sentCount;
    }

    uint32_t NetworkRpcHost::CallMulticastRpcForInterested(ReplicatedEntityId entity, uint32_t rpcId,
                                                           std::span<const uint8_t> payload,
                                                           const ReplicationHost &replication, DeliveryMode mode)
    {
        const auto targets = replication.GetConnectionsViewing(entity, false);
        return CallMulticastRpc(entity, rpcId, payload, targets, mode);
    }

    Actor *NetworkRpcHost::FindActor(ReplicatedEntityId entity) const
    {
        const auto it = actorIndex.find(entity);
        return it == actorIndex.end() ? nullptr : it->second;
    }

    void NetworkRpcHost::OnActorAttached(Actor *actor)
    {
        if (actor != nullptr) {
            actorIndex[ActorReplicationSource::EntityIdFor(actor->GetUuid())] = actor;
        }
    }

    void NetworkRpcHost::OnActorDetached(Actor *actor)
    {
        if (actor != nullptr) {
            const ReplicatedEntityId id = ActorReplicationSource::EntityIdFor(actor->GetUuid());
            const auto               it = actorIndex.find(id);
            if (it != actorIndex.end() && it->second == actor) {
                actorIndex.erase(it);
            }
        }
    }

    void NetworkRpcHost::HandleConnect(ConnectionId id)
    {
        if (server) {
            connections.insert(id);
        } else {
            clientConnection = id;
        }
    }

    void NetworkRpcHost::HandleDisconnect(ConnectionId id)
    {
        connections.erase(id);
        if (id == clientConnection) {
            clientConnection = INVALID_CONNECTION_ID;
        }
    }

    void NetworkRpcHost::HandleMessage(ConnectionId id, ChannelId channel, MessageSequence /*seq*/,
                                       std::span<const uint8_t> payload)
    {
        if (channel != CHANNEL_GAMEPLAY_RPC) {
            return;
        }
        ByteReader               reader(payload);
        RpcKind                  kind   = RpcKind::Count;
        uint64_t                 entity = 0;
        uint32_t                 rpcId  = 0;
        uint16_t                 len    = 0;
        std::span<const uint8_t> body;
        if (!ReadEnumChecked(reader, kind, RpcKind::Server) || !reader.U64(entity) || !reader.U32(rpcId) ||
            !reader.U16(len) || !reader.Bytes(len, body) || !reader.Rest().empty()) {
            ++stats.rejected;
            return;
        }

        if (server && kind != RpcKind::Server) {
            ++stats.rejected;
            return;
        }
        if (!server && kind == RpcKind::Server) {
            ++stats.rejected;
            return;
        }

        const auto handlerIt = handlers.find(rpcId);
        if (handlerIt == handlers.end() || handlerIt->second.allowedKind != kind) {
            ++stats.rejected;
            return;
        }

        const SessionId senderSession = host.GetSession(id);
        if (server && (!host.IsAuthenticated(id) || !IsValid(senderSession))) {
            ++stats.rejected;
            return;
        }

        Actor *actor = FindActor(entity);
        if (server && handlerIt->second.requireOwner) {
            const auto *identity = actor != nullptr ? actor->GetComponent<NetIdentityComponent>() : nullptr;
            if (identity == nullptr || identity->GetOwnerSession() != senderSession) {
                ++stats.rejected;
                return;
            }
        }

        RpcContext ctx;
        ctx.senderConnection = id;
        ctx.senderSession    = senderSession;
        ctx.entity           = entity;
        ctx.actor            = actor;
        ctx.rpcId            = rpcId;
        ctx.kind             = kind;

        ++stats.received;
        const RpcHandler fn = handlerIt->second.handler;
        fn(ctx, body);
    }

} // namespace sky::net
