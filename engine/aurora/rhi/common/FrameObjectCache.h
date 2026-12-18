#pragma once

#include <aurora/rdg/FrozenFrameGraph.h>
#include <aurora/rhi/PipelineState.h>

#include <cstdint>
#include <functional>
#include <string_view>
#include <list>
#include <mutex>
#include <tuple>
#include <unordered_map>

namespace sky::aurora {
    namespace detail {
        inline uint64_t MixHash64(uint64_t seed, uint64_t value) noexcept
        {
            uint64_t z = value + 0x9e3779b97f4a7c15ull;
            z          = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
            z          = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
            z ^= (z >> 31);
            return seed ^ (z + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2));
        }
    } // namespace detail

    template <class Key, class Value, class Hash = std::hash<Key>>
    class FrameObjectCache final {
    public:
        struct Stats {
            uint64_t hits      = 0;
            uint64_t misses    = 0;
            uint64_t evictions = 0;
            size_t   entries   = 0;
        };
        explicit FrameObjectCache(size_t capacity = 2048) : capacity(capacity)
        {
        }
        template <class Factory>
        std::variant<FrameError, Value> Acquire(Key key, Factory &&factory)
        {
            {
                std::lock_guard lock(mutex);
                if (const auto found = index.find(&key); found != index.end()) {
                    entries.splice(entries.begin(), entries, found->second);
                    ++hits;
                    return entries.front().value;
                }
            }
            // Compile outside the map lock so slow native PSO/render-pass builds never stall unrelated lookups.
            auto result = factory();
            if (auto *value = std::get_if<Value>(&result); value && capacity) {
                std::optional<Value> evicted;
                {
                    std::lock_guard lock(mutex);
                    if (const auto found = index.find(&key); found != index.end()) {
                        entries.splice(entries.begin(), entries, found->second);
                        ++hits;
                        return entries.front().value;
                    }
                    ++misses;
                    entries.push_front({std::move(key), *value});
                    index.emplace(&entries.front().key, entries.begin());
                    if (entries.size() > capacity) {
                        index.erase(&entries.back().key);
                        evicted.emplace(std::move(entries.back().value));
                        entries.pop_back();
                        ++evictions;
                    }
                }
                evicted.reset();
            }
            return result;
        }
        void Clear()
        {
            EntryList removed;
            {
                std::lock_guard lock(mutex);
                index.clear();
                removed.swap(entries);
            }
            removed.clear();
        }
        void Reset()
        {
            EntryList removed;
            {
                std::lock_guard lock(mutex);
                index.clear();
                removed.swap(entries);
                hits      = 0;
                misses    = 0;
                evictions = 0;
            }
            removed.clear();
        }
        Stats GetStats() const noexcept
        {
            std::lock_guard lock(mutex);
            return {hits, misses, evictions, entries.size()};
        }

    private:
        struct Entry {
            Key   key;
            Value value;
        };
        struct KeyPtrHash {
            size_t operator()(const Key *key) const noexcept
            {
                return Hash{}(*key);
            }
        };
        struct KeyPtrEqual {
            bool operator()(const Key *a, const Key *b) const noexcept
            {
                return *a == *b;
            }
        };
        using EntryList = std::list<Entry>;
        const size_t                                                                 capacity;
        mutable std::mutex                                                           mutex;
        EntryList                                                                    entries;
        std::unordered_map<const Key *, typename EntryList::iterator, KeyPtrHash, KeyPtrEqual> index;
        uint64_t                                                                     hits      = 0;
        uint64_t                                                                     misses    = 0;
        uint64_t                                                                     evictions = 0;
    };

    struct FramePipelineKey {
        FramePipelineKey(const RasterDraw &source, const AttachmentFormat &format, uint64_t epoch, uint64_t scope = 0, uint32_t subpass = 0)
            : format(format), epoch(epoch), scope(scope), subpass(subpass)
        {
            draw.shader     = source.shader;
            draw.depth      = source.depth;
            draw.cullMode   = source.cullMode;
            draw.attributes = source.attributes;
            for (const auto &stream : source.vertices)
                draw.vertices.push_back({{}, stream.stride, stream.rate});
            uint64_t h = 0xcbf29ce484222325ull;
            h          = detail::MixHash64(h, epoch);
            h          = detail::MixHash64(h, scope);
            h          = detail::MixHash64(h, subpass);
            h          = detail::MixHash64(h, reinterpret_cast<uintptr_t>(draw.shader.Get()));
            const uint32_t clampedColors = std::min<uint32_t>(format.numColors, MAX_COLOR_ATTACHMENTS);
            draw.blendStates.reserve(clampedColors);
            for (uint32_t i = 0; i < clampedColors; ++i)
                draw.blendStates.push_back(ResolveDrawBlendState(source, i));
            draw.blend = clampedColors ? draw.blendStates[0] : BlendState{};
            h          = detail::MixHash64(h, clampedColors);
            h          = detail::MixHash64(h, static_cast<uint64_t>(format.depthStencil));
            h          = detail::MixHash64(h, static_cast<uint64_t>(format.sampleCount));
            h          = detail::MixHash64(h, format.viewMask);
            for (uint32_t i = 0; i < clampedColors; ++i) {
                h               = detail::MixHash64(h, static_cast<uint64_t>(format.colors[i]));
                const auto &b   = draw.blendStates[i];
                h               = detail::MixHash64(h, (uint64_t(b.blendEn) << 0) | (uint64_t(b.srcColor) << 1) |
                                                           (uint64_t(b.dstColor) << 9) | (uint64_t(b.colorBlendOp) << 17) |
                                                           (uint64_t(b.srcAlpha) << 25) | (uint64_t(b.dstAlpha) << 33) |
                                                           (uint64_t(b.alphaBlendOp) << 41) | (uint64_t(b.writeMask) << 49));
            }
            h = detail::MixHash64(h, (uint64_t(draw.depth.test) << 0) | (uint64_t(draw.depth.write) << 1) |
                                         (uint64_t(draw.depth.compare) << 2) | (uint64_t(draw.cullMode.value) << 16));
            h = detail::MixHash64(h, draw.vertices.size());
            for (const auto &stream : draw.vertices)
                h = detail::MixHash64(h, (uint64_t(stream.stride) << 8) | static_cast<uint64_t>(stream.rate));
            h = detail::MixHash64(h, draw.attributes.size());
            for (const auto &attr : draw.attributes) {
                h = detail::MixHash64(h, (uint64_t(attr.location) << 48) | (uint64_t(attr.binding) << 32) |
                                             (uint64_t(attr.offset) << 8) | static_cast<uint64_t>(attr.format));
                h = detail::MixHash64(h, (uint64_t(attr.semanticIndex) << 32) ^ std::hash<std::string_view>{}(attr.semantic));
            }
            hash = h;
        }
        bool operator==(const FramePipelineKey &other) const
        {
            if (hash != other.hash)
                return false;
            if (std::tie(epoch, scope, subpass, format.numColors, format.depthStencil, format.sampleCount, format.viewMask) !=
                std::tie(other.epoch, other.scope, other.subpass, other.format.numColors, other.format.depthStencil, other.format.sampleCount,
                         other.format.viewMask))
                return false;
            const uint32_t clampedColors = std::min<uint32_t>(format.numColors, MAX_COLOR_ATTACHMENTS);
            for (uint32_t i = 0; i < clampedColors; ++i)
                if (format.colors[i] != other.format.colors[i])
                    return false;
            return !RasterPipelineLess(draw, other.draw) && !RasterPipelineLess(other.draw, draw);
        }
        // Only immutable pipeline inputs are retained; graph ranges and per-frame descriptors never enter the cache.
        RasterDraw       draw;
        AttachmentFormat format;
        uint64_t         epoch, scope;
        uint32_t         subpass;
        uint64_t         hash = 0;
    };
    struct FramePipelineKeyHash {
        size_t operator()(const FramePipelineKey &key) const noexcept
        {
            return static_cast<size_t>(key.hash);
        }
    };
    using FramePipelineCache = FrameObjectCache<FramePipelineKey, CounterPtr<GraphicsPipeline>, FramePipelineKeyHash>;

    struct FrameComputePipelineKey {
        ShaderPtr shader;
        uint64_t  epoch = 0;

        bool operator==(const FrameComputePipelineKey &other) const
        {
            return shader.Get() == other.shader.Get() && epoch == other.epoch;
        }
    };
    struct FrameComputePipelineKeyHash {
        size_t operator()(const FrameComputePipelineKey &key) const noexcept
        {
            return static_cast<size_t>(detail::MixHash64(key.epoch, reinterpret_cast<uintptr_t>(key.shader.Get())));
        }
    };
    using FrameComputePipelineCache = FrameObjectCache<FrameComputePipelineKey, CounterPtr<ComputePipeline>, FrameComputePipelineKeyHash>;
} // namespace sky::aurora
