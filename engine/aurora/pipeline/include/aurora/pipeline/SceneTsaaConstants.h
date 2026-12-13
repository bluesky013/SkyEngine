//
// Created on 2026/12/06.
//

#pragma once

#include <cstdint>

namespace sky::aurora {
    inline constexpr uint32_t TSAA_REASON_ACCEPTED         = 0;
    inline constexpr uint32_t TSAA_REASON_NO_HISTORY       = 1;
    inline constexpr uint32_t TSAA_REASON_INVALID_CURRENT  = 2;
    inline constexpr uint32_t TSAA_REASON_INVALID_MOTION   = 3;
    inline constexpr uint32_t TSAA_REASON_OUT_OF_BOUNDS    = 4;
    inline constexpr uint32_t TSAA_REASON_INVALID_HISTORY  = 5;
    inline constexpr uint32_t TSAA_REASON_DEPTH_MISMATCH   = 6;
    inline constexpr uint32_t TSAA_REASON_REACTIVE         = 7;
    inline constexpr uint32_t TSAA_REASON_UNKNOWN_RESPONSE = 8;
    inline constexpr uint32_t TSAA_REASON_END              = 9;
} // namespace sky::aurora
