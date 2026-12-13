//
// Created on 2026/12/03.
//

#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace sky {
    // The SHA-256 message length is limited to UINT64_MAX / 8 bytes.
    std::array<uint8_t, 32> Sha256(std::span<const uint8_t> bytes);
} // namespace sky
