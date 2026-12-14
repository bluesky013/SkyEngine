//
// Created on 2026/12/13.
//

#include <network/NetBufferPool.h>

#include <cstring>

namespace sky::net {

    void PooledNetBuffer::Reset() noexcept
    {
        if (pool != nullptr && tierIndex < NetBufferPool::TIER_COUNT) {
            pool->Release(tierIndex, std::move(storage));
        } else {
            storage.clear();
        }
        pool      = nullptr;
        tierIndex = UNPOOLED_TIER;
    }

    NetBufferPool::NetBufferPool(uint32_t maxCachedPerTier) : maxPerTier(maxCachedPerTier) {}

    PooledNetBuffer NetBufferPool::Acquire(size_t size)
    {
        uint8_t tier = PooledNetBuffer::UNPOOLED_TIER;
        for (size_t i = 0; i < TIER_COUNT; ++i) {
            if (size <= TIER_SIZES[i]) {
                tier = static_cast<uint8_t>(i);
                break;
            }
        }
        if (tier == PooledNetBuffer::UNPOOLED_TIER) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                ++stats.oversizedAllocations;
            }
            std::vector<uint8_t> buf(size);
            return PooledNetBuffer(nullptr, PooledNetBuffer::UNPOOLED_TIER, std::move(buf));
        }

        std::vector<uint8_t> buf;
        bool                 hit = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto &list = freeLists[tier];
            if (!list.empty()) {
                buf = std::move(list.back());
                list.pop_back();
                ++stats.hits;
                if (stats.cached > 0u) {
                    --stats.cached;
                }
                hit = true;
            } else {
                ++stats.misses;
            }
            ++stats.inUse;
        }
        if (!hit) {
            buf.reserve(TIER_SIZES[tier]);
        }
        buf.resize(size);
        return PooledNetBuffer(this, tier, std::move(buf));
    }

    PooledNetBuffer NetBufferPool::CopyFrom(std::span<const uint8_t> data)
    {
        PooledNetBuffer buf = Acquire(data.size());
        if (!data.empty()) {
            std::memcpy(buf.Data(), data.data(), data.size());
        }
        return buf;
    }

    PooledNetBuffer NetBufferPool::FrameWithHeader(uint8_t logicalChannel, uint8_t flags,
                                                   std::span<const uint8_t> payload)
    {
        PooledNetBuffer buf = Acquire(2u + payload.size());
        buf[0]              = logicalChannel;
        buf[1]              = flags;
        if (!payload.empty()) {
            std::memcpy(buf.Data() + 2u, payload.data(), payload.size());
        }
        return buf;
    }

    void NetBufferPool::Release(uint8_t tier, std::vector<uint8_t> &&buf) noexcept
    {
        if (tier >= TIER_COUNT) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex);
        if (stats.inUse > 0u) {
            --stats.inUse;
        }
        auto &list = freeLists[tier];
        if (list.size() < maxPerTier) {
            buf.clear();
            list.push_back(std::move(buf));
            ++stats.cached;
        }
    }

    NetBufferPoolStats NetBufferPool::GetStats() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return stats;
    }

    void NetBufferPool::ClearCache()
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (auto &list : freeLists) {
            list.clear();
        }
        stats.cached = 0u;
    }

} // namespace sky::net
