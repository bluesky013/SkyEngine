//
// Created on 2026/10/01.
//

#pragma once

#include <network/NetworkChannels.h>

#include <cstdint>

namespace sky::net {

    using LockstepFrame    = uint64_t;
    using LockstepPlayerId = uint32_t;

    inline constexpr uint32_t LOCKSTEP_MAX_RESYNC_BYTES = 4u * 1024u * 1024u;

    enum class LockstepMessage : uint8_t {
        Input         = 1,  // client -> authority: one player's input for a frame
        Frame         = 2,  // authority -> clients: the authoritative input frame
        Hash          = 3,  // authority -> clients: authoritative state hash for a frame
        ResyncRequest = 4,  // client -> authority: request a state snapshot
        ResyncState   = 5,  // authority -> client: single-packet state snapshot to restore
        ResyncChunk   = 6,  // authority -> client: fragmented state snapshot chunk
        Count
    };

} // namespace sky::net
