//
// Created on 2026/09/25.
//

#include <network/udp/UdpTransport.h>

#include <framework/interface/IModule.h>

namespace sky::net {

    // Registers UDP (ENet) transport factories in TransportRegistry on module startup.
    class UdpTransportModule final : public IModule {
    public:
        UdpTransportModule()           = default;
        ~UdpTransportModule() override = default;

        bool Init(const StartArguments &) override
        {
            RegisterUdpTransportFactories();
            return true;
        }

        void Start() override {}

        void Shutdown() override
        {
            UnregisterUdpTransportFactories();
        }
    };

} // namespace sky::net

REGISTER_MODULE_TAGGED(sky::net::UdpTransportModule)
