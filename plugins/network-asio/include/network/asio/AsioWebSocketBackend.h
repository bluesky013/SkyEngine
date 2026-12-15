//
// Created on 2026/12/13.
//

#pragma once

#include <network/INetBackend.h>
#include <network/asio/AsioTlsConfig.h>

#include <memory>
#include <span>
#include <string>

namespace sky::net {

    struct AsioWebSocketConfig {
        AsioTlsConfig tls;
        std::string   path        = "/ws";
        uint32_t      maxPayload  = 16384;
        uint32_t      ioLaneCount = 1;
    };

    // RFC 6455 WebSocket transport backend (ws:// and TLS wss://) over Standalone Asio + OpenSSL.
    class AsioWebSocketBackend final : public INetBackend {
    public:
        explicit AsioWebSocketBackend(const AsioWebSocketConfig &config = {});
        ~AsioWebSocketBackend() override;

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
