#include <animation/core/AnimationPose.h>

#include <animation/core/AnimationMath.h>
#include <animation/core/Skeleton.h>

#include <algorithm>
#include <cmath>

namespace sky {

    void AnimPose::ResetRefPose()
    {
        if (skeleton == nullptr || !skeleton->GetRefPos()) {
            return;
        }
        transforms = skeleton->GetRefPos()->transforms;
    }

    void AnimPose::NormalizeRotation()
    {
        for (auto &t : transforms) {
            t.rotation.Normalize();
        }
    }

    AnimationStatus AnimPose::ComputeModelMatrices(const Skeleton            &skeleton,
                                                   std::span<const Transform> localTransforms,
                                                   const Transform           &rootTransform,
                                                   std::vector<Matrix4>      &outModels)
    {
        const size_t numBones = skeleton.GetNumBones();
        if (numBones == 0 || localTransforms.size() != numBones) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "pose bone count does not match skeleton");
        }
        if (!animation::IsFiniteTransform(rootTransform)) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "root transform is non-finite");
        }
        outModels.resize(numBones);
        const Matrix4 rootMat = rootTransform.ToMatrix();

        if (skeleton.IsParentFirstOrder()) {
            // Fast stack-free linear pass (Ozz-style cache-friendly traversal).
            for (size_t i = 0; i < numBones; ++i) {
                const Bone *bone = skeleton.GetBoneByIndex(static_cast<BoneIndex>(i));
                const Matrix4 localMat = localTransforms[i].ToMatrix();
                if (bone->parent == INVALID_BONE_ID) {
                    outModels[i] = rootMat * localMat;
                } else {
                    outModels[i] = outModels[bone->parent] * localMat;
                }
            }
        } else {
            // General acyclic topological order precomputed at Skeleton build time.
            const auto &order = skeleton.GetTopologicalOrder();
            for (const BoneIndex idx : order) {
                const Bone   *bone     = skeleton.GetBoneByIndex(idx);
                const Matrix4 localMat = localTransforms[idx].ToMatrix();
                if (bone->parent == INVALID_BONE_ID) {
                    outModels[idx] = rootMat * localMat;
                } else {
                    outModels[idx] = outModels[bone->parent] * localMat;
                }
            }
        }
        return AnimationStatus::Ok();
    }

    AnimationStatus AnimPose::ToModelMatrices(std::vector<Matrix4> &outModels, const Transform &rootTransform) const
    {
        if (skeleton == nullptr) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "pose has no skeleton reference");
        }
        return ComputeModelMatrices(*skeleton, transforms, rootTransform, outModels);
    }

    void AnimPose::BlendTransform(const Transform &src, Transform &dst, float weight)
    {
        dst = animation::BlendTransformOverride(dst, src, weight);
    }

    void AnimPose::BlendTransformAdditive(const Transform &delta, Transform &dst, float weight)
    {
        dst = animation::BlendTransformAdditiveLocal(dst, delta, weight);
    }

    void AnimPose::BlendPose(const AnimPose          &src,
                             AnimPose                &dst,
                             float                    weight,
                             PoseBlendMode            mode,
                             const AnimationBoneMask *layerMask)
    {
        if (src.transforms.size() != dst.transforms.size()) {
            return;
        }
        if (!std::isfinite(weight)) {
            return;
        }
        const float w = std::clamp(weight, 0.f, 1.f);
        if (w <= ANIM_BLEND_WEIGHT_THRESHOLD) {
            return;
        }

        const size_t count = dst.transforms.size();
        if (mode == PoseBlendMode::MeshSpaceAdditive && dst.skeleton != nullptr && count == dst.skeleton->GetNumBones()) {
            // Mesh-space additive: compose rotations in model space while keeping local translations/scales additive.
            const auto             &order = dst.skeleton->GetTopologicalOrder();
            std::vector<Quaternion> baseModelRot(count);
            for (const BoneIndex idx : order) {
                if (idx >= count) {
                    continue;
                }
                const Bone *b = dst.skeleton->GetBoneByIndex(idx);
                if (b->parent == INVALID_BONE_ID) {
                    baseModelRot[idx] = dst.transforms[idx].rotation;
                } else {
                    baseModelRot[idx] = baseModelRot[b->parent] * dst.transforms[idx].rotation;
                }
                baseModelRot[idx].Normalize();
            }
            for (const BoneIndex idx : order) {
                if (idx >= count || idx >= ANIM_MAX_BONE) {
                    continue;
                }
                if (!dst.boneMask.CheckBit(idx)) {
                    continue;
                }
                if (layerMask != nullptr && !layerMask->CheckBit(idx)) {
                    continue;
                }
                const Bone      *b        = dst.skeleton->GetBoneByIndex(idx);
                const Quaternion addRot   = animation::SlerpShortest(Quaternion{1.f, 0.f, 0.f, 0.f}, src.transforms[idx].rotation, w);
                const Quaternion newModel = addRot * baseModelRot[idx];
                if (b->parent == INVALID_BONE_ID) {
                    dst.transforms[idx].rotation = newModel;
                } else {
                    dst.transforms[idx].rotation = baseModelRot[b->parent].Conjugate() * newModel;
                }
                dst.transforms[idx].rotation.Normalize();
                dst.transforms[idx].translation = dst.transforms[idx].translation + src.transforms[idx].translation * w;
                dst.transforms[idx].scale       = dst.transforms[idx].scale + src.transforms[idx].scale * w;
            }
            return;
        }

        for (size_t i = 0; i < count && i < ANIM_MAX_BONE; ++i) {
            const auto idx = static_cast<uint32_t>(i);
            if (!dst.boneMask.CheckBit(idx)) {
                continue;
            }
            if (layerMask != nullptr && !layerMask->CheckBit(idx)) {
                continue;
            }
            if (mode == PoseBlendMode::LocalAdditive || mode == PoseBlendMode::MeshSpaceAdditive) {
                dst.transforms[i] = animation::BlendTransformAdditiveLocal(dst.transforms[i], src.transforms[i], w);
            } else {
                dst.transforms[i] = animation::BlendTransformOverride(dst.transforms[i], src.transforms[i], w);
            }
        }
    }

} // namespace sky
