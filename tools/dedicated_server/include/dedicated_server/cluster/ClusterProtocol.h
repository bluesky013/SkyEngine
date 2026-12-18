//
// Created on 2026/12/13.
//

#pragma once

#include <network/ConnectionId.h>
#include <network/NetworkTypes.h>
#include <network/detail/ByteCodec.h>

#include <cstdint>
#include <span>
#include <vector>

namespace sky::net {

    enum class ClusterFrameKind : uint8_t {
        Request  = 1,
        Response = 2,
        Event    = 3,
        Chunk    = 4,
        Count
    };

    enum class ClusterStatus : uint8_t {
        Ok = 0,
        Timeout,
        NotConnected,
        InvalidFrame,
        HandlerNotFound,
        Rejected,
        Count
    };

    enum class ClusterMessageType : uint16_t {
        RegisterInstance = 1,
        Heartbeat        = 2,
        KeyRingPush      = 3,
        SessionRevoke    = 4,
        ValidateTicket   = 5,
        MatchResult      = 6,
        EntityHandover   = 7,
        UserBase         = 100,
        Count            = 0xFFFFu
    };

    struct ClusterFrame {
        static constexpr uint8_t  CURRENT_VERSION = 1;
        static constexpr uint32_t MAX_FRAME_BYTES = 2u * 1024u * 1024u;

        uint8_t              version   = CURRENT_VERSION;
        ClusterFrameKind     kind      = ClusterFrameKind::Request;
        uint16_t             msgType   = 0;
        uint64_t             requestId = 0;
        ClusterStatus        status    = ClusterStatus::Ok;
        std::vector<uint8_t> payload;
    };

    class ClusterFrameCodec {
    public:
        static constexpr size_t HEADER_BYTES = 17u;

        static bool Encode(const ClusterFrame &frame, std::vector<uint8_t> &out)
        {
            if (frame.version != ClusterFrame::CURRENT_VERSION ||
                static_cast<uint8_t>(frame.kind) < static_cast<uint8_t>(ClusterFrameKind::Request) ||
                static_cast<uint8_t>(frame.kind) >= static_cast<uint8_t>(ClusterFrameKind::Count) ||
                frame.msgType == 0u || frame.msgType >= static_cast<uint16_t>(ClusterMessageType::Count) ||
                static_cast<uint8_t>(frame.status) >= static_cast<uint8_t>(ClusterStatus::Count) ||
                frame.payload.size() > ClusterFrame::MAX_FRAME_BYTES - HEADER_BYTES) {
                return false;
            }
            out.clear();
            out.reserve(HEADER_BYTES + frame.payload.size());
            ByteWriter writer(out);
            writer.U8(frame.version);
            writer.U8(static_cast<uint8_t>(frame.kind));
            writer.U16(frame.msgType);
            writer.U64(frame.requestId);
            writer.U8(static_cast<uint8_t>(frame.status));
            writer.U32(static_cast<uint32_t>(frame.payload.size()));
            writer.Bytes(frame.payload);
            return true;
        }

        static bool Decode(std::span<const uint8_t> data, ClusterFrame &out)
        {
            ByteReader   reader(data);
            ClusterFrame parsed;
            if (!reader.U8(parsed.version) || parsed.version != ClusterFrame::CURRENT_VERSION) {
                return false;
            }
            if (!ReadEnumChecked(reader, parsed.kind, ClusterFrameKind::Request)) {
                return false;
            }
            if (!reader.U16(parsed.msgType) || parsed.msgType == 0 ||
                parsed.msgType >= static_cast<uint16_t>(ClusterMessageType::Count)) {
                return false;
            }
            if (!reader.U64(parsed.requestId)) {
                return false;
            }
            if (!ReadEnumChecked(reader, parsed.status)) {
                return false;
            }
            uint32_t                 payloadSize = 0;
            std::span<const uint8_t> payloadBytes;
            if (!reader.U32(payloadSize) || payloadSize > ClusterFrame::MAX_FRAME_BYTES - HEADER_BYTES ||
                !reader.Bytes(payloadSize, payloadBytes) || !reader.Rest().empty()) {
                return false;
            }
            parsed.payload.assign(payloadBytes.begin(), payloadBytes.end());
            out = std::move(parsed);
            return true;
        }
    };

    // Framework-free payload for seamless cross-server entity authority migration.
    struct EntityHandoverPacket {
        static constexpr uint32_t MAX_STATE_BYTES = 1u * 1024u * 1024u;

        uint64_t             uuidWord0    = 0;
        uint64_t             uuidWord1    = 0;
        uint32_t             archetypeTag = 0;
        SessionId            ownerSession = INVALID_SESSION_ID;
        std::vector<uint8_t> stateBlob;

        bool Encode(std::vector<uint8_t> &out) const
        {
            if ((uuidWord0 == 0u && uuidWord1 == 0u) || stateBlob.size() > MAX_STATE_BYTES) {
                return false;
            }
            out.clear();
            out.reserve(8u + 8u + 4u + 8u + 4u + stateBlob.size());
            ByteWriter writer(out);
            writer.U64(uuidWord0);
            writer.U64(uuidWord1);
            writer.U32(archetypeTag);
            writer.U64(ownerSession.value);
            writer.U32(static_cast<uint32_t>(stateBlob.size()));
            writer.Bytes(stateBlob);
            return true;
        }

        static bool Decode(std::span<const uint8_t> data, EntityHandoverPacket &out)
        {
            ByteReader               reader(data);
            EntityHandoverPacket     parsed;
            uint64_t                 ownerVal = 0;
            uint32_t                 blobSize = 0;
            std::span<const uint8_t> blobSpan;
            if (!reader.U64(parsed.uuidWord0) || !reader.U64(parsed.uuidWord1) ||
                (parsed.uuidWord0 == 0u && parsed.uuidWord1 == 0u) ||
                !reader.U32(parsed.archetypeTag) || !reader.U64(ownerVal) || !reader.U32(blobSize) ||
                blobSize > MAX_STATE_BYTES || !reader.Bytes(blobSize, blobSpan) || !reader.Rest().empty()) {
                return false;
            }
            parsed.ownerSession = SessionId{ownerVal};
            parsed.stateBlob.assign(blobSpan.begin(), blobSpan.end());
            out = std::move(parsed);
            return true;
        }
    };

} // namespace sky::net
