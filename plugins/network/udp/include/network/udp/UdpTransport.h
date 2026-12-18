//
// Created on 2026/09/25.
//

#pragma once

#include <network/ITransport.h>

#include <memory>

namespace sky::net {

    // UDP reliable/unreliable transport backed by ENet; pure value-handle ITransport implementation.
    class UdpTransport final : public ITransport {
    public:
        explicit UdpTransport(const TransportConfig &config = {});
        ~UdpTransport() override;

        UdpTransport(const UdpTransport &)            = delete;
        UdpTransport &operator=(const UdpTransport &) = delete;

        const NetworkBackendCaps &GetCaps() const override;

        bool Init() override;
        void Shutdown() override;

        bool           Listen(const ListenDesc &desc, NetworkAddress *boundAddressOut = nullptr) override;
        void           StopListen() override;
        bool           IsListening() const override;
        NetworkAddress GetListenAddress() const override;

        ConnectionId Connect(const ConnectDesc &desc) override;
        uint32_t     Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs) override;

        NetResult Send(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                       DeliveryMode mode) override;
        void      Close(ConnectionId id, DisconnectReason reason) override;
        uint32_t  GetRttMs(ConnectionId id) const override;

    private:
        struct Impl;
        std::unique_ptr<Impl> impl;
    };

    NetworkBackendCaps GetUdpTransportCaps(const TransportConfig &config = {});

    void RegisterUdpTransportFactories();
    void UnregisterUdpTransportFactories();

} // namespace sky::net
