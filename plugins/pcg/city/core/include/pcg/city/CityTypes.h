//
// Created on 2026/12/02.
//

#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace sky::pcg::city {
    using Rect  = std::array<double, 4>;
    using Point = std::array<double, 2>;

    struct MaterialSlots {
        std::string grass, asphalt, curb, paving, roof, water;
    };

    struct StreamingConfig {
        bool   enabled             = false;
        double cellSize            = 256.0;
        double loadRadius          = 512.0;
        double unloadRadius        = 640.0;
        bool   useInstancing       = true;
        bool   generateHlod        = true;
        double hlodClusterSize     = 512.0;
        double hlodLoadRadius      = 2500.0;
        double hlodUnloadRadius    = 3000.0;
        double hlodTargetRatio     = 0.15;
        bool   generateL2Skyline   = false;
        double l2ClusterSize       = 1024.0;
        double l2LoadRadius        = 6000.0;
        double l2UnloadRadius      = 7000.0;
        double l2MinBuildingHeight = 24.0;
        bool   emitLayeredWorld    = false;
    };

    struct CityInputs {
        MaterialSlots   materials;
        // 0 means unlimited for any caller-specified budget field.
        uint64_t        max_triangles        = 0;
        uint64_t        max_glb_bytes        = 0;
        uint64_t        max_placements       = 0;
        uint64_t        max_collision_pieces = 0;
        uint64_t        max_actors           = 0;
        StreamingConfig streaming;
    };

    struct CityPrimitive {
        // X/Y/Z position, normal, UV.
        std::vector<std::array<double, 8>>                          vertices;
        std::map<std::string, std::vector<std::array<uint32_t, 2>>> entities;
    };

    using CellKey  = std::array<int32_t, 2>;
    using CityCell = std::map<std::string, CityPrimitive>;

    struct CityGeometryResult {
        std::map<CellKey, CityCell>              cells;
        std::map<CellKey, std::array<double, 3>> cellOrigins;
        double                                   cellSize  = 0.0;
        uint64_t                                 triangles = 0;
    };
} // namespace sky::pcg::city
