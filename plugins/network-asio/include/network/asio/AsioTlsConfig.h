//
// Created on 2026/12/14.
//

#pragma once

#include <cstdint>
#include <string>

namespace sky::net {

    struct AsioTlsConfig {
        bool        enabled     = false;
        bool        verifyPeer  = false; // Enables mutual TLS (mTLS) peer certificate verification.
        uint32_t    ioLaneCount = 1;     // >1 enables per-lane io_context sharding via PumpLane().
        std::string certPem;
        std::string keyPem;
        std::string caPem;
        std::string certFile;
        std::string keyFile;
        std::string caFile;
    };

} // namespace sky::net
