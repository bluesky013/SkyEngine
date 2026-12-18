//
// Created on 2026/09/25.
//

#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace sky::net {

    using Sha256Digest = std::array<uint8_t, 32>;

    Sha256Digest Sha256(std::span<const uint8_t> data);
    Sha256Digest HmacSha256(std::span<const uint8_t> key, std::span<const uint8_t> data);

} // namespace sky::net
