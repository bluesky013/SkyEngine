//
// Created by blues on 2024/9/1.
//

#pragma once

#include <core/shapes/AABB.h>
#include <core/template/ReferenceObject.h>
#include <navigation/NaviDebugGeometry.h>
#include <navigation/NaviQueryFilter.h>
#include <navigation/NaviQueryTypes.h>

#include <atomic>
#include <cstdint>
#include <vector>

namespace sky {
    class World;
} // namespace sky

namespace sky::ai {
    class INavigationSystem;
    struct NaviMeshData;
    struct NaviMeshBuildParams;
    struct NaviMeshTilePayload;
    struct NaviPath;

    struct NaviAgentConfig {
        float height   = NaviDefaults::AGENT_HEIGHT;
        float radius   = NaviDefaults::AGENT_RADIUS;
        float maxSlope = NaviDefaults::AGENT_MAX_SLOPE;
        float maxClimb = NaviDefaults::AGENT_MAX_CLIMB;
    };

    struct NaviMeshResolution {
        float cellSize   = NaviDefaults::CELL_SIZE;
        float cellHeight = NaviDefaults::CELL_HEIGHT;
        float tileSize   = NaviDefaults::TILE_SIZE;
    };

    struct NaviMeshTileCoord {
        int32_t x = 0;
        int32_t y = 0;
    };

    enum class NaviQueryResult : uint32_t { SUCCESS = 0, FAILED, END };

    class NaviMesh : public RefObject {
    public:
        NaviMesh()           = default;
        ~NaviMesh() override = default;

        const NaviAgentConfig &GetAgentConfig() const
        {
            return agentCfg;
        }
        const NaviMeshResolution &GetResolution() const
        {
            return resolution;
        }

        void SetAgentConfig(const NaviAgentConfig &cfg)
        {
            agentCfg = cfg;
        }
        void SetResolution(const NaviMeshResolution &res)
        {
            resolution = res;
        }

        void SetBounds(const AABB &bounds)
        {
            buildBounds = bounds;
        }
        const AABB &GetBounds() const
        {
            return buildBounds;
        }

        void SetMaxTiles(uint32_t value)
        {
            maxTiles = value;
        }
        uint32_t GetMaxTiles() const
        {
            return maxTiles;
        }
        void SetMaxSimplificationError(float value)
        {
            maxSimplificationError = value;
        }
        float GetMaxSimplificationError() const
        {
            return maxSimplificationError;
        }

        // Monotonic revision bumped whenever navmesh topology or obstacles change.
        uint64_t GetRevision() const
        {
            return revision.load(std::memory_order_acquire);
        }

        // Incremented whenever the underlying native mesh/tile-cache instance is rebuilt or reset.
        virtual uint64_t GetMeshGeneration() const
        {
            return 0;
        }

        // Backend owner identity token for safe concrete downcasting without RTTI.
        virtual const void *GetBackendOwner() const
        {
            return nullptr;
        }

        void AttachToWorld(World &world, INavigationSystem *system);
        void DetachFromWorld(World &world);

        virtual NaviQueryResult
        FindPath(const Vector3 &start, const Vector3 &end, const NaviQueryFilterPtr &filter, const NaviPathQueryParam &param) const;

        // Synchronous callers keep inputs/filter unchanged and own out exclusively for the call.
        virtual NaviQueryResult QueryPath(
            const Vector3 &start, const Vector3 &end, const NaviQueryFilterPtr &filter, const NaviPathQueryParam &param, NaviPath &out) const = 0;

        virtual NaviQueryResult
        FindNearestPoint(const Vector3 &point, const Vector3 &extents, const NaviQueryFilterPtr &filter, NaviPointHit &out) const;
        virtual NaviQueryResult
        Raycast(const Vector3 &start, const Vector3 &end, const Vector3 &extents, const NaviQueryFilterPtr &filter, NaviRaycastHit &out) const;
        virtual NaviQueryResult FindRandomPoint(const NaviQueryFilterPtr &filter, NaviPointHit &out) const;
        virtual NaviQueryResult FindRandomPointAroundCircle(
            const Vector3 &center, float maxRadius, const Vector3 &extents, const NaviQueryFilterPtr &filter, NaviPointHit &out) const;

        virtual NaviObstacleId AddCylinderObstacle(const Vector3 &position, float radius, float height);
        virtual NaviObstacleId AddBoxObstacle(const Vector3 &center, const Vector3 &halfExtents, float yRadians);
        virtual bool           RemoveObstacle(NaviObstacleId id);
        virtual bool           UpdateObstacles(uint32_t maxUpdates = 8);
        virtual uint32_t       GetObstacleCount() const;

        virtual void                                SetOffMeshLinks(const std::vector<NaviOffMeshLink> &links);
        virtual const std::vector<NaviOffMeshLink> &GetOffMeshLinks() const;

        virtual NaviMeshStats GetStats() const;

        virtual void BuildDebugGeometry(NaviDebugGeometry &out) const = 0;
        virtual void BuildDebugGeometry(NaviDebugGeometry &out, const NaviDebugDrawOptions &options) const;
        virtual void BuildCategorizedDebugGeometry(NaviCategorizedDebugGeometry &out, const NaviDebugDrawOptions &options) const;

        // Restores the mesh from a persisted asset payload (Tiled: per-tile blobs; Full: single blob).
        virtual bool LoadData(const NaviMeshData &data)                                                = 0;
        virtual void Clear() {}
        virtual bool ApplyBuild(const NaviMeshData &data, const std::vector<NaviMeshTileCoord> &tiles) = 0;
        virtual bool SaveFullData(std::vector<uint8_t> &out) const                                     = 0;

        // Adds a single persisted tile (streaming). Requires the mesh to be initialized with build params.
        virtual bool AddTile(const NaviMeshTilePayload &tile) = 0;

        // Ensures the coordinate is absent from mesh/cache; already absent succeeds on an initialized backend.
        virtual bool RemoveTile(const NaviMeshTileCoord &coord) = 0;

        // Initializes an empty mesh (nav mesh + tile cache) from build params so tiles can be streamed in.
        virtual bool PrepareStreaming(const NaviMeshBuildParams &params) = 0;

    protected:
        void BumpRevision()
        {
            revision.fetch_add(1, std::memory_order_acq_rel);
        }

        virtual void OnAttachToWorld(World &world)
        {
        }
        virtual void OnDetachFromWorld(World &world)
        {
        }

        INavigationSystem *navSystem = nullptr;

        uint32_t           maxTiles               = NaviDefaults::MAX_TILES;
        float              maxSimplificationError = NaviDefaults::MAX_SIMPLIFICATION_ERROR;
        NaviAgentConfig    agentCfg;
        NaviMeshResolution resolution;

        AABB                         buildBounds = {{-50.f, -50.f, -50.f}, {50.f, 50.f, 50.f}};
        std::vector<NaviOffMeshLink> offMeshLinks;
        std::atomic_uint64_t         revision{0};
    };

} // namespace sky::ai
