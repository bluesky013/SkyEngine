//
// Created on 2026/09/25.
//

#pragma once

#include <cstdint>

namespace sky::net {

    using ChannelId       = uint8_t;
    using MessageSequence = uint32_t;
    using ObserverToken   = uint64_t;

    // Wrap-safe 32-bit serial number arithmetic (RFC 1982).
    constexpr bool SeqGreater(uint32_t a, uint32_t b)
    {
        return a != b && static_cast<uint32_t>(a - b) < 0x80000000u;
    }

    constexpr int32_t SeqDiff(uint32_t a, uint32_t b)
    {
        return static_cast<int32_t>(a - b);
    }

    // Delivery semantics requested for a send. A transport that does not support a mode rejects it.
    enum class DeliveryMode : uint8_t {
        ReliableOrdered = 0,
        ReliableUnordered,
        UnreliableSequenced,
        Unreliable,
        Count
    };

    enum class DisconnectReason : uint8_t {
        Unknown = 0,
        LocalClose,
        RemoteClose,
        Timeout,
        ProtocolError,
        Backpressure,
        ServerShutdown,
        Redirect,
        Count
    };

    enum class NetResult : uint8_t {
        Ok = 0,
        NotConnected,
        InvalidHandle,
        UnsupportedDeliveryMode,
        PayloadTooLarge,
        WouldBlock,
        QueueFull,
        NotFound,
        AlreadyExists,
        InvalidArgument,
        NotAccepting,
        Closed,
        Count
    };

} // namespace sky::net
