//
// Created on 2026/12/13.
//

#pragma once

#include <network/ITransport.h>

#include <memory>

namespace sky::net {

    // Standalone Asio + OpenSSL reliable-ordered TCP/TLS/mTLS stream transport.
    class TcpTlsTransport final : public ITransport {
    public:
        explicit TcpTlsTransport(const TransportConfig &config = {});
        ~TcpTlsTransport() override;

        TcpTlsTransport(const TcpTlsTransport &)            = delete;
        TcpTlsTransport &operator=(const TcpTlsTransport &) = delete;

        const NetworkBackendCaps &GetCaps() const override;

        bool Init() override;
        void Shutdown() override;

        bool           Listen(const ListenDesc &desc, NetworkAddress *boundAddressOut = nullptr) override;
        void           StopListen() override;
        bool           IsListening() const override;
        NetworkAddress GetListenAddress() const override;

        ConnectionId Connect(const ConnectDesc &desc) override;
        uint32_t     Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs) override;
        uint32_t     PumpLane(uint32_t laneIndex, INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs) override;
        void         Wakeup() override;
        void         WakeupLane(uint32_t laneIndex) override;

        NetResult Send(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                       DeliveryMode mode) override;
        void      Close(ConnectionId id, DisconnectReason reason) override;
        uint32_t  GetRttMs(ConnectionId id) const override;

    private:
        struct Impl;
        std::unique_ptr<Impl> impl;
    };

    NetworkBackendCaps GetTcpTlsTransportCaps(const TransportConfig &config = {});

} // namespace sky::net
