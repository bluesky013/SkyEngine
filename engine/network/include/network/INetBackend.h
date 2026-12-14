//
// Created on 2026/09/25.
//

#pragma once

#include <network/ConnectionId.h>
#include <network/NetworkAddress.h>
#include <network/NetworkCaps.h>
#include <network/NetworkTypes.h>
#include <network/NetEvent.h>

#include <cstdint>
#include <span>

namespace sky::net {

    struct ListenDesc {
        NetworkAddress address;
        uint32_t       maxConnections = 0;
    };

    struct ConnectDesc {
        NetworkAddress address;
        uint32_t       timeoutMs = 0;
    };

    // A live connection. Consumers reference it by ConnectionId; they never touch a backend type.
    class INetConnection {
    public:
        virtual ~INetConnection() = default;

        virtual ConnectionId GetId() const = 0;
        virtual NetResult Send(ChannelId channel, std::span<const uint8_t> payload, DeliveryMode mode) = 0;
        virtual void Close(DisconnectReason reason) = 0;
        virtual uint32_t GetRttMs() const = 0;
    };

    class INetListener {
    public:
        virtual ~INetListener() = default;

        virtual void Broadcast(ChannelId channel, std::span<const uint8_t> payload, DeliveryMode mode) = 0;
        virtual NetworkAddress GetAddress() const = 0;
        virtual void Close() = 0;
    };

    // The only I/O advancement entry point. waitMs == 0 must be non-blocking; waitMs > 0 may block up to
    // waitMs so an OwnedThread loop can sleep efficiently. Returns the number of events delivered.
    class INetBackend {
    public:
        virtual ~INetBackend() = default;

        virtual const NetworkBackendCaps &GetCaps() const = 0;

        virtual bool Init() = 0;
        virtual void Shutdown() = 0;

        virtual INetListener *Listen(const ListenDesc &desc) = 0;
        virtual ConnectionId  Connect(const ConnectDesc &desc) = 0;

        virtual uint32_t Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs) = 0;

        // Per-lane pump used by multi-lane OwnedThread hosts when threading.supportsPerLanePump is true.
        virtual uint32_t PumpLane(uint32_t laneIndex, INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
        {
            return laneIndex == 0u ? Pump(sink, maxEvents, waitMs) : 0u;
        }

        // Optional low-latency wake hook for OwnedThread mode when threading.wakeupSupport is true.
        virtual void Wakeup() {}
        virtual void WakeupLane(uint32_t laneIndex)
        {
            (void)laneIndex;
            Wakeup();
        }

        virtual INetConnection *GetConnection(ConnectionId id) = 0;

        // Value-based operations avoid holding raw INetConnection* pointers across thread boundaries.
        virtual NetResult SendById(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                                   DeliveryMode mode)
        {
            INetConnection *conn = GetConnection(id);
            return conn != nullptr ? conn->Send(channel, payload, mode) : NetResult::NotConnected;
        }

        virtual void CloseById(ConnectionId id, DisconnectReason reason)
        {
            if (INetConnection *conn = GetConnection(id)) {
                conn->Close(reason);
            }
        }

        virtual uint32_t GetConnectionRttMs(ConnectionId id)
        {
            INetConnection *conn = GetConnection(id);
            return conn != nullptr ? conn->GetRttMs() : 0u;
        }
    };

} // namespace sky::net
