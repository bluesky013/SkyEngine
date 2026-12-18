//
// Created by Zach Lee on 2021/12/3.
//

#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace sky {

    constexpr uint32_t FNVPrime32      = 0x01000193;
    constexpr uint32_t FNVOffsetBias32 = 0x811c9dc5;

    constexpr uint64_t FNVPrime64      = 0x00000100000001B3;
    constexpr uint64_t FNVOffsetBias64 = 0xcbf29ce484222325;

    inline constexpr uint32_t Fnv1a32Step(uint32_t seed, uint32_t value) noexcept
    {
        return (seed ^ value) * FNVPrime32;
    }

    inline constexpr uint32_t Fnv1a32(std::span<const uint8_t> bytes, uint32_t seed = FNVOffsetBias32)
    {
        uint32_t res = seed;
        for (const uint8_t byte : bytes) {
            res = Fnv1a32Step(res, byte);
        }
        return res;
    }

    inline constexpr uint32_t Fnv1a32(std::string_view str, uint32_t seed = FNVOffsetBias32)
    {
        uint32_t res  = seed;
        auto     size = static_cast<uint32_t>(str.size());
        for (uint32_t i = 0; i < size; ++i) {
            // Cast to uint8_t so signed/unsigned char differences never change the hash.
            res = Fnv1a32Step(res, static_cast<uint8_t>(str[i]));
        }
        return res;
    }

    inline constexpr uint64_t Fnv1a64(std::span<const uint8_t> bytes, uint64_t seed = FNVOffsetBias64)
    {
        uint64_t res = seed;
        for (const uint8_t byte : bytes) {
            res ^= byte;
            res *= FNVPrime64;
        }
        return res;
    }

    inline constexpr uint64_t Fnv1a64(std::string_view str, uint64_t seed = FNVOffsetBias64)
    {
        uint64_t res  = seed;
        uint64_t size = str.size();
        for (uint64_t i = 0; i < size; ++i) {
            res ^= static_cast<uint8_t>(str[i]);
            res *= FNVPrime64;
        }
        return res;
    }

} // namespace sky
