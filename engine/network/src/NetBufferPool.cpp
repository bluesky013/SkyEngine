//
// Created on 2026/12/13.
//

#include <network/NetBufferPool.h>

#include <cstring>

namespace sky::net {

    void PooledNetBuffer::Reset() noexcept
    {
        if (pool != nullptr && tierIndex < NetBufferPool::TIER_COUNT) {
            pool->Release(shardIndex, tierIndex, std::move(storage));
        } else {
            storage.clear();
        }
        pool       = nullptr;
        tierIndex  = UNPOOLED_TIER;
        shardIndex = 0;
    }

    NetBufferPool::NetBufferPool(uint32_t maxCachedPerTier) : maxPerTier(maxCachedPerTier) {}

    PooledNetBuffer NetBufferPool::Acquire(size_t size, uint32_t shardHint)
    {
        uint8_t tier = PooledNetBuffer::UNPOOLED_TIER;
        for (size_t i = 0; i < TIER_COUNT; ++i) {
            if (size <= TIER_SIZES[i]) {
                tier = static_cast<uint8_t>(i);
                break;
            }
        }
        if (tier == PooledNetBuffer::UNPOOLED_TIER) {
            statOversized.fetch_add(1u, std::memory_order_relaxed);
            std::vector<uint8_t> buf(size);
            return PooledNetBuffer(nullptr, PooledNetBuffer::UNPOOLED_TIER, std::move(buf), 0u);
        }

        const uint8_t        shardIdx = static_cast<uint8_t>(shardHint % SHARD_COUNT);
        PoolShard           &shard    = shards[shardIdx];
        std::vector<uint8_t> buf;
        bool                 hit = false;
        {
            std::lock_guard<std::mutex> lock(shard.mutex);
            auto &list = shard.freeLists[tier];
            if (!list.empty()) {
                buf = std::move(list.back());
                list.pop_back();
                hit = true;
            }
        }
        if (hit) {
            statHits.fetch_add(1u, std::memory_order_relaxed);
            statCached.fetch_sub(1u, std::memory_order_relaxed);
        } else {
            statMisses.fetch_add(1u, std::memory_order_relaxed);
            buf.reserve(TIER_SIZES[tier]);
        }
        statInUse.fetch_add(1u, std::memory_order_relaxed);
        buf.resize(size);
        return PooledNetBuffer(this, tier, std::move(buf), shardIdx);
    }

    PooledNetBuffer NetBufferPool::CopyFrom(std::span<const uint8_t> data, uint32_t shardHint)
    {
        PooledNetBuffer buf = Acquire(data.size(), shardHint);
        if (!data.empty()) {
            std::memcpy(buf.Data(), data.data(), data.size());
        }
        return buf;
    }

    PooledNetBuffer NetBufferPool::FrameWithHeader(uint8_t logicalChannel, uint8_t flags,
                                                   std::span<const uint8_t> payload, uint32_t shardHint)
    {
        PooledNetBuffer buf = Acquire(2u + payload.size(), shardHint);
        buf[0]              = logicalChannel;
        buf[1]              = flags;
        if (!payload.empty()) {
            std::memcpy(buf.Data() + 2u, payload.data(), payload.size());
        }
        return buf;
    }

    void NetBufferPool::Release(uint8_t shardIdx, uint8_t tier, std::vector<uint8_t> &&buf) noexcept
    {
        if (tier >= TIER_COUNT || shardIdx >= SHARD_COUNT) {
            return;
        }
        statInUse.fetch_sub(1u, std::memory_order_relaxed);
        PoolShard &shard = shards[shardIdx];
        bool       stored = false;
        {
            std::lock_guard<std::mutex> lock(shard.mutex);
            auto &list = shard.freeLists[tier];
            if (list.size() < maxPerTier) {
                buf.clear();
                list.push_back(std::move(buf));
                stored = true;
            }
        }
        if (stored) {
            statCached.fetch_add(1u, std::memory_order_relaxed);
        }
    }

    NetBufferPoolStats NetBufferPool::GetStats() const
    {
        NetBufferPoolStats out;
        out.hits                 = statHits.load(std::memory_order_relaxed);
        out.misses               = statMisses.load(std::memory_order_relaxed);
        out.oversizedAllocations = statOversized.load(std::memory_order_relaxed);
        out.inUse                = statInUse.load(std::memory_order_relaxed);
        out.cached               = statCached.load(std::memory_order_relaxed);
        return out;
    }

    void NetBufferPool::ClearCache()
    {
        for (auto &shard : shards) {
            std::lock_guard<std::mutex> lock(shard.mutex);
            for (auto &list : shard.freeLists) {
                list.clear();
            }
        }
        statCached.store(0u, std::memory_order_relaxed);
    }

} // namespace sky::net
