//
// Created on 2026/12/18.
//

#pragma once

#include <network/stream/TcpTlsTransport.h>
#include <network/stream/WebSocketTransport.h>

namespace sky::net {

    void RegisterStreamTransportFactories();
    void UnregisterStreamTransportFactories();

} // namespace sky::net
