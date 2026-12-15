//
// Created on 2026/12/13.
//

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

namespace sky::net {

    class NetBufferPool;

    struct NetBufferPoolStats {
        uint64_t hits                 = 0;
        uint64_t misses               = 0;
        uint64_t oversizedAllocations = 0;
        uint32_t inUse                = 0;
        uint32_t cached               = 0;
    };

    // Move-only RAII byte buffer that automatically returns its storage to NetBufferPool on destruction.
    class PooledNetBuffer {
    public:
        PooledNetBuffer() = default;
        PooledNetBuffer(NetBufferPool *owner, uint8_t tier, std::vector<uint8_t> &&buf, uint8_t shard = 0) noexcept
            : pool(owner), storage(std::move(buf)), tierIndex(tier), shardIndex(shard)
        {
        }

        PooledNetBuffer(const PooledNetBuffer &)            = delete;
        PooledNetBuffer &operator=(const PooledNetBuffer &) = delete;

        PooledNetBuffer(PooledNetBuffer &&other) noexcept
            : pool(other.pool), storage(std::move(other.storage)), tierIndex(other.tierIndex),
              shardIndex(other.shardIndex)
        {
            other.pool       = nullptr;
            other.tierIndex  = UNPOOLED_TIER;
            other.shardIndex = 0;
        }

        PooledNetBuffer &operator=(PooledNetBuffer &&other) noexcept
        {
            if (this != &other) {
                Reset();
                pool             = other.pool;
                storage          = std::move(other.storage);
                tierIndex        = other.tierIndex;
                shardIndex       = other.shardIndex;
                other.pool       = nullptr;
                other.tierIndex  = UNPOOLED_TIER;
                other.shardIndex = 0;
            }
            return *this;
        }

        ~PooledNetBuffer() { Reset(); }

        void Reset() noexcept;

        uint8_t       *Data() noexcept { return storage.data(); }
        const uint8_t *Data() const noexcept { return storage.data(); }
        size_t         Size() const noexcept { return storage.size(); }
        size_t         Capacity() const noexcept { return storage.capacity(); }
        bool           Empty() const noexcept { return storage.empty(); }

        uint8_t       &operator[](size_t index) noexcept { return storage[index]; }
        const uint8_t &operator[](size_t index) const noexcept { return storage[index]; }

        std::span<const uint8_t> Span() const noexcept { return storage; }
        std::span<uint8_t>       MutableSpan() noexcept { return storage; }

        static constexpr uint8_t UNPOOLED_TIER = 0xFFu;

    private:
        NetBufferPool       *pool       = nullptr;
        std::vector<uint8_t> storage;
        uint8_t              tierIndex  = UNPOOLED_TIER;
        uint8_t              shardIndex = 0;
    };

    // Sharded fixed-tier buffer pool (128 / 512 / 1536 / 4096 B) eliminating cross-lane lock contention.
    class NetBufferPool {
    public:
        static constexpr size_t                TIER_COUNT  = 4;
        static constexpr size_t                SHARD_COUNT = 8;
        static constexpr std::array<size_t, 4> TIER_SIZES  = {128u, 512u, 1536u, 4096u};

        explicit NetBufferPool(uint32_t maxCachedPerTier = 256);

        PooledNetBuffer Acquire(size_t size, uint32_t shardHint = 0);
        PooledNetBuffer CopyFrom(std::span<const uint8_t> data, uint32_t shardHint = 0);
        PooledNetBuffer FrameWithHeader(uint8_t logicalChannel, uint8_t flags, std::span<const uint8_t> payload,
                                        uint32_t shardHint = 0);

        NetBufferPoolStats GetStats() const;
        void               ClearCache();

    private:
        friend class PooledNetBuffer;
        void Release(uint8_t shard, uint8_t tier, std::vector<uint8_t> &&buf) noexcept;

        struct alignas(64) PoolShard {
            mutable std::mutex                               mutex;
            std::array<std::vector<std::vector<uint8_t>>, 4> freeLists;
        };

        uint32_t                             maxPerTier = 256;
        std::array<PoolShard, SHARD_COUNT>   shards;
        std::atomic<uint64_t>                statHits{0};
        std::atomic<uint64_t>                statMisses{0};
        std::atomic<uint64_t>                statOversized{0};
        std::atomic<uint32_t>                statInUse{0};
        std::atomic<uint32_t>                statCached{0};
    };

} // namespace sky::net
