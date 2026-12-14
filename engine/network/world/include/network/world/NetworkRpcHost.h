//
// Created on 2026/12/15.
//

#pragma once

#include <framework/world/World.h>
#include <network/ConnectionId.h>
#include <network/NetworkHost.h>
#include <network/replication/ReplicationTypes.h>

#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace sky {
    class Actor;
} // namespace sky

namespace sky::net {

    class ReplicationHost;

    enum class RpcKind : uint8_t {
        Server    = 1,
        Client    = 2,
        Multicast = 3,
        Count
    };

    struct RpcContext {
        ConnectionId       senderConnection = INVALID_CONNECTION_ID;
        SessionId          senderSession    = INVALID_SESSION_ID;
        ReplicatedEntityId entity           = 0;
        Actor             *actor            = nullptr;
        uint32_t           rpcId            = 0;
        RpcKind            kind             = RpcKind::Server;
    };

    struct NetworkRpcStats {
        uint64_t sent     = 0;
        uint64_t received = 0;
        uint64_t rejected = 0;
    };

    // Authority-checked Actor Gameplay RPC router over CHANNEL_GAMEPLAY_RPC.
    class NetworkRpcHost final : public IWorldEvent {
    public:
        using RpcHandler = std::function<void(const RpcContext &, std::span<const uint8_t>)>;

        NetworkRpcHost(NetworkHost &host, World &world);
        ~NetworkRpcHost();

        void SetServer(bool isServer) { server = isServer; }

        // Deterministic FNV-1a 32-bit identifier for a named RPC (e.g. "Combat.CastSkill").
        static uint32_t RpcIdFor(std::string_view name);

        void RegisterHandler(uint32_t rpcId, RpcKind allowedKind, bool requireOwner, RpcHandler handler);
        void RegisterHandler(std::string_view name, RpcKind allowedKind, bool requireOwner, RpcHandler handler)
        {
            RegisterHandler(RpcIdFor(name), allowedKind, requireOwner, std::move(handler));
        }
        void UnregisterHandler(uint32_t rpcId);

        // Client -> Server RPC (requires server connection).
        NetResult CallServerRpc(ReplicatedEntityId entity, uint32_t rpcId, std::span<const uint8_t> payload,
                                DeliveryMode mode = DeliveryMode::ReliableOrdered);
        NetResult CallServerRpc(ReplicatedEntityId entity, std::string_view name, std::span<const uint8_t> payload,
                                DeliveryMode mode = DeliveryMode::ReliableOrdered)
        {
            return CallServerRpc(entity, RpcIdFor(name), payload, mode);
        }

        // Server -> Client RPC targeting an explicit connection or the actor's NetIdentityComponent owner.
        NetResult CallClientRpc(ConnectionId target, ReplicatedEntityId entity, uint32_t rpcId,
                                std::span<const uint8_t> payload, DeliveryMode mode = DeliveryMode::ReliableOrdered);
        NetResult CallOwnerClientRpc(ReplicatedEntityId entity, uint32_t rpcId, std::span<const uint8_t> payload,
                                     DeliveryMode mode = DeliveryMode::ReliableOrdered);

        // Server -> all connected clients (or a caller-supplied AoI subset).
        uint32_t CallMulticastRpc(ReplicatedEntityId entity, uint32_t rpcId, std::span<const uint8_t> payload,
                                  DeliveryMode mode = DeliveryMode::ReliableOrdered);
        uint32_t CallMulticastRpc(ReplicatedEntityId entity, uint32_t rpcId, std::span<const uint8_t> payload,
                                  std::span<const ConnectionId> targets,
                                  DeliveryMode mode = DeliveryMode::ReliableOrdered);
        uint32_t CallMulticastRpcForInterested(ReplicatedEntityId entity, uint32_t rpcId,
                                               std::span<const uint8_t> payload, const ReplicationHost &replication,
                                               DeliveryMode mode = DeliveryMode::ReliableOrdered);
        uint32_t CallMulticastRpcForInterested(ReplicatedEntityId entity, std::string_view name,
                                               std::span<const uint8_t> payload, const ReplicationHost &replication,
                                               DeliveryMode mode = DeliveryMode::ReliableOrdered)
        {
            return CallMulticastRpcForInterested(entity, RpcIdFor(name), payload, replication, mode);
        }

        Actor                 *FindActor(ReplicatedEntityId entity) const;
        const NetworkRpcStats &GetStats() const { return stats; }

        // IWorldEvent
        void OnActorAttached(Actor *actor) override;
        void OnActorDetached(Actor *actor) override;

    private:
        struct HandlerEntry {
            RpcKind    allowedKind  = RpcKind::Server;
            bool       requireOwner = true;
            RpcHandler handler;
        };

        void HandleConnect(ConnectionId id);
        void HandleDisconnect(ConnectionId id);
        void HandleMessage(ConnectionId id, ChannelId channel, MessageSequence seq, std::span<const uint8_t> payload);

        NetworkHost &host;
        World       &world;
        bool         server = false;

        NetworkHost::ObserverToken connectObserver    = 0;
        NetworkHost::ObserverToken disconnectObserver = 0;
        ConnectionId               clientConnection   = INVALID_CONNECTION_ID;
        std::unordered_set<ConnectionId, ConnectionIdHash> connections;
        std::unordered_map<ReplicatedEntityId, Actor *>    actorIndex;
        std::unordered_map<uint32_t, HandlerEntry>         handlers;
        NetworkRpcStats                                    stats;
    };

} // namespace sky::net
