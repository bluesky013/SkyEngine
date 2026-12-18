//
// Created on 2026/12/18.
//

#include <network/stream/StreamTransports.h>

#include <network/TransportRegistry.h>

namespace sky::net {

    void RegisterStreamTransportFactories()
    {
        auto &registry = TransportRegistry::Get();

        TransportFactoryDescriptor tcp;
        tcp.name     = "tcp";
        tcp.priority = 80;
        tcp.caps     = GetTcpTlsTransportCaps();
        tcp.create   = [](const TransportConfig &cfg) -> TransportPtr {
            return MakeTransportPtr<TcpTlsTransport>(cfg);
        };
        registry.RegisterFactory(std::move(tcp));

        TransportFactoryDescriptor ws;
        ws.name     = "ws";
        ws.priority = 70;
        ws.caps     = GetWebSocketTransportCaps();
        ws.create   = [](const TransportConfig &cfg) -> TransportPtr {
            return MakeTransportPtr<WebSocketTransport>(cfg);
        };
        registry.RegisterFactory(std::move(ws));
    }

    void UnregisterStreamTransportFactories()
    {
        auto &registry = TransportRegistry::Get();
        registry.UnregisterFactory("tcp");
        registry.UnregisterFactory("ws");
    }

} // namespace sky::net
