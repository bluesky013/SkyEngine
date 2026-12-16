//
// Created on 2026/10/30.
//

#include <recast/NavigationSubSystemConfig.h>

#include <framework/serialization/Any.h>
#include <framework/serialization/PropertyCommon.h>

#include <cmath>
#include <limits>
#include <string_view>

namespace sky::ai {
    bool NavigationSubSystemConfig::Validate(std::string &error) const
    {
        NaviAgentConfig    agent;
        NaviMeshResolution resolution;
        uint32_t           capacity = 0;
        return MakeSettings(agent, resolution, capacity, error);
    }

    bool NavigationSubSystemConfig::MakeSettings(NaviAgentConfig &agent, NaviMeshResolution &resolution, uint32_t &capacity, std::string &error) const
    {
        const int32_t tileVoxels = ComputeTileVoxels(tileSize, cellSize);
        if (!std::isfinite(cellSize) || cellSize <= 0.f || !std::isfinite(cellHeight) || cellHeight <= 0.f || !std::isfinite(tileSize) ||
            tileVoxels <= 0 || 12.f / cellSize > static_cast<float>(std::numeric_limits<int>::max() / 2) ||
            !std::isfinite(agentHeight) || agentHeight <= 0.f || !std::isfinite(agentRadius) || agentRadius < 0.f ||
            !std::isfinite(agentMaxSlope) || agentMaxSlope < 0.f || agentMaxSlope >= 90.f || !std::isfinite(agentMaxClimb) ||
            agentMaxClimb < 0.f || agentHeight / cellHeight > 65535.f || agentRadius / cellSize > 255.f ||
            agentMaxClimb / cellHeight > 65535.f || maxTiles <= 0 || maxTiles > (1 << 20)) {
            error = "Invalid navigation resolution, agent dimensions, slope or tile capacity";
            return false;
        }
        if (!std::isfinite(maxSimplificationError) || maxSimplificationError < 0.f || maxSimplificationError > 100.f) {
            error = "Invalid navigation maxSimplificationError";
            return false;
        }
        for (int axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(boundsMin.v[axis]) || !std::isfinite(boundsMax.v[axis]) || boundsMin.v[axis] >= boundsMax.v[axis]) {
                error = "Invalid navigation build bounds";
                return false;
            }
        }
        if (!std::isfinite(streamingLoadRadius) || !std::isfinite(streamingUnloadRadius) || streamingLoadRadius < 0.f ||
            streamingUnloadRadius < streamingLoadRadius) {
            error = "Invalid navigation streaming radii";
            return false;
        }
        if (loadBudgetPerTick == 0 || loadBudgetPerTick > 1024 || queryBudget == 0 || queryBudget > 1024) {
            error = "Invalid navigation load or query budget";
            return false;
        }
        agent      = {agentHeight, agentRadius, agentMaxSlope, agentMaxClimb};
        resolution = {cellSize, cellHeight, tileSize};
        capacity   = static_cast<uint32_t>(maxTiles);
        error.clear();
        return true;
    }

    void NavigationSubSystemConfig::Reflect(SerializationContext *context)
    {
        constexpr auto label     = static_cast<uint32_t>(CommonPropertyKey::LABEL);
        constexpr auto tooltip   = static_cast<uint32_t>(CommonPropertyKey::TOOLTIP);
        constexpr auto order     = static_cast<uint32_t>(CommonPropertyKey::ORDER);
        constexpr auto minKey    = static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN);
        constexpr auto maxKey    = static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX);
        constexpr auto stepKey   = static_cast<uint32_t>(CommonPropertyKey::RANGE_STEP);
        constexpr auto assetType = static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE);

        context->Register<NavigationSubSystemConfig>("NavigationSubSystemConfig")
            .Member<&NavigationSubSystemConfig::navMeshAsset>("navMeshAsset")
            .Property(assetType, Any(std::string("NaviMesh")))
            .Property(label, Any(std::string_view("NavMesh Asset")))
            .Property(tooltip, Any(std::string_view("Optional cooked NaviMesh asset loaded at runtime")))
            .Property(order, Any(0))
            .Member<&NavigationSubSystemConfig::streaming>("streaming")
            .Property(label, Any(std::string_view("Enable Tile Streaming")))
            .Property(tooltip, Any(std::string_view("Page tiled navmesh around the streaming focus instead of eager load")))
            .Property(order, Any(1))
            .Member<&NavigationSubSystemConfig::cellSize>("cellSize")
            .Property(label, Any(std::string_view("Cell Size (m)")))
            .Property(minKey, Any(0.05f))
            .Property(maxKey, Any(5.0f))
            .Property(stepKey, Any(0.05f))
            .Property(order, Any(2))
            .Member<&NavigationSubSystemConfig::cellHeight>("cellHeight")
            .Property(label, Any(std::string_view("Cell Height (m)")))
            .Property(minKey, Any(0.05f))
            .Property(maxKey, Any(5.0f))
            .Property(stepKey, Any(0.05f))
            .Property(order, Any(3))
            .Member<&NavigationSubSystemConfig::tileSize>("tileSize")
            .Property(label, Any(std::string_view("Tile Size (m)")))
            .Property(minKey, Any(1.0f))
            .Property(maxKey, Any(256.0f))
            .Property(stepKey, Any(1.0f))
            .Property(order, Any(4))
            .Member<&NavigationSubSystemConfig::agentHeight>("agentHeight")
            .Property(label, Any(std::string_view("Agent Height (m)")))
            .Property(minKey, Any(0.2f))
            .Property(maxKey, Any(10.0f))
            .Property(stepKey, Any(0.1f))
            .Property(order, Any(5))
            .Member<&NavigationSubSystemConfig::agentRadius>("agentRadius")
            .Property(label, Any(std::string_view("Agent Radius (m)")))
            .Property(minKey, Any(0.0f))
            .Property(maxKey, Any(5.0f))
            .Property(stepKey, Any(0.05f))
            .Property(order, Any(6))
            .Member<&NavigationSubSystemConfig::agentMaxSlope>("agentMaxSlope")
            .Property(label, Any(std::string_view("Agent Max Slope (deg)")))
            .Property(minKey, Any(0.0f))
            .Property(maxKey, Any(89.0f))
            .Property(stepKey, Any(1.0f))
            .Property(order, Any(7))
            .Member<&NavigationSubSystemConfig::agentMaxClimb>("agentMaxClimb")
            .Property(label, Any(std::string_view("Agent Max Climb (m)")))
            .Property(minKey, Any(0.0f))
            .Property(maxKey, Any(5.0f))
            .Property(stepKey, Any(0.05f))
            .Property(order, Any(8))
            .Member<&NavigationSubSystemConfig::maxTiles>("maxTiles")
            .Property(label, Any(std::string_view("Max Tiles")))
            .Property(minKey, Any(1))
            .Property(maxKey, Any(65536))
            .Property(stepKey, Any(16))
            .Property(order, Any(9))
            .Member<&NavigationSubSystemConfig::boundsMin>("boundsMin")
            .Property(label, Any(std::string_view("Build Bounds Min")))
            .Property(order, Any(10))
            .Member<&NavigationSubSystemConfig::boundsMax>("boundsMax")
            .Property(label, Any(std::string_view("Build Bounds Max")))
            .Property(order, Any(11))
            .Member<&NavigationSubSystemConfig::maxSimplificationError>("maxSimplificationError")
            .Property(label, Any(std::string_view("Max Simplification Error")))
            .Property(minKey, Any(0.0f))
            .Property(maxKey, Any(10.0f))
            .Property(stepKey, Any(0.1f))
            .Property(order, Any(12))
            .Member<&NavigationSubSystemConfig::streamingLoadRadius>("streamingLoadRadius")
            .Property(label, Any(std::string_view("Streaming Load Radius (m)")))
            .Property(minKey, Any(0.0f))
            .Property(maxKey, Any(4096.0f))
            .Property(stepKey, Any(4.0f))
            .Property(order, Any(13))
            .Member<&NavigationSubSystemConfig::streamingUnloadRadius>("streamingUnloadRadius")
            .Property(label, Any(std::string_view("Streaming Unload Radius (m)")))
            .Property(minKey, Any(0.0f))
            .Property(maxKey, Any(4096.0f))
            .Property(stepKey, Any(4.0f))
            .Property(order, Any(14))
            .Member<&NavigationSubSystemConfig::loadBudgetPerTick>("loadBudgetPerTick")
            .Property(label, Any(std::string_view("Streaming Tiles / Tick")))
            .Property(minKey, Any(1u))
            .Property(maxKey, Any(256u))
            .Property(stepKey, Any(1u))
            .Property(order, Any(15))
            .Member<&NavigationSubSystemConfig::queryBudget>("queryBudget")
            .Property(label, Any(std::string_view("Async Query Budget")))
            .Property(minKey, Any(1u))
            .Property(maxKey, Any(256u))
            .Property(stepKey, Any(1u))
            .Property(order, Any(16));
    }
} // namespace sky::ai
