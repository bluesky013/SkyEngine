//
// UE-aligned Whole-Scene Directional Cascaded Shadow Maps (CSM) projection & per-cascade caster culling.
//

#pragma once

#include <aurora/rdg/FrozenFrameGraph.h>
#include <aurora/renderer/PreparedFrameTypes.h>
#include <core/math/Matrix4.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <core/shapes/AABB.h>

#include <array>
#include <cstdint>
#include <variant>

namespace sky::aurora {

    struct DirectionalShadowConfig {
        float    maxDistance        = 600.f;
        uint32_t cascadeCount       = 4;
        uint32_t resolution         = 2048;
        float    splitLambda        = 0.75f;
        float    transitionFraction = 0.10f;
        float    fadeFraction       = 0.15f;
        float    depthBiasTexels    = 0.5f;
        float    slopeBiasScale     = 1.5f;
        float    normalBiasTexels   = 1.5f;
    };

    struct ShadowCascadeBounds {
        Matrix4 projection = RenderIdentityMatrix();
        float   splitNear  = 0.1f;
        float   splitFar   = 25.f;
        float   minX       = -1.f;
        float   maxX       = 1.f;
        float   minY       = -1.f;
        float   maxY       = 1.f;
        float   minZ       = -1.f;
        float   maxZ       = 1.f;
        float   texelSize  = 0.05f;
        float   depthRange = 2.f;
        bool    hasCasters = false;
    };

    struct ShadowCascadePlan {
        static constexpr uint32_t MAX_CASCADES = 4;

        std::array<ShadowCascadeBounds, MAX_CASCADES> cascades{};
        Vector4                                       splits{25.f, 80.f, 250.f, 600.f};
        Vector4                                       texelSizes{0.05f, 0.15f, 0.4f, 1.0f};
        Vector4                                       depthRanges{50.f, 100.f, 200.f, 400.f};
        Vector3                                       cameraForward{0.f, 0.f, -1.f};
        Vector3                                       lightRight{1.f, 0.f, 0.f};
        Vector3                                       lightUp{0.f, 1.f, 0.f};
        Vector3                                       lightForward{0.f, -1.f, 0.f};
        float                                         maxShadowDistance  = 600.f;
        uint32_t                                      cascadeCount       = 4;
        uint32_t                                      resolution         = 2048;
        float                                         transitionFraction = 0.10f;
        float                                         fadeFraction       = 0.15f;
        float                                         depthBiasTexels    = 0.5f;
        float                                         slopeBiasScale     = 1.5f;
        float                                         normalBiasTexels   = 1.5f;
    };

    DirectionalShadowConfig SanitizeDirectionalShadowConfig(const RenderLightDesc &light) noexcept;

    std::variant<FrameError, ShadowCascadePlan>
    BuildDirectionalShadowCascades(const PreparedViewData &view, const RenderLightDesc &light);

    // Light-space SAT test: true iff caster overlaps cascade XY ortho prism and is not strictly downstream of cascade receivers.
    bool CasterIntersectsShadowCascade(const ShadowCascadePlan &plan, uint32_t cascadeIndex, const AABB &worldBounds) noexcept;

} // namespace sky::aurora
