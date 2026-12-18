//
// Created on 2026/12/13.
//

#pragma once

#include <network/detail/ByteCodec.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace sky::net {

    // Deterministic fixed-width quantizers for bandwidth-sensitive replicated fields.
    namespace NetQuantize {

        inline uint16_t QuantizeFloat16(float value, float minVal, float maxVal)
        {
            if (!std::isfinite(minVal) || !std::isfinite(maxVal) || !(maxVal > minVal) || std::isnan(value)) {
                return 0;
            }
            if (std::isinf(value)) {
                return value > 0.0f ? 65535u : 0u;
            }
            const double clamped = std::clamp(static_cast<double>(value), static_cast<double>(minVal),
                                              static_cast<double>(maxVal));
            const double norm    = (clamped - static_cast<double>(minVal)) /
                                   (static_cast<double>(maxVal) - static_cast<double>(minVal));
            const double scaled  = norm * 65535.0 + 0.5;
            return static_cast<uint16_t>(std::clamp(scaled, 0.0, 65535.0));
        }

        inline float DequantizeFloat16(uint16_t quantized, float minVal, float maxVal)
        {
            if (!std::isfinite(minVal) || !std::isfinite(maxVal) || !(maxVal > minVal)) {
                return std::isfinite(minVal) ? minVal : 0.0f;
            }
            const double span = static_cast<double>(maxVal) - static_cast<double>(minVal);
            return static_cast<float>(static_cast<double>(minVal) + (static_cast<double>(quantized) / 65535.0) * span);
        }

        inline void WriteVec3Quantized16(ByteWriter &writer, float x, float y, float z, float minBound, float maxBound)
        {
            writer.U16(QuantizeFloat16(x, minBound, maxBound));
            writer.U16(QuantizeFloat16(y, minBound, maxBound));
            writer.U16(QuantizeFloat16(z, minBound, maxBound));
        }

        inline bool ReadVec3Quantized16(ByteReader &reader, float &x, float &y, float &z, float minBound, float maxBound)
        {
            uint16_t qx = 0;
            uint16_t qy = 0;
            uint16_t qz = 0;
            if (!reader.U16(qx) || !reader.U16(qy) || !reader.U16(qz)) {
                return false;
            }
            x = DequantizeFloat16(qx, minBound, maxBound);
            y = DequantizeFloat16(qy, minBound, maxBound);
            z = DequantizeFloat16(qz, minBound, maxBound);
            return true;
        }

        // Smallest-three unit quaternion encoding in 48 bits: 2-bit largest index + 3x15-bit signed components.
        inline uint64_t PackQuatSmallestThree48(float x, float y, float z, float w)
        {
            std::array<float, 4> q{x, y, z, w};
            const bool allFinite = std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && std::isfinite(w);
            const float len = allFinite ? std::sqrt(x * x + y * y + z * z + w * w) : 0.0f;
            if (len > 1e-6f && std::isfinite(len)) {
                for (float &v : q) {
                    v /= len;
                }
            } else {
                q = {0.0f, 0.0f, 0.0f, 1.0f};
            }

            uint32_t largestIdx = 0;
            float    largestAbs = std::fabs(q[0]);
            for (uint32_t i = 1; i < 4; ++i) {
                const float a = std::fabs(q[i]);
                if (a > largestAbs) {
                    largestAbs = a;
                    largestIdx = i;
                }
            }
            // Flip sign so the omitted largest component is positive.
            const float sign = q[largestIdx] < 0.0f ? -1.0f : 1.0f;
            constexpr float INV_SQRT2 = 0.7071067811865475244f;
            constexpr float MAX_Q15   = 32767.0f;

            uint64_t packed = static_cast<uint64_t>(largestIdx) & 0x3ull;
            uint32_t shift  = 2;
            for (uint32_t i = 0; i < 4; ++i) {
                if (i == largestIdx) {
                    continue;
                }
                const float comp = std::clamp(q[i] * sign, -INV_SQRT2, INV_SQRT2);
                const float norm = (comp + INV_SQRT2) / (2.0f * INV_SQRT2);
                const uint32_t q15 = static_cast<uint32_t>(std::clamp(norm * MAX_Q15 + 0.5f, 0.0f, MAX_Q15));
                packed |= (static_cast<uint64_t>(q15) & 0x7FFFull) << shift;
                shift += 15;
            }
            return packed;
        }

        inline void UnpackQuatSmallestThree48(uint64_t packed, float &x, float &y, float &z, float &w)
        {
            constexpr float INV_SQRT2 = 0.7071067811865475244f;
            constexpr float MAX_Q15   = 32767.0f;

            const uint32_t largestIdx = static_cast<uint32_t>(packed & 0x3ull);
            std::array<float, 4> q{};
            float sumSq = 0.0f;
            uint32_t shift = 2;
            for (uint32_t i = 0; i < 4; ++i) {
                if (i == largestIdx) {
                    continue;
                }
                const uint32_t q15 = static_cast<uint32_t>((packed >> shift) & 0x7FFFull);
                const float comp = (static_cast<float>(q15) / MAX_Q15) * (2.0f * INV_SQRT2) - INV_SQRT2;
                q[i] = comp;
                sumSq += comp * comp;
                shift += 15;
            }
            q[largestIdx] = std::sqrt(std::max(0.0f, 1.0f - sumSq));
            x = q[0];
            y = q[1];
            z = q[2];
            w = q[3];
        }

        inline void WriteQuat48(ByteWriter &writer, float x, float y, float z, float w)
        {
            const uint64_t packed = PackQuatSmallestThree48(x, y, z, w);
            for (uint32_t i = 0; i < 6; ++i) {
                writer.U8(static_cast<uint8_t>((packed >> (i * 8u)) & 0xFFu));
            }
        }

        inline bool ReadQuat48(ByteReader &reader, float &x, float &y, float &z, float &w)
        {
            uint64_t packed = 0;
            for (uint32_t i = 0; i < 6; ++i) {
                uint8_t byte = 0;
                if (!reader.U8(byte)) {
                    return false;
                }
                packed |= static_cast<uint64_t>(byte) << (i * 8u);
            }
            UnpackQuatSmallestThree48(packed, x, y, z, w);
            return true;
        }

        // IEEE-754 binary16 (half-precision float) conversion.
        inline uint16_t EncodeHalfFloat(float value)
        {
            uint32_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            const uint32_t sign = (bits >> 16u) & 0x8000u;
            const int32_t  exp  = static_cast<int32_t>((bits >> 23u) & 0xFFu) - 127;
            const uint32_t mant = bits & 0x7FFFFFu;

            if (exp == 128) {
                // Inf or NaN
                return static_cast<uint16_t>(sign | 0x7C00u | (mant != 0u ? 0x0200u : 0u));
            }
            if (exp > 15) {
                // Overflow -> clamp to max finite half float
                return static_cast<uint16_t>(sign | 0x7BFFu);
            }
            if (exp >= -14) {
                const uint32_t halfExp  = static_cast<uint32_t>(exp + 15) << 10u;
                const uint32_t rounded  = mant + 0x1000u;
                if ((rounded & 0x800000u) != 0u) {
                    if (exp + 16 > 30) {
                        return static_cast<uint16_t>(sign | 0x7BFFu);
                    }
                    return static_cast<uint16_t>(sign | ((static_cast<uint32_t>(exp + 16)) << 10u));
                }
                return static_cast<uint16_t>(sign | halfExp | (rounded >> 13u));
            }
            if (exp >= -24) {
                const uint32_t shifted = (mant | 0x800000u) >> static_cast<uint32_t>(-14 - exp + 13);
                return static_cast<uint16_t>(sign | shifted);
            }
            return static_cast<uint16_t>(sign);
        }

        inline float DecodeHalfFloat(uint16_t half)
        {
            const uint32_t sign = (static_cast<uint32_t>(half & 0x8000u)) << 16u;
            const uint32_t exp  = (half >> 10u) & 0x1Fu;
            const uint32_t mant = half & 0x3FFu;

            uint32_t outBits = 0;
            if (exp == 0u) {
                if (mant == 0u) {
                    outBits = sign;
                } else {
                    float sub = static_cast<float>(mant) * (1.0f / static_cast<float>(1u << 24u));
                    if (sign != 0u) {
                        sub = -sub;
                    }
                    return sub;
                }
            } else if (exp == 31u) {
                outBits = sign | 0x7F800000u | (mant << 13u);
            } else {
                outBits = sign | ((exp + 112u) << 23u) | (mant << 13u);
            }
            float result = 0.0f;
            std::memcpy(&result, &outBits, sizeof(result));
            return result;
        }

        // 32-bit octahedral unit vector encoding (2x16-bit signed SNORM octahedral coordinates).
        inline uint32_t PackOctahedralNormal32(float x, float y, float z)
        {
            const bool allFinite = std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
            const float len = allFinite ? std::sqrt(x * x + y * y + z * z) : 0.0f;
            if (len > 1e-6f && std::isfinite(len)) {
                x /= len;
                y /= len;
                z /= len;
            } else {
                x = 0.0f;
                y = 1.0f;
                z = 0.0f;
            }
            const float invL1 = 1.0f / (std::fabs(x) + std::fabs(y) + std::fabs(z));
            float ox = x * invL1;
            float oy = y * invL1;
            if (z < 0.0f) {
                const float wrappedX = (1.0f - std::fabs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
                const float wrappedY = (1.0f - std::fabs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
                ox = wrappedX;
                oy = wrappedY;
            }
            const uint16_t qx = QuantizeFloat16(ox, -1.0f, 1.0f);
            const uint16_t qy = QuantizeFloat16(oy, -1.0f, 1.0f);
            return static_cast<uint32_t>(qx) | (static_cast<uint32_t>(qy) << 16u);
        }

        inline void UnpackOctahedralNormal32(uint32_t packed, float &x, float &y, float &z)
        {
            const float ox = DequantizeFloat16(static_cast<uint16_t>(packed & 0xFFFFu), -1.0f, 1.0f);
            const float oy = DequantizeFloat16(static_cast<uint16_t>((packed >> 16u) & 0xFFFFu), -1.0f, 1.0f);
            float nx = ox;
            float ny = oy;
            const float nz = 1.0f - std::fabs(ox) - std::fabs(oy);
            if (nz < 0.0f) {
                const float oldX = nx;
                nx = (1.0f - std::fabs(ny)) * (oldX >= 0.0f ? 1.0f : -1.0f);
                ny = (1.0f - std::fabs(oldX)) * (ny >= 0.0f ? 1.0f : -1.0f);
            }
            const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (len > 1e-6f) {
                x = nx / len;
                y = ny / len;
                z = nz / len;
            } else {
                x = 0.0f;
                y = 1.0f;
                z = 0.0f;
            }
        }

        inline void WriteOctahedralNormal32(ByteWriter &writer, float x, float y, float z)
        {
            writer.U32(PackOctahedralNormal32(x, y, z));
        }

        inline bool ReadOctahedralNormal32(ByteReader &reader, float &x, float &y, float &z)
        {
            uint32_t packed = 0;
            if (!reader.U32(packed)) {
                return false;
            }
            UnpackOctahedralNormal32(packed, x, y, z);
            return true;
        }

    } // namespace NetQuantize

} // namespace sky::net
