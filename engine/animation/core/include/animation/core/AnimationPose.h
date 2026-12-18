#pragma once

#include <animation/core/AnimationStatus.h>
#include <animation/core/AnimationTypes.h>
#include <core/math/Matrix4.h>
#include <core/math/Transform.h>

#include <memory>
#include <span>
#include <vector>

namespace sky {

    class Skeleton;

    struct AnimPose {
        std::vector<Transform> transforms;
        AnimationBoneMask      boneMask{AnimationBoneMask::MaskFull{}};
        const Skeleton        *skeleton = nullptr; // non-owning weak reference

        void ResetRefPose();
        void NormalizeRotation();

        // Compute model-space bone matrices in deterministic parent-before-child order.
        AnimationStatus ToModelMatrices(std::vector<Matrix4> &outModels, const Transform &rootTransform) const;

        // Compatibility alias consumed by Aurora SkinResource.
        AnimationStatus ToSkinRenderData(std::vector<Matrix4> &skinUpdateData, const Transform &rootMatrix) const
        {
            return ToModelMatrices(skinUpdateData, rootMatrix);
        }

        static void BlendTransform(const Transform &src, Transform &dst, float weight);
        static void BlendTransformAdditive(const Transform &delta, Transform &dst, float weight);

        // Mask-aware pose blending (honors dst.boneMask & optional overrideMask).
        static void BlendPose(const AnimPose          &src,
                              AnimPose                &dst,
                              float                    weight,
                              PoseBlendMode            mode,
                              const AnimationBoneMask *layerMask = nullptr);

        // Compute model-space transforms from arbitrary bone local TRS span without heap allocation
        // when outModels already has capacity >= bone count.
        static AnimationStatus ComputeModelMatrices(const Skeleton             &skeleton,
                                                    std::span<const Transform>  localTransforms,
                                                    const Transform            &rootTransform,
                                                    std::vector<Matrix4>       &outModels);
    };

    using PoseSharedPtr = std::shared_ptr<AnimPose>;

} // namespace sky
