//
// Created on 2026/12/13.
//

#include <network/cluster/ClusterNode.h>

namespace sky::net {

    ClusterNode::ClusterNode(NetworkHost &host) : host(host)
    {
        disconnectObserver =
            host.AddDisconnectObserver([this](ConnectionId id, DisconnectReason) { HandleDisconnect(id); });
        host.RegisterChannelHandler(CHANNEL_CLUSTER_RPC,
                                    [this](ConnectionId id, ChannelId channel, MessageSequence seq,
                                           std::span<const uint8_t> payload) {
                                        HandleMessage(id, channel, seq, payload);
                                    });
    }

    ClusterNode::~ClusterNode()
    {
        host.UnregisterChannelHandler(CHANNEL_CLUSTER_RPC);
        host.RemoveDisconnectObserver(disconnectObserver);
    }

    void ClusterNode::RegisterRequestHandler(uint16_t msgType, RequestHandler handler)
    {
        handlers[msgType] = std::move(handler);
    }

    void ClusterNode::UnregisterRequestHandler(uint16_t msgType)
    {
        handlers.erase(msgType);
    }

    void ClusterNode::RegisterEventHandler(uint16_t msgType, EventHandler handler)
    {
        eventHandlers[msgType] = std::move(handler);
    }

    void ClusterNode::UnregisterEventHandler(uint16_t msgType)
    {
        eventHandlers.erase(msgType);
    }

    uint64_t ClusterNode::SendRequest(ConnectionId target, uint16_t msgType, std::span<const uint8_t> payload,
                                      uint32_t timeoutMs, ResponseCallback onReply)
    {
        const uint64_t reqId = ++nextRequestId;
        ClusterFrame frame;
        frame.kind      = ClusterFrameKind::Request;
        frame.msgType   = msgType;
        frame.requestId = reqId;
        frame.status    = ClusterStatus::Ok;
        frame.payload.assign(payload.begin(), payload.end());

        std::vector<uint8_t> bytes;
        ClusterFrameCodec::Encode(frame, bytes);
        const NetResult sent = host.Send(target, CHANNEL_CLUSTER_RPC, bytes, DeliveryMode::ReliableOrdered);
        if (sent != NetResult::Ok) {
            if (onReply) {
                onReply(ClusterStatus::NotConnected, {});
            }
            return 0;
        }
        if (onReply) {
            const uint64_t deadline = timeoutMs > 0 ? host.Now() + timeoutMs : 0;
            pending.emplace(reqId, PendingRequest{target, deadline, std::move(onReply)});
        }
        return reqId;
    }

    NetResult ClusterNode::SendEvent(ConnectionId target, uint16_t msgType, std::span<const uint8_t> payload)
    {
        ClusterFrame frame;
        frame.kind      = ClusterFrameKind::Event;
        frame.msgType   = msgType;
        frame.requestId = 0;
        frame.status    = ClusterStatus::Ok;
        frame.payload.assign(payload.begin(), payload.end());

        std::vector<uint8_t> bytes;
        ClusterFrameCodec::Encode(frame, bytes);
        return host.Send(target, CHANNEL_CLUSTER_RPC, bytes, DeliveryMode::ReliableOrdered);
    }

    void ClusterNode::Update()
    {
        const uint64_t now = host.Now();
        std::vector<ResponseCallback> timedOut;
        for (auto it = pending.begin(); it != pending.end();) {
            if (it->second.deadlineMs != 0 && now >= it->second.deadlineMs) {
                timedOut.push_back(std::move(it->second.onReply));
                it = pending.erase(it);
            } else {
                ++it;
            }
        }
        for (const auto &cb : timedOut) {
            if (cb) {
                cb(ClusterStatus::Timeout, {});
            }
        }
    }

    void ClusterNode::BindKeyRingSync(NetworkHost &gameHost)
    {
        RegisterEventHandler(static_cast<uint16_t>(ClusterMessageType::KeyRingPush),
                             [&gameHost](ConnectionId, std::span<const uint8_t> payload) {
                                 ResumeKeyRing ring;
                                 if (ResumeKeyRing::Deserialize(payload, ring)) {
                                     gameHost.SetKeyRing(ring);
                                 }
                             });
    }

    void ClusterNode::UnbindKeyRingSync()
    {
        UnregisterEventHandler(static_cast<uint16_t>(ClusterMessageType::KeyRingPush));
    }

    void ClusterNode::BindSessionRevocation(NetworkHost &gameHost)
    {
        RegisterEventHandler(static_cast<uint16_t>(ClusterMessageType::SessionRevoke),
                             [&gameHost](ConnectionId, std::span<const uint8_t> payload) {
                                 ByteReader reader(payload);
                                 uint64_t sessionVal  = 0;
                                 uint64_t expiresAtMs = 0;
                                 if (reader.U64(sessionVal) && reader.U64(expiresAtMs) && reader.Rest().empty()) {
                                     gameHost.RevokeSession(SessionId{sessionVal}, expiresAtMs);
                                 }
                             });
    }

    void ClusterNode::UnbindSessionRevocation()
    {
        UnregisterEventHandler(static_cast<uint16_t>(ClusterMessageType::SessionRevoke));
    }

    NetResult ClusterNode::SendKeyRingPush(ConnectionId target, const ResumeKeyRing &ring)
    {
        std::vector<uint8_t> bytes;
        ring.Serialize(bytes);
        return SendEvent(target, static_cast<uint16_t>(ClusterMessageType::KeyRingPush), bytes);
    }

    NetResult ClusterNode::SendSessionRevoke(ConnectionId target, SessionId session, uint64_t expiresAtMs)
    {
        std::vector<uint8_t> bytes;
        ByteWriter writer(bytes);
        writer.U64(session.value);
        writer.U64(expiresAtMs);
        return SendEvent(target, static_cast<uint16_t>(ClusterMessageType::SessionRevoke), bytes);
    }

    void ClusterNode::BindEntityHandover(EntityHandoverHandler handler)
    {
        if (!handler) {
            UnbindEntityHandover();
            return;
        }
        RegisterRequestHandler(static_cast<uint16_t>(ClusterMessageType::EntityHandover),
                               [cb = std::move(handler)](ConnectionId sender, std::span<const uint8_t> payload,
                                                         std::vector<uint8_t> &) -> ClusterStatus {
                                   EntityHandoverPacket packet;
                                   if (!EntityHandoverPacket::Decode(payload, packet)) {
                                       return ClusterStatus::InvalidFrame;
                                   }
                                   return cb(sender, packet);
                               });
    }

    void ClusterNode::UnbindEntityHandover()
    {
        UnregisterRequestHandler(static_cast<uint16_t>(ClusterMessageType::EntityHandover));
    }

    uint64_t ClusterNode::SendEntityHandover(ConnectionId target, const EntityHandoverPacket &packet,
                                             uint32_t timeoutMs, ResponseCallback onReply)
    {
        std::vector<uint8_t> bytes;
        if (!packet.Encode(bytes)) {
            if (onReply) {
                onReply(ClusterStatus::InvalidFrame, {});
            }
            return 0u;
        }
        return SendRequest(target, static_cast<uint16_t>(ClusterMessageType::EntityHandover), bytes, timeoutMs,
                           std::move(onReply));
    }

    void ClusterNode::HandleMessage(ConnectionId id, ChannelId channel, MessageSequence,
                                    std::span<const uint8_t> payload)
    {
        if (channel != CHANNEL_CLUSTER_RPC) {
            return;
        }
        ClusterFrame frame;
        if (!ClusterFrameCodec::Decode(payload, frame)) {
            return;
        }

        if (frame.kind == ClusterFrameKind::Request) {
            ClusterFrame reply;
            reply.kind      = ClusterFrameKind::Response;
            reply.msgType   = frame.msgType;
            reply.requestId = frame.requestId;

            const auto it = handlers.find(frame.msgType);
            if (it == handlers.end()) {
                reply.status = ClusterStatus::HandlerNotFound;
            } else {
                reply.status = it->second(id, frame.payload, reply.payload);
            }
            std::vector<uint8_t> wire;
            ClusterFrameCodec::Encode(reply, wire);
            host.Send(id, CHANNEL_CLUSTER_RPC, wire, DeliveryMode::ReliableOrdered);
            return;
        }

        if (frame.kind == ClusterFrameKind::Response) {
            const auto it = pending.find(frame.requestId);
            if (it != pending.end() && it->second.target == id) {
                const ResponseCallback cb = std::move(it->second.onReply);
                pending.erase(it);
                if (cb) {
                    cb(frame.status, frame.payload);
                }
            }
            return;
        }

        if (frame.kind == ClusterFrameKind::Event) {
            const auto it = eventHandlers.find(frame.msgType);
            if (it != eventHandlers.end()) {
                const EventHandler handler = it->second;
                handler(id, frame.payload);
            }
        }
    }

    void ClusterNode::HandleDisconnect(ConnectionId id)
    {
        std::vector<ResponseCallback> failed;
        for (auto it = pending.begin(); it != pending.end();) {
            if (it->second.target == id) {
                failed.push_back(std::move(it->second.onReply));
                it = pending.erase(it);
            } else {
                ++it;
            }
        }
        for (const auto &cb : failed) {
            if (cb) {
                cb(ClusterStatus::NotConnected, {});
            }
        }
    }

} // namespace sky::net
