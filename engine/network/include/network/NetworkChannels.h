//
// Created on 2026/12/14.
//

#pragma once

#include <network/NetworkTypes.h>

namespace sky::net {

    // Reserved logical channel map on NetworkHost (0..15 reserved for engine subsystems; >=16 for user/game traffic).
    inline constexpr ChannelId CONTROL_CHANNEL           = 0;
    inline constexpr ChannelId REPLICATION_STATE_CHANNEL = 1;
    inline constexpr ChannelId REPLICATION_EVENT_CHANNEL = 2;
    inline constexpr ChannelId PREDICTION_INPUT_CHANNEL  = 3;
    inline constexpr ChannelId LOCKSTEP_CHANNEL          = 4;
    inline constexpr ChannelId CHANNEL_WORLD_LIFECYCLE   = 5;
    inline constexpr ChannelId CHANNEL_CLUSTER_RPC       = 6;
    inline constexpr ChannelId CHANNEL_GAMEPLAY_RPC      = 7;
    inline constexpr ChannelId CHANNEL_USER_BASE         = 16;

} // namespace sky::net
