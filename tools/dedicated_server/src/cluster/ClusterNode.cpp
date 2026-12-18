//
// Created on 2026/12/13.
//

#include <dedicated_server/cluster/ClusterNode.h>

#include <algorithm>
#include <limits>

namespace sky::net {

    namespace {

        constexpr size_t   CLUSTER_FRAME_OVERHEAD     = ClusterFrameCodec::HEADER_BYTES;
        constexpr size_t   CHUNK_BODY_HEADER_BYTES    = 8u; // u32 totalBytes + u16 chunkIndex + u16 totalChunks
        constexpr size_t   MAX_INFLIGHT_REASSEMBLY    = 64u;
        constexpr size_t   MAX_REASSEMBLY_PER_CONN    = 8u;
        constexpr size_t   MAX_TOTAL_REASSEMBLY_BYTES = 16u * 1024u * 1024u;
        constexpr size_t   INITIAL_REASSEMBLY_RESERVE = 64u * 1024u;
        constexpr uint64_t REASSEMBLY_TIMEOUT_MS      = 10000u;
        constexpr size_t   MAX_PENDING_REQUESTS       = 4096u;
        constexpr uint16_t MAX_CHUNKS_PER_TRANSFER    = 4096u;

        uint64_t SaturatingAdd(uint64_t base, uint32_t delta)
        {
            const uint64_t maxVal = std::numeric_limits<uint64_t>::max();
            return base > maxVal - delta ? maxVal : base + delta;
        }

    } // namespace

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

    ClusterNode::ReassemblyMap::iterator ClusterNode::EraseReassembly(ReassemblyMap::iterator it)
    {
        const size_t bytes = it->second.buffer.size();
        totalReassemblyBytes = (totalReassemblyBytes >= bytes) ? (totalReassemblyBytes - bytes) : 0u;
        return reassemblies.erase(it);
    }

    NetResult ClusterNode::SendWireFrame(ConnectionId target, const std::vector<uint8_t> &wire)
    {
        if (wire.size() > ClusterFrame::MAX_FRAME_BYTES) {
            return NetResult::PayloadTooLarge;
        }
        const uint32_t maxPayload = host.GetMaxUserPayload(target);
        if (maxPayload == 0u || wire.size() <= maxPayload) {
            return host.Send(target, CHANNEL_CLUSTER_RPC, wire, DeliveryMode::ReliableOrdered);
        }

        const size_t overhead = CLUSTER_FRAME_OVERHEAD + CHUNK_BODY_HEADER_BYTES;
        if (maxPayload <= overhead) {
            return NetResult::PayloadTooLarge;
        }
        const size_t maxChunkData = static_cast<size_t>(maxPayload) - overhead;
        const size_t totalChunks  = (wire.size() + maxChunkData - 1u) / maxChunkData;
        if (totalChunks == 0u || totalChunks > MAX_CHUNKS_PER_TRANSFER) {
            return NetResult::PayloadTooLarge;
        }

        if (++nextTransferId == 0u) {
            ++nextTransferId;
        }
        const uint64_t transferId = nextTransferId;

        std::vector<uint8_t> chunkWire;
        for (size_t idx = 0; idx < totalChunks; ++idx) {
            const size_t offset = idx * maxChunkData;
            const size_t len    = std::min(maxChunkData, wire.size() - offset);

            ClusterFrame chunkFrame;
            chunkFrame.kind      = ClusterFrameKind::Chunk;
            chunkFrame.msgType   = static_cast<uint16_t>(ClusterMessageType::UserBase);
            chunkFrame.requestId = transferId;
            chunkFrame.status    = ClusterStatus::Ok;
            chunkFrame.payload.reserve(CHUNK_BODY_HEADER_BYTES + len);
            ByteWriter writer(chunkFrame.payload);
            writer.U32(static_cast<uint32_t>(wire.size()));
            writer.U16(static_cast<uint16_t>(idx));
            writer.U16(static_cast<uint16_t>(totalChunks));
            writer.Bytes(std::span<const uint8_t>(wire.data() + offset, len));

            if (!ClusterFrameCodec::Encode(chunkFrame, chunkWire)) {
                return NetResult::PayloadTooLarge;
            }
            const NetResult res = host.Send(target, CHANNEL_CLUSTER_RPC, chunkWire, DeliveryMode::ReliableOrdered);
            if (res != NetResult::Ok) {
                return res;
            }
        }
        return NetResult::Ok;
    }

    uint64_t ClusterNode::SendRequest(ConnectionId target, uint16_t msgType, std::span<const uint8_t> payload,
                                      uint32_t timeoutMs, ResponseCallback onReply)
    {
        if (msgType == 0u || msgType >= static_cast<uint16_t>(ClusterMessageType::Count)) {
            if (onReply) {
                onReply(ClusterStatus::InvalidFrame, {});
            }
            return 0u;
        }
        if (onReply && pending.size() >= MAX_PENDING_REQUESTS) {
            onReply(ClusterStatus::Rejected, {});
            return 0u;
        }
        if (++nextRequestId == 0u) {
            ++nextRequestId;
        }
        const uint64_t reqId = nextRequestId;

        ClusterFrame frame;
        frame.kind      = ClusterFrameKind::Request;
        frame.msgType   = msgType;
        frame.requestId = reqId;
        frame.status    = ClusterStatus::Ok;
        frame.payload.assign(payload.begin(), payload.end());

        std::vector<uint8_t> bytes;
        if (!ClusterFrameCodec::Encode(frame, bytes)) {
            if (onReply) {
                onReply(ClusterStatus::InvalidFrame, {});
            }
            return 0u;
        }
        const NetResult sent = SendWireFrame(target, bytes);
        if (sent != NetResult::Ok) {
            if (onReply) {
                onReply(sent == NetResult::PayloadTooLarge ? ClusterStatus::InvalidFrame : ClusterStatus::NotConnected,
                        {});
            }
            return 0u;
        }
        if (onReply) {
            const uint32_t effectiveTimeout = timeoutMs > 0u ? timeoutMs : DEFAULT_REQUEST_TIMEOUT_MS;
            const uint64_t deadline         = SaturatingAdd(host.Now(), effectiveTimeout);
            pending.emplace(reqId, PendingRequest{target, msgType, deadline, std::move(onReply)});
        }
        return reqId;
    }

    NetResult ClusterNode::SendEvent(ConnectionId target, uint16_t msgType, std::span<const uint8_t> payload)
    {
        if (msgType == 0u || msgType >= static_cast<uint16_t>(ClusterMessageType::Count)) {
            return NetResult::InvalidArgument;
        }
        ClusterFrame frame;
        frame.kind      = ClusterFrameKind::Event;
        frame.msgType   = msgType;
        frame.requestId = 0;
        frame.status    = ClusterStatus::Ok;
        frame.payload.assign(payload.begin(), payload.end());

        std::vector<uint8_t> bytes;
        if (!ClusterFrameCodec::Encode(frame, bytes)) {
            return NetResult::PayloadTooLarge;
        }
        return SendWireFrame(target, bytes);
    }

    void ClusterNode::Update()
    {
        const uint64_t now = host.Now();
        for (auto it = reassemblies.begin(); it != reassemblies.end();) {
            if (now >= it->second.lastActivityMs && (now - it->second.lastActivityMs) >= REASSEMBLY_TIMEOUT_MS) {
                it = EraseReassembly(it);
            } else {
                ++it;
            }
        }

        std::vector<ResponseCallback> timedOut;
        for (auto it = pending.begin(); it != pending.end();) {
            if (it->second.deadlineMs != 0u && now >= it->second.deadlineMs) {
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
                                 uint64_t   sessionVal  = 0;
                                 uint64_t   expiresAtMs = 0;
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
        ByteWriter           writer(bytes);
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

    void ClusterNode::HandleChunkFrame(ConnectionId id, const ClusterFrame &chunkFrame)
    {
        ByteReader reader(chunkFrame.payload);
        uint32_t   totalBytes  = 0;
        uint16_t   chunkIndex  = 0;
        uint16_t   totalChunks = 0;
        if (!reader.U32(totalBytes) || !reader.U16(chunkIndex) || !reader.U16(totalChunks) ||
            totalBytes == 0u || totalBytes > ClusterFrame::MAX_FRAME_BYTES ||
            totalChunks == 0u || totalChunks > MAX_CHUNKS_PER_TRANSFER || chunkIndex >= totalChunks) {
            return;
        }
        const std::span<const uint8_t> data = reader.Rest();
        if (data.empty()) {
            return;
        }

        const uint64_t      now = host.Now();
        const ReassemblyKey key{id, chunkFrame.requestId};
        auto                it = reassemblies.find(key);
        if (chunkIndex == 0u) {
            if (it != reassemblies.end()) {
                EraseReassembly(it);
                it = reassemblies.end();
            }
            size_t perConn = 0u;
            for (const auto &entry : reassemblies) {
                if (entry.first.connection == id) {
                    ++perConn;
                }
            }
            if (reassemblies.size() >= MAX_INFLIGHT_REASSEMBLY || perConn >= MAX_REASSEMBLY_PER_CONN) {
                return;
            }
            ReassemblyState state;
            state.totalBytes     = totalBytes;
            state.totalChunks    = totalChunks;
            state.nextChunk      = 0u;
            state.lastActivityMs = now;
            state.buffer.reserve(std::min<size_t>(totalBytes, INITIAL_REASSEMBLY_RESERVE));
            it = reassemblies.emplace(key, std::move(state)).first;
        } else if (it == reassemblies.end()) {
            return;
        }

        ReassemblyState &state = it->second;
        if (chunkIndex != state.nextChunk || state.totalBytes != totalBytes || state.totalChunks != totalChunks ||
            state.buffer.size() + data.size() > state.totalBytes ||
            totalReassemblyBytes + data.size() > MAX_TOTAL_REASSEMBLY_BYTES) {
            EraseReassembly(it);
            return;
        }

        state.buffer.insert(state.buffer.end(), data.begin(), data.end());
        totalReassemblyBytes += data.size();
        state.lastActivityMs = now;
        ++state.nextChunk;

        if (state.nextChunk == state.totalChunks) {
            std::vector<uint8_t> assembled = std::move(state.buffer);
            totalReassemblyBytes =
                (totalReassemblyBytes >= assembled.size()) ? (totalReassemblyBytes - assembled.size()) : 0u;
            reassemblies.erase(it);
            if (assembled.size() != totalBytes) {
                return;
            }
            ClusterFrame inner;
            if (ClusterFrameCodec::Decode(assembled, inner) && inner.kind != ClusterFrameKind::Chunk) {
                DispatchFrame(id, inner);
            }
        }
    }

    void ClusterNode::DispatchFrame(ConnectionId id, const ClusterFrame &frame)
    {
        if (frame.kind == ClusterFrameKind::Request) {
            ClusterFrame reply;
            reply.kind      = ClusterFrameKind::Response;
            reply.msgType   = frame.msgType;
            reply.requestId = frame.requestId;

            const auto it = handlers.find(frame.msgType);
            if (it == handlers.end()) {
                reply.status = ClusterStatus::HandlerNotFound;
            } else {
                // Copy handler before invoking so handler self-unregistration does not invalidate it.
                const RequestHandler handler = it->second;
                reply.status                 = handler(id, frame.payload, reply.payload);
            }
            std::vector<uint8_t> wire;
            const bool           encoded = ClusterFrameCodec::Encode(reply, wire);
            if (!encoded || SendWireFrame(id, wire) == NetResult::PayloadTooLarge) {
                reply.status = ClusterStatus::InvalidFrame;
                reply.payload.clear();
                if (ClusterFrameCodec::Encode(reply, wire)) {
                    (void)SendWireFrame(id, wire);
                }
            }
            return;
        }

        if (frame.kind == ClusterFrameKind::Response) {
            const auto it = pending.find(frame.requestId);
            if (it != pending.end() && it->second.target == id && it->second.msgType == frame.msgType) {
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
        if (frame.kind == ClusterFrameKind::Chunk) {
            HandleChunkFrame(id, frame);
            return;
        }
        DispatchFrame(id, frame);
    }

    void ClusterNode::HandleDisconnect(ConnectionId id)
    {
        for (auto it = reassemblies.begin(); it != reassemblies.end();) {
            if (it->first.connection == id) {
                it = EraseReassembly(it);
            } else {
                ++it;
            }
        }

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
