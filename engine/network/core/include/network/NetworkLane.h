//
// Created on 2026/09/25.
//

#pragma once

#include <network/ConnectionId.h>

#include <cstdint>
#include <unordered_set>

namespace sky::net {

    // Fixed connection partition tracking per-lane active handles and byte counters.
    struct NetworkLane {
        uint32_t                                           id       = 0;
        uint64_t                                           bytesIn  = 0;
        uint64_t                                           bytesOut = 0;
        std::unordered_set<ConnectionId, ConnectionIdHash> connections;

        void Add(ConnectionId connection) { connections.insert(connection); }
        void Remove(ConnectionId connection) { connections.erase(connection); }
    };

} // namespace sky::net
