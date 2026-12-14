//
// Created on 2026/12/13.
//

#pragma once

#include <network/INetBackend.h>

#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace sky::net {

    struct GnsBackendConfig {
        uint32_t maxPayload          = 1200;
        uint32_t sendBufferSize      = 512 * 1024;
        int32_t  nagleTimeUs         = 0;
        uint32_t connectionTimeoutMs = 15000;
        // Open-source GNS uses ephemeral X25519 + AES-256-GCM encryption without Steam CA certs.
        bool        allowWithoutAuth       = true;
        // Optional bandwidth/MTU/NAT tuning (0 / empty keeps GNS defaults).
        uint32_t    sendRateMinBytesPerSec = 0;
        uint32_t    sendRateMaxBytesPerSec = 0;
        uint32_t    mtuPacketSize          = 0;
        bool        enableSymmetricMode    = false;
        std::string stunServers;
    };

    // Encrypted reliable/unreliable UDP transport backed by Valve GameNetworkingSockets.
    class GnsBackend final : public INetBackend {
    public:
        explicit GnsBackend(const GnsBackendConfig &config = {});
        ~GnsBackend() override;

        const NetworkBackendCaps &GetCaps() const override;
        bool Init() override;
        void Shutdown() override;
        INetListener *Listen(const ListenDesc &desc) override;
        ConnectionId  Connect(const ConnectDesc &desc) override;
        uint32_t Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs) override;
        INetConnection *GetConnection(ConnectionId id) override;
        NetResult SendById(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                           DeliveryMode mode) override;
        void CloseById(ConnectionId id, DisconnectReason reason) override;
        uint32_t GetConnectionRttMs(ConnectionId id) override;

        // Returns true if the active connection is verified encrypted (X25519 + AES-GCM).
        bool IsConnectionEncrypted(ConnectionId id) const;

    private:
        friend class GnsRuntime;
        struct Impl;
        std::unique_ptr<Impl> impl;
    };

} // namespace sky::net
