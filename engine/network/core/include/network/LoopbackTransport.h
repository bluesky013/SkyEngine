//
// Created on 2026/12/18.
//

#pragma once

#include <network/ITransport.h>
#include <network/NetworkCaps.h>

#include <cstdint>
#include <functional>
#include <memory>

namespace sky::net {

    NetworkBackendCaps GetLoopbackTransportCaps(const TransportConfig &config = {});

    // Shared in-process virtual network switching packets between LoopbackTransport instances.
    class LoopbackHub final {
    public:
        LoopbackHub();
        ~LoopbackHub();

        LoopbackHub(const LoopbackHub &)            = delete;
        LoopbackHub &operator=(const LoopbackHub &) = delete;

        // Optional monotonic millisecond clock override for deterministic latency/jitter tests.
        void     SetClock(std::function<uint64_t()> clockFn);
        uint64_t NowMs() const;

        void SetSimulator(const NetworkSimulatorConfig &config);

        // Process-wide default hub used when TransportConfig::hub is null.
        static LoopbackHub &Default();

    private:
        friend class LoopbackTransport;

        struct Impl;
        std::unique_ptr<Impl> impl;
    };

    // Built-in in-process transport supporting PIE multi-world sessions and deterministic impairment testing.
    class LoopbackTransport final : public ITransport {
    public:
        explicit LoopbackTransport(const TransportConfig &config = {});
        explicit LoopbackTransport(LoopbackHub &hub, const TransportConfig &config = {});
        ~LoopbackTransport() override;

        const NetworkBackendCaps &GetCaps() const override { return caps; }

        bool Init() override;
        void Shutdown() override;

        bool           Listen(const ListenDesc &desc, NetworkAddress *boundAddressOut = nullptr) override;
        void           StopListen() override;
        bool           IsListening() const override;
        NetworkAddress GetListenAddress() const override;

        ConnectionId Connect(const ConnectDesc &desc) override;

        uint32_t Pump(INetEventSink &sink, uint32_t maxEvents, uint32_t waitMs) override;
        void     Wakeup() override;

        NetResult Send(ConnectionId id, ChannelId channel, std::span<const uint8_t> payload,
                       DeliveryMode mode) override;
        void      Close(ConnectionId id, DisconnectReason reason) override;
        uint32_t  GetRttMs(ConnectionId id) const override;

        void SetSimulator(const NetworkSimulatorConfig &config);

    private:
        struct Impl;

        LoopbackHub          *hub = nullptr;
        NetworkBackendCaps    caps;
        std::unique_ptr<Impl> impl;
    };

} // namespace sky::net
