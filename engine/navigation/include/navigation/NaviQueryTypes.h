//
// Created on 2026/12/13.
//

#pragma once

#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <core/shapes/AABB.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sky::ai {

    struct NaviDefaults {
        static constexpr float    CELL_SIZE                = 0.25f;
        static constexpr float    CELL_HEIGHT              = 0.25f;
        static constexpr float    TILE_SIZE                = 10.f;
        static constexpr float    AGENT_HEIGHT             = 2.0f;
        static constexpr float    AGENT_RADIUS             = 0.5f;
        static constexpr float    AGENT_MAX_SLOPE          = 45.f;
        static constexpr float    AGENT_MAX_CLIMB          = 0.4f;
        static constexpr uint32_t MAX_TILES                = 256;
        static constexpr float    MAX_SIMPLIFICATION_ERROR = 1.3f;
        static constexpr float    STREAMING_LOAD_RADIUS    = 64.f;
        static constexpr float    STREAMING_UNLOAD_RADIUS  = 96.f;
        static constexpr uint32_t STREAMING_LOAD_BUDGET    = 4;
        static constexpr uint32_t QUERY_BUDGET             = 4;
        static constexpr uint32_t MAX_QUERY_POINTS         = 256;
    };

    // Continuous navigation surface area categories; END is an exclusive upper bound.
    // Ground == 0 preserves Detour's default area-0 filter cost compatibility.
    enum class NaviAreaType : uint8_t {
        Ground  = 0,
        Water   = 1,
        Road    = 2,
        Door    = 3,
        Grass   = 4,
        Jump    = 5,
        Blocked = 6,
        END
    };

    // Bitmask flags assigned to polygons and matched by NaviQueryFilter.
    enum NaviPolyFlags : uint16_t {
        NAVI_FLAG_NONE     = 0x0000,
        NAVI_FLAG_WALK     = 0x0001,
        NAVI_FLAG_SWIM     = 0x0002,
        NAVI_FLAG_DOOR     = 0x0004,
        NAVI_FLAG_JUMP     = 0x0008,
        NAVI_FLAG_DISABLED = 0x0010,
        NAVI_FLAG_ALL      = 0xFFFF
    };

    enum class NaviObstacleShape : uint8_t {
        Cylinder = 0,
        Box      = 1,
        END
    };

    using NaviObstacleId                                 = uint32_t;
    inline constexpr NaviObstacleId INVALID_NAVI_OBSTACLE = 0;

    using NaviModifierId                                 = uint64_t;
    inline constexpr NaviModifierId INVALID_NAVI_MODIFIER = 0;

    using NaviOffMeshLinkId                                    = uint64_t;
    inline constexpr NaviOffMeshLinkId INVALID_NAVI_OFFMESH_LINK = 0;

    struct NaviPathQueryParam {
        Vector3  searchExtents    = {5.f, 5.f, 5.f};
        bool     allowPartialPath = false;
        uint32_t maxPoints        = NaviDefaults::MAX_QUERY_POINTS;
    };

    struct NaviPointHit {
        Vector3  point;
        uint64_t polyRef = 0;
        bool     valid   = false;
    };

    struct NaviRaycastHit {
        float   t = 0.f;
        Vector3 hitPoint;
        Vector3 hitNormal;
        bool    hit = false;
    };

    struct NaviModifierVolume {
        AABB         bounds;
        NaviAreaType area = NaviAreaType::Blocked;
    };

    struct NaviOffMeshLink {
        Vector3      start;
        Vector3      end;
        float        radius        = 0.5f;
        bool         bidirectional = true;
        NaviAreaType area          = NaviAreaType::Jump;
        uint16_t     flags         = NAVI_FLAG_JUMP;
        uint32_t     userId        = 0;
    };

    struct NaviDebugDrawOptions {
        bool showNavMesh      = true;
        bool showObstacles    = true;
        bool showOffMeshLinks = true;
        bool showCrowdAgents  = true;
    };

    struct NaviMeshStats {
        uint32_t tileCount        = 0;
        uint32_t polyCount        = 0;
        uint32_t obstacleCount    = 0;
        uint32_t offMeshLinkCount = 0;
        uint32_t crowdAgentCount  = 0;
        uint64_t revision         = 0;
    };

    inline bool IsValidNaviArea(NaviAreaType area)
    {
        return static_cast<uint8_t>(area) < static_cast<uint8_t>(NaviAreaType::END);
    }

    inline uint16_t DefaultPolyFlagsForArea(NaviAreaType area)
    {
        switch (area) {
        case NaviAreaType::Ground:
        case NaviAreaType::Road:
        case NaviAreaType::Grass:
            return NAVI_FLAG_WALK;
        case NaviAreaType::Water:
            return NAVI_FLAG_SWIM;
        case NaviAreaType::Door:
            return static_cast<uint16_t>(NAVI_FLAG_WALK | NAVI_FLAG_DOOR);
        case NaviAreaType::Jump:
            return NAVI_FLAG_JUMP;
        case NaviAreaType::Blocked:
        case NaviAreaType::END:
        default:
            return NAVI_FLAG_DISABLED;
        }
    }

    inline Vector4 AreaDebugColor(uint8_t area)
    {
        switch (static_cast<NaviAreaType>(area)) {
        case NaviAreaType::Ground:
            return {0.10f, 0.85f, 0.25f, 0.60f};
        case NaviAreaType::Water:
            return {0.12f, 0.55f, 0.95f, 0.65f};
        case NaviAreaType::Road:
            return {0.85f, 0.78f, 0.25f, 0.65f};
        case NaviAreaType::Door:
            return {0.90f, 0.50f, 0.15f, 0.65f};
        case NaviAreaType::Grass:
            return {0.25f, 0.75f, 0.35f, 0.60f};
        case NaviAreaType::Jump:
            return {0.15f, 0.85f, 0.95f, 0.75f};
        default:
            return {0.55f, 0.55f, 0.60f, 0.55f};
        }
    }

    // Rounds float32 tileSize / cellSize so exact voxel widths avoid float truncation (e.g. 9.9f / 0.3f -> 33).
    inline int32_t ComputeTileVoxels(float tileSize, float cellSize)
    {
        if (!std::isfinite(tileSize) || !std::isfinite(cellSize) || cellSize <= 0.f || tileSize < cellSize) {
            return 0;
        }
        const double ratio = static_cast<double>(tileSize) / static_cast<double>(cellSize);
        if (!std::isfinite(ratio) || ratio < 1.0 || ratio > 255.5) {
            return 0;
        }
        const auto rounded = static_cast<int32_t>(std::llround(ratio));
        return std::clamp<int32_t>(rounded, 1, 255);
    }

} // namespace sky::ai
