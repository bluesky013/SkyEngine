#pragma once

#include <animation/core/AnimationClip.h>
#include <animation/core/AnimationEvent.h>
#include <animation/core/AnimationStatus.h>
#include <animation/core/Skeleton.h>
#include <core/math/Vector3.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sky::animation {

    enum class ProceduralClipPreset : uint8_t {
        IdleBreathe = 0,
        WalkCycle,
        RunCycle,
        JumpArc,
        SwingAttack,
        HitReact,
        END
    };

    constexpr bool IsValidProceduralClipPreset(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(ProceduralClipPreset::END);
    }

    const char *ProceduralClipPresetToString(ProceduralClipPreset preset) noexcept;
    bool        ParseProceduralClipPreset(std::string_view text, ProceduralClipPreset &out) noexcept;

    // Generate a clean, parent-first humanoid skeleton with HumanoidBoneSlot mappings & default sockets.
    SkeletonData BuildHumanoidSkeletonPreset(float totalHeight = 1.75f, bool includeDefaultSockets = true);

    // High-level bone delta keyframe (relative to skeleton refPos unless absolute == true).
    struct BoneKeyframeEdit {
        std::string boneName;
        AnimTimeKey frame        = 0;
        bool        hasPos       = false;
        Vector3     posDelta     = VEC3_ZERO;
        bool        hasEulerDeg  = false;
        Vector3     eulerDeg     = VEC3_ZERO; // YZX degrees matching Core Quaternion::FromEulerYZX
        bool        hasScale     = false;
        Vector3     scale        = VEC3_ONE;
        bool        absolute     = false;
    };

    // High-level IK goal at a semantic pose keyframe.
    struct PoseKeyIkGoal {
        std::string rootBone;
        std::string midBone;
        std::string tipBone;
        Vector3     targetModelPos = VEC3_ZERO;
        Vector3     poleModelPos   = {0.f, 0.f, 1.f};
        bool        usePole        = true;
        float       weight         = 1.f;
    };

    struct PoseKeyLookAtGoal {
        std::string boneName;
        Vector3     targetModelPos = VEC3_ZERO;
        Vector3     forwardLocal   = {0.f, 0.f, 1.f};
        float       maxAngleDeg    = 80.f;
        float       weight         = 1.f;
    };

    struct PoseKeyFootLock {
        std::string upperLegBone;
        std::string lowerLegBone;
        std::string footBone;
        Vector3     lockTarget = VEC3_ZERO;
        Vector3     kneePole   = {0.f, 0.f, 1.f};
        float       groundY    = 0.f;
        float       weight     = 1.f;
    };

    struct SemanticPoseKeyframe {
        AnimTimeKey                    frame = 0;
        std::vector<BoneKeyframeEdit>  fkEdits;
        std::vector<PoseKeyIkGoal>     ikGoals;
        std::vector<PoseKeyLookAtGoal> lookAtGoals;
        std::vector<PoseKeyFootLock>   footLocks;
    };

    struct ProceduralPresetParams {
        ProceduralClipPreset preset     = ProceduralClipPreset::IdleBreathe;
        float                frameRate  = 30.f;
        uint32_t             frameCount = 30;
        float                amplitude  = 1.0f;
        float                stride     = 0.55f;
        float                liftHeight = 0.14f;
    };

    // Apply sparse FK delta/absolute edits onto a clip (creating/updating tracks with shortest-arc continuity).
    AnimationStatus ApplyBoneKeyframeEdits(const Skeleton                      &skeleton,
                                           const std::vector<BoneKeyframeEdit> &edits,
                                           AnimationClip                       &clip);

    // Bake sparse semantic pose keyframes (FK + 2-Bone IK + LookAt + FootLock) into dense/compressed tracks.
    AnimationStatus BakeSemanticPoseKeyframes(const Skeleton                          &skeleton,
                                              float                                    frameRate,
                                              uint32_t                                 frameCount,
                                              const std::vector<SemanticPoseKeyframe> &poseKeys,
                                              AnimationClip                           &outClip,
                                              bool                                     bakeDense = true);

    // Generate a baseline procedural motion clip from a preset (uses HumanoidBoneSlot or canonical bone names).
    AnimationStatus GenerateProceduralClipPreset(const Skeleton               &skeleton,
                                                 const ProceduralPresetParams &params,
                                                 AnimationClip                &outClip);

    // Clip post-processing utilities.
    AnimationStatus TrimClip(const AnimationClip &src, AnimTimeKey startFrame, AnimTimeKey endFrame, AnimationClip &out);
    AnimationStatus ResampleClip(const AnimationClip &src, const Skeleton &skeleton, float newFrameRate, AnimationClip &out);
    AnimationStatus MirrorClip(const AnimationClip &src, const Skeleton &skeleton, AnimationClip &out);
    AnimationStatus MakeClipLoopable(AnimationClip &clip, const Skeleton &skeleton, uint32_t blendFrames = 3);
    AnimationStatus BakeAdditiveClip(const AnimationClip &src, const Skeleton &skeleton, AnimationClip &out);

} // namespace sky::animation
