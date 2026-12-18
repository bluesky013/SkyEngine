//
// Created on 2026/12/13.
//

#include <framework/serialization/SerializationContext.h>
#include <network/world/NetworkWorldSubSystem.h>
#ifdef SKY_DEDICATED_SERVER_UDP
#include <network/udp/UdpTransport.h>
#endif
#ifdef SKY_DEDICATED_SERVER_STREAM
#include <network/stream/StreamTransports.h>
#endif

#include <gtest/gtest.h>

namespace {

    class DedicatedServerTestEnvironment final : public ::testing::Environment {
    public:
        void SetUp() override
        {
            sky::net::RegisterNetworkWorldMeta(sky::SerializationContext::Get());
#ifdef SKY_DEDICATED_SERVER_UDP
            sky::net::RegisterUdpTransportFactories();
#endif
#ifdef SKY_DEDICATED_SERVER_STREAM
            sky::net::RegisterStreamTransportFactories();
#endif
        }

        void TearDown() override
        {
#ifdef SKY_DEDICATED_SERVER_STREAM
            sky::net::UnregisterStreamTransportFactories();
#endif
#ifdef SKY_DEDICATED_SERVER_UDP
            sky::net::UnregisterUdpTransportFactories();
#endif
        }
    };

} // namespace

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::AddGlobalTestEnvironment(new DedicatedServerTestEnvironment());
    return RUN_ALL_TESTS();
}
