#pragma once

#include <animation/core/AnimationStatus.h>
#include <animation/core/Skeleton.h>
#include <core/math/Vector3.h>
#include <core/util/Uuid.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sky::animation {

    // Declarative `.skinrig` JSON source recipe shared by Aurora.Cook and Animation.Editor.Mcp.Static.
    // Keeps Animation.Assets.Static completely free of Aurora/Assimp/AutoSkinning implementation coupling.
    struct SkinRigEnvelopeEntry {
        std::string boneName;
        float       radius    = 0.12f;
        float       falloff   = 2.0f;
        Vector3     tipOffset = VEC3_ZERO;
    };

    struct SkinRigPartBindingEntry {
        std::string partName;
        std::string boneName;
    };

    struct SkinRigWeightOverrideEntry {
        std::string           kind     = "sphere"; // "sphere" | "vertices"
        std::string           boneName;
        float                 weight   = 1.f;
        Vector3               center   = VEC3_ZERO;
        float                 radius   = 0.1f;
        std::vector<uint32_t> vertices;
    };

    struct SkinRigRecipeData {
        static constexpr uint32_t CURRENT_VERSION = 1;

        uint32_t    version = CURRENT_VERSION;
        // Source geometry asset UUID (static .gltf/.glb/.fbx/.obj or .skymesh).
        Uuid        sourceMesh;
        // Optional external .skeleton asset UUID; if empty, inlineSkeleton must be provided.
        Uuid        skeleton;
        bool        hasInlineSkeleton = false;
        SkeletonData inlineSkeleton;

        std::string                             solverMode          = "geodesic_voxel"; // "rigid_parts" | "bone_capsule" | "geodesic_voxel"
        float                                   defaultRadius       = 0.15f;
        float                                   falloffPower        = 2.5f;
        uint32_t                                smoothingIterations = 2;
        float                                   smoothingStrength   = 0.35f;
        bool                                    mirrorX             = false;
        bool                                    optimize            = true;
        std::vector<SkinRigPartBindingEntry>    partBindings;
        std::vector<SkinRigEnvelopeEntry>       envelopes;
        std::vector<SkinRigWeightOverrideEntry> overrides;
    };

    AnimationStatus ValidateSkinRigRecipe(const SkinRigRecipeData &recipe);
    AnimationStatus ParseSkinRigRecipe(std::string_view jsonText, SkinRigRecipeData &outRecipe);
    AnimationStatus WriteSkinRigRecipe(const SkinRigRecipeData &recipe, std::string &outJson);

} // namespace sky::animation
