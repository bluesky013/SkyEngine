//
// Created on 2026/09/25.
//

#include <network/LoopbackTransport.h>

#include "Conformance.h"
#include "Harness.h"

#include <gtest/gtest.h>

using namespace sky::net;
using namespace sky::net::test;

TEST(NetworkConformanceTest, LoopbackTransport)
{
    LoopbackHub hub;
    TransportConfig cfg;
    cfg.hub = &hub;

    RunTransportConformance(
        [cfg]() -> TransportPtr { return MakeTransportPtr<LoopbackTransport>(cfg); },
        [cfg]() -> TransportPtr { return MakeTransportPtr<LoopbackTransport>(cfg); },
        LOOPBACK_ADDR);
}
