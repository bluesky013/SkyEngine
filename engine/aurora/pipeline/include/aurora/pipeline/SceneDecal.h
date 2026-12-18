//
// Created on 2026/12/15.
//

#pragma once

#include <aurora/renderer/RenderCommands.h>
#include <core/math/Matrix4.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <cstdint>
#include <span>

namespace sky::aurora {

    enum class SceneDecalPattern : uint32_t {
        SOLID = 0,
        ROAD_STRIPE = 1,
        RADIAL_STAIN = 2,
        END
    };

    // Oriented box decal in world space; maps unit cube [-0.5, 0.5]^3 via `world`.
    struct SceneDecalDesc {
        Matrix4           world     = RenderIdentityMatrix();
        Vector4           baseColor{1.f, 1.f, 1.f, 1.f};
        // x = roughness, y = metallic, z = emissive strength, w = opacity
        Vector4           surface{0.5f, 0.f, 0.f, 1.f};
        uint32_t          sortOrder = 0;
        SceneDecalPattern pattern   = SceneDecalPattern::SOLID;
    };

    // Computes inverse transform (world -> local [-0.5, 0.5]^3). Returns false if singular/non-finite.
    bool ComputeDecalWorldToLocal(const Matrix4 &world, Matrix4 &outWorldToDecal) noexcept;

    // CPU reference evaluation matching Decal.slang; returns false if worldPos lies outside decal box or has zero alpha.
    bool EvaluateSceneDecalCpu(const SceneDecalDesc &decal, const Vector3 &worldPos, Vector4 &outColor) noexcept;

    // Owned per-output decal extension input; empty lists add no decal pass.
    FrameExtensionPayload SceneDecalInput(Name feature, ViewportId output, std::span<const SceneDecalDesc> decals);

} // namespace sky::aurora
