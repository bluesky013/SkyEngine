//
// Created on 2026/12/13.
//

#pragma once

#include <network/INetBackend.h>
#include <network/asio/AsioTlsConfig.h>

#include <memory>

namespace sky::net {

    // Standalone Asio + OpenSSL 3.0.18 reliable-ordered TCP/TLS/mTLS transport backend (Cluster role).
    class AsioTcpTlsBackend final : public INetBackend {
    public:
        explicit AsioTcpTlsBackend(const AsioTlsConfig &tlsConfig = {});
        ~AsioTcpTlsBackend() override;

        const NetworkBackendCaps &GetCaps() const override;
        bool                      Init() override;
        void                      Shutdown() override;
        INetListener             *Listen(const ListenDesc &desc) override;
        ConnectionId              Connect(const ConnectDesc &desc) override;
        uint32_t                  Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs) override;
        uint32_t                  PumpLane(uint32_t laneIndex, INetEventSink &sink, uint32_t maxEvents,
                                           uint32_t waitMs) override;
        void                      Wakeup() override;
        void                      WakeupLane(uint32_t laneIndex) override;
        INetConnection           *GetConnection(ConnectionId id) override;
        NetResult                 SendById(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                                           DeliveryMode mode) override;
        void                      CloseById(ConnectionId id, DisconnectReason reason) override;
        uint32_t                  GetConnectionRttMs(ConnectionId id) override;

    private:
        struct Impl;
        std::unique_ptr<Impl> impl;
    };

} // namespace sky::net
