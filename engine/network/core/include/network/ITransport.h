//
// Created on 2026/12/18.
//

#pragma once

#include <network/ConnectionId.h>
#include <network/NetEvent.h>
#include <network/NetworkAddress.h>
#include <network/NetworkCaps.h>
#include <network/NetworkTypes.h>

#include <cstdint>
#include <memory>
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

    // Pure value-handle transport contract (no raw connection/listener pointers exposed across boundaries).
    class ITransport {
    public:
        virtual ~ITransport() = default;

        virtual const NetworkBackendCaps &GetCaps() const = 0;

        virtual bool Init()     = 0;
        virtual void Shutdown() = 0;

        virtual bool           Listen(const ListenDesc &desc, NetworkAddress *boundAddressOut = nullptr) = 0;
        virtual void           StopListen()                                                             = 0;
        virtual bool           IsListening() const                                                      = 0;
        virtual NetworkAddress GetListenAddress() const                                                 = 0;

        virtual ConnectionId Connect(const ConnectDesc &desc) = 0;

        virtual uint32_t Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs) = 0;

        virtual uint32_t PumpLane(uint32_t laneIndex, INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs)
        {
            return laneIndex == 0u ? Pump(sink, maxEvents, waitMs) : 0u;
        }

        virtual void Wakeup() {}

        virtual void WakeupLane(uint32_t laneIndex)
        {
            (void)laneIndex;
            Wakeup();
        }

        virtual NetResult Send(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                               DeliveryMode mode)                         = 0;
        virtual void      Close(ConnectionId id, DisconnectReason reason) = 0;
        virtual uint32_t  GetRttMs(ConnectionId id) const                 = 0;
    };

    // Deleter runs inside the DLL that created the transport to avoid cross-DLL heap mismatches.
    using TransportDeleter = void (*)(ITransport *);
    using TransportPtr     = std::unique_ptr<ITransport, TransportDeleter>;

    template <typename T>
    void DefaultDeleteTransport(ITransport *ptr)
    {
        delete static_cast<T *>(ptr);
    }

    template <typename T, typename... Args>
    TransportPtr MakeTransportPtr(Args &&...args)
    {
        return TransportPtr(new T(std::forward<Args>(args)...), &DefaultDeleteTransport<T>);
    }

} // namespace sky::net
