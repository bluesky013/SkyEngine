//
// Created on 2026/10/30.
//

#pragma once

#include <core/math/Vector3.h>
#include <core/shapes/AABB.h>
#include <core/util/Uuid.h>
#include <framework/serialization/SerializationContext.h>
#include <navigation/NaviMesh.h>

#include <cstdint>
#include <string>

namespace sky::ai {
    struct NavigationSubSystemConfig {
        Uuid     navMeshAsset;
        bool     streaming              = false;
        float    cellSize               = NaviDefaults::CELL_SIZE;
        float    cellHeight             = NaviDefaults::CELL_HEIGHT;
        float    tileSize               = NaviDefaults::TILE_SIZE;
        float    agentHeight            = NaviDefaults::AGENT_HEIGHT;
        float    agentRadius            = NaviDefaults::AGENT_RADIUS;
        float    agentMaxSlope          = NaviDefaults::AGENT_MAX_SLOPE;
        float    agentMaxClimb          = NaviDefaults::AGENT_MAX_CLIMB;
        int      maxTiles               = static_cast<int>(NaviDefaults::MAX_TILES);
        Vector3  boundsMin              = {-50.f, -50.f, -50.f};
        Vector3  boundsMax              = {50.f, 50.f, 50.f};
        float    maxSimplificationError = NaviDefaults::MAX_SIMPLIFICATION_ERROR;
        float    streamingLoadRadius    = NaviDefaults::STREAMING_LOAD_RADIUS;
        float    streamingUnloadRadius  = NaviDefaults::STREAMING_UNLOAD_RADIUS;
        uint32_t loadBudgetPerTick      = NaviDefaults::STREAMING_LOAD_BUDGET;
        uint32_t queryBudget            = NaviDefaults::QUERY_BUDGET;

        bool        MakeSettings(NaviAgentConfig &agent, NaviMeshResolution &resolution, uint32_t &capacity, std::string &error) const;
        bool        Validate(std::string &error) const;
        AABB        GetBuildBounds() const { return {boundsMin, boundsMax}; }
        static void Reflect(SerializationContext *context);
    };
} // namespace sky::ai
