//
// Created on 2026/12/13.
//

#pragma once

#include <network/NetworkHost.h>
#include <network/cluster/ClusterProtocol.h>

#include <cstdint>
#include <functional>
#include <span>
#include <unordered_map>
#include <vector>

namespace sky::net {

    // Asynchronous request/response and push-event cluster node layered over NetworkHost (no exceptions).
    class ClusterNode {
    public:
        using RequestHandler        = std::function<ClusterStatus(ConnectionId, std::span<const uint8_t>, std::vector<uint8_t> &)>;
        using EventHandler          = std::function<void(ConnectionId, std::span<const uint8_t>)>;
        using ResponseCallback      = std::function<void(ClusterStatus, std::span<const uint8_t>)>;
        using EntityHandoverHandler = std::function<ClusterStatus(ConnectionId, const EntityHandoverPacket &)>;

        explicit ClusterNode(NetworkHost &host);
        ~ClusterNode();

        void RegisterRequestHandler(uint16_t msgType, RequestHandler handler);
        void UnregisterRequestHandler(uint16_t msgType);
        void RegisterEventHandler(uint16_t msgType, EventHandler handler);
        void UnregisterEventHandler(uint16_t msgType);

        uint64_t  SendRequest(ConnectionId target, uint16_t msgType, std::span<const uint8_t> payload,
                              uint32_t timeoutMs, ResponseCallback onReply);
        NetResult SendEvent(ConnectionId target, uint16_t msgType, std::span<const uint8_t> payload);

        // Expires timed-out pending requests using host.Now().
        void Update();

        // Standard engine integrations: hot-rotate ResumeKeyRing and propagate session revocations.
        void      BindKeyRingSync(NetworkHost &gameHost);
        void      UnbindKeyRingSync();
        void      BindSessionRevocation(NetworkHost &gameHost);
        void      UnbindSessionRevocation();
        NetResult SendKeyRingPush(ConnectionId target, const ResumeKeyRing &ring);
        NetResult SendSessionRevoke(ConnectionId target, SessionId session, uint64_t expiresAtMs = 0);

        // Seamless zone handover: transfers authoritative entity state with explicit server-to-server ACK.
        void     BindEntityHandover(EntityHandoverHandler handler);
        void     UnbindEntityHandover();
        uint64_t SendEntityHandover(ConnectionId target, const EntityHandoverPacket &packet, uint32_t timeoutMs,
                                    ResponseCallback onReply);

        size_t PendingRequestCount() const { return pending.size(); }

    private:
        struct PendingRequest {
            ConnectionId     target     = INVALID_CONNECTION_ID;
            uint64_t         deadlineMs = 0;
            ResponseCallback onReply;
        };

        void HandleMessage(ConnectionId id, ChannelId channel, MessageSequence seq, std::span<const uint8_t> payload);
        void HandleDisconnect(ConnectionId id);

        NetworkHost               &host;
        NetworkHost::ObserverToken disconnectObserver = 0;
        uint64_t                   nextRequestId      = 0;

        std::unordered_map<uint16_t, RequestHandler> handlers;
        std::unordered_map<uint16_t, EventHandler>   eventHandlers;
        std::unordered_map<uint64_t, PendingRequest> pending;
    };

} // namespace sky::net
