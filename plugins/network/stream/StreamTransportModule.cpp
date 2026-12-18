//
// Created on 2026/12/13.
//

#include <network/stream/StreamTransports.h>

#include <framework/interface/IModule.h>

namespace sky::net {

    // Registers TCP/mTLS ("tcp") and WebSocket ("ws") transport factories in TransportRegistry.
    class StreamTransportModule final : public IModule {
    public:
        StreamTransportModule()           = default;
        ~StreamTransportModule() override = default;

        bool Init(const StartArguments &) override
        {
            RegisterStreamTransportFactories();
            return true;
        }

        void Start() override {}

        void Shutdown() override
        {
            UnregisterStreamTransportFactories();
        }
    };

} // namespace sky::net

REGISTER_MODULE_TAGGED(sky::net::StreamTransportModule)
