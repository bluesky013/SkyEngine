//
// Created by blues on 2024/9/1.
//

#pragma once

#include <core/math/Vector3.h>
#include <navigation/NaviMesh.h>
#include <recast/RecastConstants.h>
#include <recast/RecastDebugDraw.h>
#include <recast/RecastLz4Compressor.h>
#include <recast/RecastTileCacheMeshProcessor.h>

#include <DetourTileCacheBuilder.h>

#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

class dtNavMesh;
class dtNavMeshQuery;
class dtTileCache;

namespace sky {
    class World;
} // namespace sky

namespace sky::ai {

    struct RecastNaviMapConfig {
        uint32_t maxTiles = RECAST_MAX_BUILD_TILES;
        uint32_t maxPolys = 16384;
    };

    struct RecastTile {
        int32_t x;
        int32_t y;
    };

    struct RecastNavData : RefObject {
        RecastNavData() = default;
        ~RecastNavData() override;

        uint8_t *data = nullptr;
        uint32_t size = 0;
    };
    using RecastNavDataPtr = CounterPtr<RecastNavData>;

    struct RecastMeshTileData {
        RecastNavDataPtr navData;
    };

    class RecastNaviMesh : public NaviMesh {
    public:
        RecastNaviMesh();
        ~RecastNaviMesh() override;

        static const void *BackendOwnerTag();
        const void        *GetBackendOwner() const override
        {
            return BackendOwnerTag();
        }

        bool BuildNavMesh(const RecastNaviMapConfig &config);
        bool BuildNavQuery();

        // Borrowed native access requires external exclusion of queries and mesh mutation.
        dtNavMesh *GetNavMesh() const
        {
            return navMesh;
        }
        std::shared_mutex &GetQueryMutex() const
        {
            return queryMutex;
        }
        uint64_t GetMeshGeneration() const override
        {
            return meshGeneration;
        }

        bool Serialize(std::vector<uint8_t> &out) const;
        bool Deserialize(const std::vector<uint8_t> &in);
        bool ApplyBuild(const NaviMeshData &data, const std::vector<NaviMeshTileCoord> &rebuiltTiles) override;
        bool SaveFullData(std::vector<uint8_t> &out) const override
        {
            return Serialize(out);
        }

        NaviQueryResult QueryPath(const Vector3            &start,
                                  const Vector3            &end,
                                  const NaviQueryFilterPtr &filter,
                                  const NaviPathQueryParam &param,
                                  NaviPath                 &out) const override;
        NaviQueryResult FindNearestPoint(
            const Vector3 &point, const Vector3 &extents, const NaviQueryFilterPtr &filter, NaviPointHit &out) const override;
        NaviQueryResult Raycast(
            const Vector3 &start, const Vector3 &end, const Vector3 &extents, const NaviQueryFilterPtr &filter, NaviRaycastHit &out) const override;
        NaviQueryResult FindRandomPoint(const NaviQueryFilterPtr &filter, NaviPointHit &out) const override;
        NaviQueryResult FindRandomPointAroundCircle(
            const Vector3 &center, float maxRadius, const Vector3 &extents, const NaviQueryFilterPtr &filter, NaviPointHit &out) const override;

        NaviObstacleId AddCylinderObstacle(const Vector3 &position, float radius, float height) override;
        NaviObstacleId AddBoxObstacle(const Vector3 &center, const Vector3 &halfExtents, float yRadians) override;
        bool           RemoveObstacle(NaviObstacleId id) override;
        bool           UpdateObstacles(uint32_t maxUpdates = 8) override;
        uint32_t       GetObstacleCount() const override;

        void SetOffMeshLinks(const std::vector<NaviOffMeshLink> &links) override;

        NaviMeshStats GetStats() const override;
        void          BuildDebugGeometry(NaviDebugGeometry &out) const override;
        void          BuildCategorizedDebugGeometry(NaviCategorizedDebugGeometry &out, const NaviDebugDrawOptions &options) const override;

        bool LoadData(const NaviMeshData &data) override;
        void Clear() override;
        bool AddTile(const NaviMeshTilePayload &tile) override;
        bool RemoveTile(const NaviMeshTileCoord &coord) override;
        bool PrepareStreaming(const NaviMeshBuildParams &params) override;

    private:
        struct QueryDeleter {
            void operator()(dtNavMeshQuery *q) const;
        };
        using PooledQueryPtr = std::unique_ptr<dtNavMeshQuery, QueryDeleter>;

        class ScopedQuery {
        public:
            ScopedQuery(const RecastNaviMesh &owner);
            ~ScopedQuery();
            dtNavMeshQuery *Get() const { return query.get(); }

        private:
            const RecastNaviMesh &owner;
            PooledQueryPtr        query;
        };

        void           ResetNavMesh();
        PooledQueryPtr AcquireQueryUnlocked() const;
        void           ReleaseQueryUnlocked(PooledQueryPtr query) const;
        bool           BuildNavMeshUnlocked(const RecastNaviMapConfig &config);
        bool           BuildNavQueryUnlocked();
        bool           PrepareStreamingUnlocked(const NaviMeshBuildParams &params);
        bool           AddTileUnlocked(const NaviMeshTilePayload &tile);
        bool           RemoveTileUnlocked(const NaviMeshTileCoord &coord);
        bool           SerializeUnlocked(std::vector<uint8_t> &out) const;
        bool           DeserializeUnlocked(const std::vector<uint8_t> &in);
        bool           InitTileCache(const NaviMeshBuildParams &params);

        dtNavMesh   *navMesh        = nullptr;
        dtTileCache *tileCache      = nullptr;
        uint64_t     meshGeneration = 0;

        // Per-instance state: worlds must not share allocator / mesh processor state.
        NaviCompressor               compressor;
        dtTileCacheAlloc             tileCacheAlloc;
        RecastTileCacheMeshProcessor meshProcessor;

        std::unordered_map<NaviObstacleId, RecastDebugObstacle> activeObstacles;
        bool                                                    obstaclesPending = false;

        // Readers own separate search contexts; native tile/link mutation excludes every reader.
        mutable std::shared_mutex           queryMutex;
        mutable std::mutex                  queryPoolMutex;
        mutable std::vector<PooledQueryPtr> queryPool;
    };
} // namespace sky::ai
