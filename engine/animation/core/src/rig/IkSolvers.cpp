#include <animation/rig/IkSolvers.h>

#include <animation/core/AnimationMath.h>
#include <animation/core/AnimationPose.h>
#include <animation/core/Skeleton.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace sky::animation {

    namespace {
        Vector3 ExtractPos(const Matrix4 &m) noexcept
        {
            return Vector3{m[3][0], m[3][1], m[3][2]};
        }

        Quaternion ExtractModelRot(const Matrix4 &m) noexcept
        {
            Transform t;
            if (!DecomposeModelMatrix(m, t)) {
                return Quaternion{1.f, 0.f, 0.f, 0.f};
            }
            return t.rotation;
        }

        // Apply a world/model-space delta rotation onto bone `idx`'s local rotation.
        void ApplyModelDeltaRotation(const Skeleton             &skeleton,
                                     BoneIndex                   idx,
                                     const Quaternion           &modelDelta,
                                     const std::vector<Matrix4> &models,
                                     std::span<Transform>        localTransforms,
                                     float                       weight) noexcept
        {
            const Quaternion weightedDelta = SlerpShortest(Quaternion{1.f, 0.f, 0.f, 0.f}, modelDelta, std::clamp(weight, 0.f, 1.f));
            const Bone      *bone          = skeleton.GetBoneByIndex(idx);
            const Quaternion currModelRot  = ExtractModelRot(models[idx]);
            const Quaternion targetModel   = weightedDelta * currModelRot;
            if (bone->parent == INVALID_BONE_ID) {
                localTransforms[idx].rotation = targetModel;
            } else {
                const Quaternion parentRot    = ExtractModelRot(models[bone->parent]);
                localTransforms[idx].rotation = parentRot.Conjugate() * targetModel;
            }
            localTransforms[idx].rotation.Normalize();
        }
    } // namespace

    AnimationStatus SolveTwoBoneIK(const Skeleton         &skeleton,
                                   const TwoBoneIkRequest &request,
                                   std::span<Transform>    localTransforms,
                                   std::vector<Matrix4>   &scratchModels)
    {
        const size_t n = skeleton.GetNumBones();
        if (localTransforms.size() != n || request.rootBone >= n || request.midBone >= n || request.tipBone >= n) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "TwoBoneIK bone indices out of range");
        }
        if (request.rootBone == request.midBone || request.midBone == request.tipBone || request.rootBone == request.tipBone) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "TwoBoneIK requires three distinct bones");
        }
        if (!IsFiniteVec3(request.targetModelPos) || !IsFiniteVec3(request.poleModelPos) || !std::isfinite(request.weight)) {
            return AnimationStatus::Error(AnimationError::InvalidPlayback, "TwoBoneIK inputs must be finite");
        }
        const float w = std::clamp(request.weight, 0.f, 1.f);
        if (w <= ANIM_BLEND_WEIGHT_THRESHOLD) {
            return AnimationStatus::Ok();
        }

        if (const auto s = AnimPose::ComputeModelMatrices(skeleton, localTransforms, Transform::GetIdentity(), scratchModels); !s) {
            return s;
        }

        const Vector3 pRoot = ExtractPos(scratchModels[request.rootBone]);
        const Vector3 pMid  = ExtractPos(scratchModels[request.midBone]);
        const Vector3 pTip  = ExtractPos(scratchModels[request.tipBone]);

        const Vector3 vUpper = pMid - pRoot;
        const Vector3 vLower = pTip - pMid;
        const float   lenA   = vUpper.Length();
        const float   lenB   = vLower.Length();
        if (lenA < 1e-5f || lenB < 1e-5f) {
            return AnimationStatus::Ok();
        }

        const Vector3 toTarget = request.targetModelPos - pRoot;
        const float   rawDist  = toTarget.Length();
        if (rawDist < 1e-5f) {
            return AnimationStatus::Ok();
        }
        const float eps     = std::min(1e-4f, 0.25f * std::min(lenA, lenB));
        const float minDist = std::abs(lenA - lenB) + eps;
        const float maxDist = (lenA + lenB) - eps;
        const float dist    = std::clamp(rawDist, minDist, maxDist);

        const Vector3 dirTarget = toTarget / rawDist;

        // Law of cosines for interior root angle (between dirTarget and desired upper segment).
        const float cosRoot = std::clamp((lenA * lenA + dist * dist - lenB * lenB) / (2.f * lenA * dist), -1.f, 1.f);
        const float sinRoot = std::sqrt(std::max(0.f, 1.f - cosRoot * cosRoot));

        // Build bend plane normal from pole vector (or current bend direction).
        Vector3 bendRef = request.usePoleVector ? (request.poleModelPos - pRoot) : vUpper;
        Vector3 bendDir = bendRef - dirTarget * bendRef.Dot(dirTarget);
        if (bendDir.Length() < 1e-5f) {
            Vector3 fallback = std::abs(dirTarget.y) < 0.9f ? Vector3{0.f, 1.f, 0.f} : Vector3{1.f, 0.f, 0.f};
            bendDir          = fallback - dirTarget * fallback.Dot(dirTarget);
        }
        bendDir.Normalize();

        const Vector3 desiredMid = pRoot + dirTarget * (lenA * cosRoot) + bendDir * (lenA * sinRoot);
        const Vector3 desiredUpperDir = (desiredMid - pRoot);

        // 1. Rotate root bone to align upper limb toward desiredMid.
        const Quaternion rootDelta = QuatFromTo(vUpper, desiredUpperDir);
        ApplyModelDeltaRotation(skeleton, request.rootBone, rootDelta, scratchModels, localTransforms, w);

        // 2. Recompute model matrices and rotate mid bone so tip reaches target.
        if (const auto s = AnimPose::ComputeModelMatrices(skeleton, localTransforms, Transform::GetIdentity(), scratchModels); !s) {
            return s;
        }
        const Vector3 newMid    = ExtractPos(scratchModels[request.midBone]);
        const Vector3 newTip    = ExtractPos(scratchModels[request.tipBone]);
        const Vector3 currLower = newTip - newMid;
        const Vector3 wantLower = request.targetModelPos - newMid;
        if (currLower.Length() > 1e-5f && wantLower.Length() > 1e-5f) {
            const Quaternion midDelta = QuatFromTo(currLower, wantLower);
            ApplyModelDeltaRotation(skeleton, request.midBone, midDelta, scratchModels, localTransforms, w);
        }
        return AnimationStatus::Ok();
    }

    AnimationStatus SolveLookAt(const Skeleton       &skeleton,
                                const LookAtRequest  &request,
                                std::span<Transform>  localTransforms,
                                std::vector<Matrix4> &scratchModels)
    {
        const size_t n = skeleton.GetNumBones();
        if (localTransforms.size() != n || request.bone >= n) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "LookAt bone index out of range");
        }
        if (!IsFiniteVec3(request.targetModelPos) || !IsFiniteVec3(request.forwardLocal) || request.forwardLocal.Length() < 1e-5f ||
            !std::isfinite(request.weight) || !std::isfinite(request.maxAngleRad) || request.maxAngleRad < 0.f) {
            return AnimationStatus::Error(AnimationError::InvalidPlayback, "LookAt inputs must be finite and maxAngleRad >= 0");
        }
        const float w = std::clamp(request.weight, 0.f, 1.f);
        if (w <= ANIM_BLEND_WEIGHT_THRESHOLD || request.maxAngleRad <= 1e-6f) {
            return AnimationStatus::Ok();
        }
        if (const auto s = AnimPose::ComputeModelMatrices(skeleton, localTransforms, Transform::GetIdentity(), scratchModels); !s) {
            return s;
        }

        const Vector3    bonePos      = ExtractPos(scratchModels[request.bone]);
        const Vector3    toTarget     = request.targetModelPos - bonePos;
        if (toTarget.Length() < 1e-5f) {
            return AnimationStatus::Ok();
        }
        Vector3          fwdLocal     = request.forwardLocal;
        fwdLocal.Normalize();
        const Quaternion currModelRot = ExtractModelRot(scratchModels[request.bone]);
        const Vector3    currFwdModel = currModelRot * fwdLocal;
        Vector3          wantFwd      = toTarget;
        wantFwd.Normalize();

        Quaternion delta = QuatFromTo(currFwdModel, wantFwd);
        if (request.maxAngleRad > 0.f) {
            const float halfAngle = std::acos(std::clamp(std::abs(delta.w), 0.f, 1.f));
            const float angle     = 2.f * halfAngle;
            if (angle > request.maxAngleRad && angle > 1e-5f) {
                delta = SlerpShortest(Quaternion{1.f, 0.f, 0.f, 0.f}, delta, request.maxAngleRad / angle);
            }
        }
        ApplyModelDeltaRotation(skeleton, request.bone, delta, scratchModels, localTransforms, w);
        return AnimationStatus::Ok();
    }

    AnimationStatus SolveFABRIK(const Skeleton       &skeleton,
                                const FabrikRequest  &request,
                                std::span<Transform>  localTransforms,
                                std::vector<Matrix4> &scratchModels)
    {
        const size_t n = skeleton.GetNumBones();
        if (localTransforms.size() != n || request.chain.size() < 2 || request.chain.size() > ANIM_MAX_BONE) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "FABRIK requires chain of 2..256 valid bones");
        }
        AnimationBoneMask seenBones;
        for (const BoneIndex idx : request.chain) {
            if (idx >= n || idx >= ANIM_MAX_BONE) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, "FABRIK bone index out of range");
            }
            if (seenBones.CheckBit(idx)) {
                return AnimationStatus::Error(AnimationError::InvalidSkeleton, "FABRIK chain contains duplicate bone");
            }
            seenBones.SetBit(idx);
        }
        if (!IsFiniteVec3(request.targetModelPos) || !std::isfinite(request.weight) ||
            !std::isfinite(request.tolerance) || request.tolerance < 0.f) {
            return AnimationStatus::Error(AnimationError::InvalidPlayback, "FABRIK inputs must be finite");
        }
        const float w = std::clamp(request.weight, 0.f, 1.f);
        if (w <= ANIM_BLEND_WEIGHT_THRESHOLD) {
            return AnimationStatus::Ok();
        }
        if (const auto s = AnimPose::ComputeModelMatrices(skeleton, localTransforms, Transform::GetIdentity(), scratchModels); !s) {
            return s;
        }

        const size_t                        m = request.chain.size();
        std::array<Vector3, ANIM_MAX_BONE>  positions{};
        std::array<float, ANIM_MAX_BONE>    lengths{};
        float                               totalLength = 0.f;
        for (size_t i = 0; i < m; ++i) {
            positions[i] = ExtractPos(scratchModels[request.chain[i]]);
        }
        for (size_t i = 0; i + 1 < m; ++i) {
            lengths[i] = (positions[i + 1] - positions[i]).Length();
            totalLength += lengths[i];
        }
        if (totalLength < 1e-5f) {
            return AnimationStatus::Ok();
        }

        const Vector3 origin  = positions[0];
        const Vector3 toGoal  = request.targetModelPos - origin;
        const float   goalLen = toGoal.Length();
        const Vector3 fallbackDir = goalLen > 1e-5f ? (toGoal / goalLen) : Vector3{0.f, 1.f, 0.f};
        if (goalLen >= totalLength) {
            for (size_t i = 0; i + 1 < m; ++i) {
                positions[i + 1] = positions[i] + fallbackDir * lengths[i];
            }
        } else {
            const uint32_t maxIter = std::clamp(request.maxIterations, 1u, 64u);
            const float    tol     = std::max(request.tolerance, 1e-5f);
            for (uint32_t iter = 0; iter < maxIter; ++iter) {
                if ((positions[m - 1] - request.targetModelPos).Length() <= tol) {
                    break;
                }
                // Backward pass (tip -> root).
                positions[m - 1] = request.targetModelPos;
                for (size_t i = m - 1; i-- > 0;) {
                    const Vector3 d = positions[i] - positions[i + 1];
                    const float   l = d.Length();
                    const Vector3 u = l > 1e-6f ? (d / l) : -fallbackDir;
                    positions[i]    = positions[i + 1] + u * lengths[i];
                }
                // Forward pass (root -> tip).
                positions[0] = origin;
                for (size_t i = 0; i + 1 < m; ++i) {
                    const Vector3 d = positions[i + 1] - positions[i];
                    const float   l = d.Length();
                    const Vector3 u = l > 1e-6f ? (d / l) : fallbackDir;
                    positions[i + 1] = positions[i] + u * lengths[i];
                }
            }
        }

        // Convert solved joint positions back into sequential local rotations.
        for (size_t i = 0; i + 1 < m; ++i) {
            if (const auto s = AnimPose::ComputeModelMatrices(skeleton, localTransforms, Transform::GetIdentity(), scratchModels); !s) {
                return s;
            }
            const Vector3 pCurr = ExtractPos(scratchModels[request.chain[i]]);
            const Vector3 pNext = ExtractPos(scratchModels[request.chain[i + 1]]);
            const Vector3 currDir = pNext - pCurr;
            const Vector3 wantDir = positions[i + 1] - pCurr;
            if (currDir.Length() > 1e-5f && wantDir.Length() > 1e-5f) {
                const Quaternion delta = QuatFromTo(currDir, wantDir);
                ApplyModelDeltaRotation(skeleton, request.chain[i], delta, scratchModels, localTransforms, w);
            }
        }
        return AnimationStatus::Ok();
    }

    AnimationStatus ApplyFootPlantLock(const Skeleton         &skeleton,
                                       const FootPlantRequest &request,
                                       std::span<Transform>    localTransforms,
                                       std::vector<Matrix4>   &scratchModels)
    {
        if (!std::isfinite(request.groundY) || !std::isfinite(request.lockWeight) ||
            !IsFiniteVec3(request.lockTarget) || !IsFiniteVec3(request.kneePolePos)) {
            return AnimationStatus::Error(AnimationError::InvalidPlayback, "FootPlant inputs must be finite");
        }
        if (const auto s = AnimPose::ComputeModelMatrices(skeleton, localTransforms, Transform::GetIdentity(), scratchModels); !s) {
            return s;
        }
        if (request.footBone >= scratchModels.size()) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "FootPlant footBone out of range");
        }
        const Vector3 footPos = ExtractPos(scratchModels[request.footBone]);
        const float   w       = std::clamp(request.lockWeight, 0.f, 1.f);
        if (w <= ANIM_BLEND_WEIGHT_THRESHOLD && footPos.y >= request.groundY) {
            return AnimationStatus::Ok();
        }
        Vector3 target = request.lockTarget;
        if (target.y < request.groundY) {
            target.y = request.groundY;
        }
        Vector3 blended = footPos + (target - footPos) * w;
        if (blended.y < request.groundY) {
            blended.y = request.groundY;
        }
        TwoBoneIkRequest ik;
        ik.rootBone       = request.upperLegBone;
        ik.midBone        = request.lowerLegBone;
        ik.tipBone        = request.footBone;
        ik.targetModelPos = blended;
        ik.poleModelPos   = request.kneePolePos;
        ik.usePoleVector  = true;
        ik.weight         = (footPos.y < request.groundY) ? 1.f : w;
        return SolveTwoBoneIK(skeleton, ik, localTransforms, scratchModels);
    }

} // namespace sky::animation
