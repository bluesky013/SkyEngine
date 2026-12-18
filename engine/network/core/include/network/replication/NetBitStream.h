//
// Created on 2026/12/15.
//

#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace sky::net {

    // Compact LSB-first bit writer for gameplay input streams and tightly quantized state records.
    class NetBitWriter {
    public:
        explicit NetBitWriter(std::vector<uint8_t> &out) : buffer(out) {}

        void WriteBits(uint64_t value, uint8_t bitCount)
        {
            if (bitCount == 0u || bitCount > 64u) {
                return;
            }
            const uint64_t mask = (bitCount == 64u) ? ~static_cast<uint64_t>(0u)
                                                    : ((static_cast<uint64_t>(1u) << bitCount) - 1u);
            uint64_t v   = value & mask;
            uint8_t  rem = bitCount;
            while (rem > 0u) {
                const uint8_t  avail    = static_cast<uint8_t>(64u - bitAccumCount);
                const uint8_t  take     = std::min<uint8_t>(rem, avail);
                const uint64_t partMask = (take == 64u) ? ~static_cast<uint64_t>(0u)
                                                        : ((static_cast<uint64_t>(1u) << take) - 1u);
                bitAccum |= (v & partMask) << bitAccumCount;
                bitAccumCount += take;
                v = (take == 64u) ? 0u : (v >> take);
                rem -= take;
                while (bitAccumCount >= 8u) {
                    buffer.push_back(static_cast<uint8_t>(bitAccum & 0xFFu));
                    bitAccum >>= 8u;
                    bitAccumCount -= 8u;
                }
            }
            totalBits += bitCount;
        }

        void WriteBool(bool value) { WriteBits(value ? 1u : 0u, 1u); }

        void WriteRangedInt(int32_t value, int32_t minVal, int32_t maxVal)
        {
            if (maxVal <= minVal) {
                return;
            }
            const int32_t  clamped = std::clamp(value, minVal, maxVal);
            const uint64_t range   = static_cast<uint64_t>(static_cast<int64_t>(maxVal) - static_cast<int64_t>(minVal));
            const uint8_t  bits    = static_cast<uint8_t>(std::bit_width(range));
            const uint64_t encoded = static_cast<uint64_t>(static_cast<int64_t>(clamped) - static_cast<int64_t>(minVal));
            WriteBits(encoded, bits);
        }

        void WriteQuantizedFloat(float value, float minVal, float maxVal, uint8_t bitCount)
        {
            if (bitCount == 0u || bitCount > 31u || !std::isfinite(minVal) || !std::isfinite(maxVal) ||
                !(maxVal > minVal)) {
                return;
            }
            const uint64_t maxQuant = (static_cast<uint64_t>(1u) << bitCount) - 1u;
            if (!std::isfinite(value)) {
                WriteBits(value > 0.0f ? maxQuant : 0u, bitCount);
                return;
            }
            const double norm = std::clamp((static_cast<double>(value) - static_cast<double>(minVal)) /
                                               (static_cast<double>(maxVal) - static_cast<double>(minVal)),
                                           0.0, 1.0);
            const uint64_t quant = static_cast<uint64_t>(std::llround(norm * static_cast<double>(maxQuant)));
            WriteBits(std::min(quant, maxQuant), bitCount);
        }

        void Flush()
        {
            if (bitAccumCount > 0u) {
                buffer.push_back(static_cast<uint8_t>(bitAccum & 0xFFu));
                bitAccum      = 0u;
                bitAccumCount = 0u;
            }
        }

        size_t BitSize() const { return totalBits; }
        size_t ByteSize() const { return (totalBits + 7u) / 8u; }

    private:
        std::vector<uint8_t> &buffer;
        uint64_t              bitAccum      = 0u;
        uint8_t               bitAccumCount = 0u;
        size_t                totalBits     = 0u;
    };

    // Matching LSB-first bit reader with strict bounds checks (never overwrites out on failure).
    class NetBitReader {
    public:
        explicit NetBitReader(std::span<const uint8_t> in) : data(in), totalBits(in.size() * 8u) {}

        bool ReadBits(uint8_t bitCount, uint64_t &out)
        {
            if (bitCount == 0u || bitCount > 64u || static_cast<size_t>(bitCount) > BitsRemaining()) {
                overflow = true;
                return false;
            }
            uint64_t result = 0u;
            uint8_t  filled = 0u;
            while (filled < bitCount) {
                const size_t   byteIdx = bitOffset / 8u;
                const uint8_t  bitIdx  = static_cast<uint8_t>(bitOffset % 8u);
                const uint8_t  avail   = static_cast<uint8_t>(8u - bitIdx);
                const uint8_t  take    = std::min<uint8_t>(static_cast<uint8_t>(bitCount - filled), avail);
                const uint8_t  mask    = static_cast<uint8_t>((1u << take) - 1u);
                const uint64_t bits    = static_cast<uint64_t>((data[byteIdx] >> bitIdx) & mask);
                result |= (bits << filled);
                bitOffset += take;
                filled += take;
            }
            out = result;
            return true;
        }

        bool ReadBool(bool &out)
        {
            uint64_t v = 0u;
            if (!ReadBits(1u, v)) {
                return false;
            }
            out = (v != 0u);
            return true;
        }

        bool ReadRangedInt(int32_t minVal, int32_t maxVal, int32_t &out)
        {
            if (maxVal < minVal) {
                overflow = true;
                return false;
            }
            if (maxVal == minVal) {
                out = minVal;
                return true;
            }
            const uint64_t range = static_cast<uint64_t>(static_cast<int64_t>(maxVal) - static_cast<int64_t>(minVal));
            const uint8_t  bits  = static_cast<uint8_t>(std::bit_width(range));
            uint64_t       raw   = 0u;
            if (!ReadBits(bits, raw) || raw > range) {
                overflow = true;
                return false;
            }
            out = static_cast<int32_t>(static_cast<int64_t>(minVal) + static_cast<int64_t>(raw));
            return true;
        }

        bool ReadQuantizedFloat(float minVal, float maxVal, uint8_t bitCount, float &out)
        {
            if (bitCount == 0u || bitCount > 31u || !std::isfinite(minVal) || !std::isfinite(maxVal) ||
                !(maxVal > minVal)) {
                overflow = true;
                return false;
            }
            uint64_t raw = 0u;
            if (!ReadBits(bitCount, raw)) {
                return false;
            }
            const uint64_t maxQuant = (static_cast<uint64_t>(1u) << bitCount) - 1u;
            const double   norm     = static_cast<double>(raw) / static_cast<double>(maxQuant);
            out = static_cast<float>(static_cast<double>(minVal) +
                                     norm * (static_cast<double>(maxVal) - static_cast<double>(minVal)));
            return true;
        }

        size_t BitsRemaining() const { return bitOffset <= totalBits ? totalBits - bitOffset : 0u; }
        bool   Ok() const { return !overflow; }

    private:
        std::span<const uint8_t> data;
        size_t                   totalBits = 0u;
        size_t                   bitOffset = 0u;
        bool                     overflow  = false;
    };

} // namespace sky::net
