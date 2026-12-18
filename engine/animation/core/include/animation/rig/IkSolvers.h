#pragma once

#include <animation/core/AnimationStatus.h>
#include <animation/core/AnimationTypes.h>
#include <core/math/Matrix4.h>
#include <core/math/Transform.h>
#include <core/math/Vector3.h>

#include <cstdint>
#include <span>
#include <vector>

namespace sky {
    class Skeleton;
}

namespace sky::animation {

    // Analytical 2-bone IK solver (root -> mid -> tip) operating directly in model space and writing back local rotations.
    struct TwoBoneIkRequest {
        BoneIndex rootBone       = INVALID_BONE_ID;
        BoneIndex midBone        = INVALID_BONE_ID;
        BoneIndex tipBone        = INVALID_BONE_ID;
        Vector3   targetModelPos = VEC3_ZERO;
        Vector3   poleModelPos   = {0.f, 0.f, 1.f};
        bool      usePoleVector  = true;
        float     weight         = 1.f;
    };

    // Single-bone Look-At / Aim constraint rotating a bone's forward axis toward targetModelPos.
    struct LookAtRequest {
        BoneIndex bone           = INVALID_BONE_ID;
        Vector3   targetModelPos = VEC3_ZERO;
        Vector3   forwardLocal   = {0.f, 0.f, 1.f};
        float     maxAngleRad    = 1.5707963f; // 90 deg
        float     weight         = 1.f;
    };

    // Multi-bone FABRIK iterative solver over an ordered ancestor-to-tip bone chain (zero heap allocations).
    struct FabrikRequest {
        std::span<const BoneIndex> chain; // [root, ..., tip], length in [2, ANIM_MAX_BONE]
        Vector3                    targetModelPos = VEC3_ZERO;
        uint32_t                   maxIterations  = 12;
        float                      tolerance      = 1e-4f;
        float                      weight         = 1.f;
    };

    // Foot plant lock constraint: prevents foot tip from penetrating groundY and clamps horizontal drift.
    struct FootPlantRequest {
        BoneIndex upperLegBone = INVALID_BONE_ID;
        BoneIndex lowerLegBone = INVALID_BONE_ID;
        BoneIndex footBone     = INVALID_BONE_ID;
        Vector3   lockTarget   = VEC3_ZERO;
        Vector3   kneePolePos  = {0.f, 0.f, 1.f};
        float     groundY      = 0.f;
        float     lockWeight   = 1.f;
    };

    AnimationStatus SolveTwoBoneIK(const Skeleton          &skeleton,
                                   const TwoBoneIkRequest  &request,
                                   std::span<Transform>     localTransforms,
                                   std::vector<Matrix4>    &scratchModels);

    AnimationStatus SolveLookAt(const Skeleton       &skeleton,
                                const LookAtRequest  &request,
                                std::span<Transform>  localTransforms,
                                std::vector<Matrix4> &scratchModels);

    AnimationStatus SolveFABRIK(const Skeleton       &skeleton,
                                const FabrikRequest  &request,
                                std::span<Transform>  localTransforms,
                                std::vector<Matrix4> &scratchModels);

    AnimationStatus ApplyFootPlantLock(const Skeleton          &skeleton,
                                       const FootPlantRequest  &request,
                                       std::span<Transform>     localTransforms,
                                       std::vector<Matrix4>    &scratchModels);

} // namespace sky::animation
