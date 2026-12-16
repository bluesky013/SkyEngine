//
// Created on 2026/09/21.
//

#pragma once

#include <navigation/NaviQueryTypes.h>

#include <cstdint>
#include <string>

namespace sky {
    class SerializationContext;
} // namespace sky

namespace sky::ai {

    // Authored `.navmesh` source: references a scene to cook and the params/export mode to use.
    struct NaviMeshSourceData {
        std::string scene;

        float agentHeight   = NaviDefaults::AGENT_HEIGHT;
        float agentRadius   = NaviDefaults::AGENT_RADIUS;
        float agentMaxSlope = NaviDefaults::AGENT_MAX_SLOPE;
        float agentMaxClimb = NaviDefaults::AGENT_MAX_CLIMB;

        float    cellSize               = NaviDefaults::CELL_SIZE;
        float    cellHeight             = NaviDefaults::CELL_HEIGHT;
        float    tileSize               = NaviDefaults::TILE_SIZE;
        float    maxSimplificationError = NaviDefaults::MAX_SIMPLIFICATION_ERROR;
        uint32_t maxTiles               = NaviDefaults::MAX_TILES;

        float boundsMinX = -50.f;
        float boundsMinY = -50.f;
        float boundsMinZ = -50.f;
        float boundsMaxX = 50.f;
        float boundsMaxY = 50.f;
        float boundsMaxZ = 50.f;

        uint32_t exportMode = 0; // 0 = Tiled, 1 = Full

        static void Reflect(SerializationContext *context);
    };

} // namespace sky::ai
