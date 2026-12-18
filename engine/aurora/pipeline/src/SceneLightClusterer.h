//
// Created on 2026/12/15.
//

#pragma once

#include "SceneLightingPass.h"
#include <aurora/renderer/PreparedFrameTypes.h>
#include <core/math/Vector4.h>
#include <cstdint>
#include <vector>

namespace sky::aurora {
    struct ClusteredLightGridConfig {
        uint32_t gridX = 16;
        uint32_t gridY = 8;
        uint32_t gridZ = 24;
        float    zNear = 0.25f;
        float    zFar  = 2000.f;
    };

    struct ClusteredLightBuffers {
        // 4 float4s per light: [position+range, direction+kind, color+intensity, cone+physicalScale].
        std::vector<Vector4> lights;
        // First (gridX * gridY * gridZ) entries are (offset, count, 0, 0); followed by packed light index quads.
        std::vector<Vector4> clusters;
        uint32_t             directionalCount = 0;
        uint32_t             totalLights      = 0;
        uint32_t             shadowLightIndex = 0; // 1-based index into lights buffer, 0 = none
        RenderLightDesc      shadowLight{};
    };

    // Packs arbitrary scene lights into a clustered forward grid (directional lights first, punctual lights binned by 3D frustum cluster).
    bool BuildLightClusters(const PreparedViewData       &view,
                            const ClusteredLightGridConfig &config,
                            ClusteredLightBuffers        &out,
                            shared::SceneLightingParams  &params,
                            std::string                  &error);
} // namespace sky::aurora
