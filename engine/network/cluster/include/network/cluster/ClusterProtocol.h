//
// Created on 2026/12/13.
//

#pragma once

#include <network/NetworkChannels.h>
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
        UserBase         = 100,
        Count            = 0xFFFFu
    };

    struct ClusterFrame {
        static constexpr uint8_t CURRENT_VERSION = 1;

        uint8_t              version   = CURRENT_VERSION;
        ClusterFrameKind     kind      = ClusterFrameKind::Request;
        uint16_t             msgType   = 0;
        uint64_t             requestId = 0;
        ClusterStatus        status    = ClusterStatus::Ok;
        std::vector<uint8_t> payload;
    };

    class ClusterFrameCodec {
    public:
        static void Encode(const ClusterFrame &frame, std::vector<uint8_t> &out)
        {
            out.clear();
            out.reserve(1 + 1 + 2 + 8 + 1 + 4 + frame.payload.size());
            ByteWriter writer(out);
            writer.U8(frame.version);
            writer.U8(static_cast<uint8_t>(frame.kind));
            writer.U16(frame.msgType);
            writer.U64(frame.requestId);
            writer.U8(static_cast<uint8_t>(frame.status));
            writer.U32(static_cast<uint32_t>(frame.payload.size()));
            writer.Bytes(frame.payload);
        }

        static bool Decode(std::span<const uint8_t> data, ClusterFrame &out)
        {
            ByteReader reader(data);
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
            uint32_t payloadSize = 0;
            std::span<const uint8_t> payloadBytes;
            if (!reader.U32(payloadSize) || !reader.Bytes(payloadSize, payloadBytes) || !reader.Rest().empty()) {
                return false;
            }
            parsed.payload.assign(payloadBytes.begin(), payloadBytes.end());
            out = std::move(parsed);
            return true;
        }
    };

} // namespace sky::net
