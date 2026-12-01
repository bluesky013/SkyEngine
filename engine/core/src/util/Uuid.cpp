//
// Created by Zach Lee on 2021/12/4.
//

#include <core/util/Uuid.h>

#include <array>
#include <bit>
#include <core/math/Random.h>
#include <core/math/Sfmt.h>
#include <limits>

namespace sky {

    namespace {
        class UuidNameHash {
        public:
            void Append(uint8_t value)
            {
                block[used++] = value;
                if (used == block.size()) {
                    Compress();
                    used = 0;
                }
            }

            Uuid Finish(uint64_t bitLength)
            {
                Append(0x80);
                while (used != 56)
                    Append(0);
                for (int shift = 56; shift >= 0; shift -= 8)
                    Append(static_cast<uint8_t>(bitLength >> shift));
                Uuid result;
                for (size_t i = 0; i < sizeof(result.data); ++i)
                    result.data[i] = static_cast<uint8_t>(state[i / 4] >> (24 - (i % 4) * 8));
                return result;
            }

        private:
            void Compress()
            {
                std::array<uint32_t, 80> words{};
                for (size_t i = 0; i < 16; ++i)
                    words[i] = (uint32_t{block[i * 4]} << 24) | (uint32_t{block[i * 4 + 1]} << 16) | (uint32_t{block[i * 4 + 2]} << 8) |
                               uint32_t{block[i * 4 + 3]};
                for (size_t i = 16; i < words.size(); ++i)
                    words[i] = std::rotl(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16], 1);
                auto a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
                for (size_t i = 0; i < words.size(); ++i) {
                    uint32_t mix, constant;
                    if (i < 20) {
                        mix      = (b & c) | (~b & d);
                        constant = 0x5A827999u;
                    } else if (i < 40) {
                        mix      = b ^ c ^ d;
                        constant = 0x6ED9EBA1u;
                    } else if (i < 60) {
                        mix      = (b & c) | (b & d) | (c & d);
                        constant = 0x8F1BBCDCu;
                    } else {
                        mix      = b ^ c ^ d;
                        constant = 0xCA62C1D6u;
                    }
                    const uint32_t next = std::rotl(a, 5) + mix + e + constant + words[i];
                    e                   = d;
                    d                   = c;
                    c                   = std::rotl(b, 30);
                    b                   = a;
                    a                   = next;
                }
                state[0] += a;
                state[1] += b;
                state[2] += c;
                state[3] += d;
                state[4] += e;
            }

            std::array<uint32_t, 5> state{0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
            std::array<uint8_t, 64> block{};
            size_t                  used = 0;
        };
    } // namespace

    Uuid Uuid::CreateNameV5(const Uuid &nameSpace, std::string_view name)
    {
        if (name.size() > std::numeric_limits<uint64_t>::max() / 8 - sizeof(nameSpace.data))
            return {};
        UuidNameHash hash;
        for (const auto byte : nameSpace.data)
            hash.Append(byte);
        for (const char byte : name)
            hash.Append(static_cast<uint8_t>(byte));
        auto result    = hash.Finish((uint64_t{name.size()} + sizeof(nameSpace.data)) * 8);
        result.data[6] = (result.data[6] & 0x0F) | 0x50;
        result.data[8] = (result.data[8] & 0x3F) | 0x80;
        return result;
    }

    const Uuid &Uuid::GetEmpty()
    {
        static Uuid empty;
        return empty;
    }

    Uuid Uuid::Create()
    {
        Uuid res;
        Random::Gen(&res, sizeof(Uuid));

        res.data[8] &= 0xBF;
        res.data[8] |= 0x80;
        res.data[6] &= 0x4F;
        res.data[6] |= 0x40;
        return res;
    }

    Uuid Uuid::CreateWithSeed(uint32_t seed)
    {
        Uuid       res;
        SFMTRandom random(seed);
        auto      *lPtr = reinterpret_cast<uint64_t *>(&res);
        lPtr[0]         = random.GenU64();
        lPtr[1]         = random.GenU64();

        res.data[8] &= 0xBF;
        res.data[8] |= 0x80;
        res.data[6] &= 0x4F;
        res.data[6] |= 0x40;
        return res;
    }

    std::string Uuid::ToString() const
    {
        std::string res = "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx";
        char       *out = res.data();
        for (uint32_t i = 0; i < 16; ++i) {
            if (i == 4 || i == 6 || i == 8 || i == 10) {
                *out++ = '-';
            }

            unsigned char ch = data[i];
            *out++           = DIGITS[(ch >> 4)];
            *out++           = DIGITS[(ch & 15)];
        }
        return res;
    }

    void Uuid::FromString(const std::string &str)
    {
        *this = Uuid::CreateFromString(str);
    }

} // namespace sky
