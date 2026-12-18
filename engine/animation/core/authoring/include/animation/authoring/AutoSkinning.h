#pragma once

#include <animation/core/AnimationStatus.h>
#include <animation/core/AnimationTypes.h>
#include <core/math/Matrix4.h>
#include <core/math/Vector3.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sky {
    class Skeleton;
    class ThreadPool;
}

namespace sky::animation {

    enum class SkinSolverMode : uint8_t {
        RigidPart = 0,
        BoneCapsule,
        GeodesicVoxel,
        END
    };

    constexpr bool IsValidSkinSolverMode(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(SkinSolverMode::END);
    }

    const char *SkinSolverModeToString(SkinSolverMode mode) noexcept;
    bool        ParseSkinSolverMode(std::string_view text, SkinSolverMode &out) noexcept;

    struct SkinBoneEnvelope {
        std::string boneName;
        float       radius   = 0.12f;
        float       falloff  = 2.0f;
        // Optional explicit tip offset in bone-local space; if zero, inferred from child bones.
        Vector3     tipOffset = VEC3_ZERO;
    };

    struct SkinPartBinding {
        std::string partName;
        std::string boneName;
    };

    enum class SkinOverrideKind : uint8_t {
        SphereZone = 0,
        VertexIndices,
        END
    };

    constexpr bool IsValidSkinOverrideKind(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(SkinOverrideKind::END);
    }

    struct SkinWeightOverride {
        SkinOverrideKind      kind     = SkinOverrideKind::SphereZone;
        std::string           boneName;
        float                 weight   = 1.f;
        Vector3               center   = VEC3_ZERO;
        float                 radius   = 0.1f;
        std::vector<uint32_t> vertices;
    };

    struct AutoSkinningInput {
        std::vector<Vector3>     positions;
        std::vector<uint32_t>    indices;
        // Optional per-vertex part index into partNames (empty if single-part mesh).
        std::vector<uint32_t>    vertexPartIds;
        std::vector<std::string> partNames;
    };

    struct AutoSkinningSettings {
        SkinSolverMode                  mode                = SkinSolverMode::GeodesicVoxel;
        float                           defaultRadius       = 0.15f;
        float                           falloffPower        = 2.5f;
        uint32_t                        smoothingIterations = 2;
        float                           smoothingStrength   = 0.35f;
        bool                            mirrorX             = false;
        std::vector<SkinPartBinding>    partBindings;
        std::vector<SkinBoneEnvelope>   envelopes;
        std::vector<SkinWeightOverride> overrides;
    };

    struct VertexSkinInfluence {
        std::array<uint8_t, 4> joints{0, 0, 0, 0};
        std::array<float, 4>   weights{1.f, 0.f, 0.f, 0.f};
    };

    struct AutoSkinningDiagnostics {
        uint32_t              vertexCount             = 0;
        uint32_t              boneCount               = 0;
        uint32_t              fallbackVertices        = 0; // Vertices bound to nearest bone after zero-envelope weight
        uint32_t              multiInfluenceVertices  = 0;
        float                 maxWeightSumError       = 0.f;
        std::vector<uint32_t> perBoneVertexCounts;
    };

    struct AutoSkinningResult {
        std::vector<VertexSkinInfluence> influences;
        // Inverse bind matrices aligned 1:1 with Skeleton bone indices.
        std::vector<Matrix4>             inverseBindMatrices;
        AutoSkinningDiagnostics          diagnostics;
    };

    // Pure Core-only automatic skinning solver (zero Aurora/Assimp/Framework dependency).
    // Optionally parallelizes per-vertex computation across `pool` when supplied.
    AnimationStatus ComputeAutoSkinning(const AutoSkinningInput    &mesh,
                                        const Skeleton             &skeleton,
                                        const AutoSkinningSettings &settings,
                                        AutoSkinningResult         &out,
                                        ThreadPool                 *pool = nullptr);

} // namespace sky::animation
