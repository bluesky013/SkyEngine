//
// Created on 2026/12/13.
//

#pragma once

#include <dedicated_server/control/ControlPlaneService.h>
#include <network/NetworkAddress.h>

#include <cstdint>
#include <memory>

namespace sky::net {

    // Non-blocking Standalone Asio HTTP/1.1 control server driving ControlPlaneService.
    class AsioControlServer {
    public:
        explicit AsioControlServer(ControlPlaneService &service);
        ~AsioControlServer();

        bool           Start(const NetworkAddress &bindAddress);
        uint32_t       Poll(uint32_t waitMs = 0);
        void           Stop();
        bool           HasActiveSessions() const;
        NetworkAddress GetBoundAddress() const;

        // Lightweight synchronous HTTP/1.1 helper for orchestrator/integration tests (no exceptions).
        static bool SendHttpRequest(const NetworkAddress &target, const ControlHttpRequest &request,
                                    ControlHttpResponse &responseOut);

    private:
        struct Impl;
        std::unique_ptr<Impl> impl;
    };

} // namespace sky::net
