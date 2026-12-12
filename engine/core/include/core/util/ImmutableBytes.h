//
// Created on 2026/12/03.
//

#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace sky {
    class ImmutableBytes final {
    public:
        static std::shared_ptr<const ImmutableBytes> Copy(std::string_view value)
        {
            return std::shared_ptr<const ImmutableBytes>(new const ImmutableBytes(value));
        }
        ImmutableBytes(const ImmutableBytes &)            = delete;
        ImmutableBytes &operator=(const ImmutableBytes &) = delete;

        const std::string &String() const
        {
            return bytes;
        }
        std::span<const uint8_t> Bytes() const
        {
            return {reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()};
        }
        uint64_t RetainedBytes() const
        {
            return sizeof(ImmutableBytes) + bytes.capacity() + 1;
        }

    private:
        explicit ImmutableBytes(std::string_view value) : bytes(value)
        {
        }
        const std::string bytes;
    };
} // namespace sky
