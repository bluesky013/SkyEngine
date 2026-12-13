//
// Created on 2026/11/28.
//

#pragma once

#include <atomic>
#include <aurora/renderer/ISceneGeometryResolver.h>
#include <map>
#include <mutex>
#include <tuple>

namespace sky::aurora {
    struct FrozenResourceCatalog;

    // Coordinator mutations are isolated from immutable per-frame resolver snapshots.
    class SceneGeometryCache final : public ISceneGeometryResolver {
    public:
        void                                          Store(std::shared_ptr<const RenderResourcePayload>, uint64_t maxBytes);
        bool                                          NeedsRetry(const RenderResourceKey &) const;
        uint32_t                                      DecodedMeshCount() const;
        void                                          Erase(const RenderResourceKey &);
        void                                          Clear();
        std::shared_ptr<const ISceneGeometryResolver> Freeze(const FrozenResourceCatalog &) const;
        SceneGeometryResult                           Resolve(std::span<const PreparedDrawPacket>) const override;

    private:
        using Key      = std::tuple<Uuid, uint64_t, uint64_t, uint64_t>;
        using Geometry = std::variant<RendererError, std::shared_ptr<const TriangleMesh>>;
        struct Budget {
            std::mutex mutex;
            uint64_t   bytes = 0;
        };
        struct Entry {
            ~Entry();
            std::shared_ptr<const RenderResourcePayload> source;
            std::shared_ptr<Budget>                      budget;
            uint64_t                                     reserved = 0;
            mutable std::mutex                           mutex;
            mutable std::optional<Geometry>              geometry;
            mutable std::atomic<uint32_t>                decodes{0};
        };
        static Key                            ResourceKey(const RenderResourceKey &key);
        std::map<Key, std::shared_ptr<Entry>> entries;
        std::shared_ptr<Budget>               budget = std::make_shared<Budget>();
    };
} // namespace sky::aurora
