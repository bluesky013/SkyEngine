#pragma once

#include <animation/graph/CompiledProgram.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky::animation {

    inline constexpr uint32_t kInvalidCompiledIdx = ~0u;

    struct CompiledClipBinding {
        AnimClipPtr     clip;
        BoundClipLayout layout;
        float           playRate = 1.f;
        float           x        = 0.f;
        float           y        = 0.f;
    };

    struct CompiledNode {
        Uuid          id;
        GraphNodeKind kind = GraphNodeKind::RefPose;
        std::string   name;

        uint32_t inputA = kInvalidCompiledIdx; // Pose / PoseA / BasePose
        uint32_t inputB = kInvalidCompiledIdx; // PoseB / BlendPose / AdditivePose

        uint32_t clipStart = 0;
        uint32_t clipCount = 0;
        bool     loop      = true;
        float    playRate  = 1.f;
        uint32_t syncGroup = kInvalidCompiledIdx;

        float         alpha       = 0.f;
        uint32_t      alphaParam  = kInvalidCompiledIdx;
        uint32_t      xParam      = kInvalidCompiledIdx;
        uint32_t      yParam      = kInvalidCompiledIdx;
        uint32_t      boneMaskIdx = kInvalidCompiledIdx;
        PoseBlendMode blendMode   = PoseBlendMode::Override;
        uint32_t      cacheSource = kInvalidCompiledIdx;
        uint32_t      montageSlot = kInvalidCompiledIdx;

        BoneIndex              boneA       = INVALID_BONE_ID;
        BoneIndex              boneB       = INVALID_BONE_ID;
        BoneIndex              boneC       = INVALID_BONE_ID;
        std::vector<BoneIndex> fabrikChain;
        Transform              modifyDelta;
        Vector3                targetPos   = VEC3_ZERO;
        Vector3                polePos     = {0.f, 0.f, 1.f};
        Vector3                forwardAxis = {0.f, 0.f, 1.f};
        uint32_t               targetParam = kInvalidCompiledIdx;
        uint32_t               poleParam   = kInvalidCompiledIdx;
        float                  maxAngleRad = 1.5707963f;
        uint32_t               maxIter     = 12;
        bool                   usePole     = true;

        uint32_t machineIdx = kInvalidCompiledIdx;
    };

    struct CompiledCondition {
        uint32_t        paramIdx   = kInvalidCompiledIdx;
        GraphComparison comparison = GraphComparison::Equal;
        AnimationParam  value      = 0.f;
    };

    struct CompiledTransition {
        Uuid                           id;
        uint32_t                       fromState     = kInvalidCompiledIdx;
        bool                           fromAnyState  = false;
        uint32_t                       toState       = kInvalidCompiledIdx;
        float                          duration      = 0.2f;
        GraphTransitionBlendMode       blendMode     = GraphTransitionBlendMode::Crossfade;
        GraphTransitionCurve           curve         = GraphTransitionCurve::Linear;
        bool                           interruptible = true;
        bool                           hasExitTime   = false;
        uint32_t                       timeNodeIdx   = kInvalidCompiledIdx;
        float                          exitTime      = 1.f;
        GraphConditionCombine          combine       = GraphConditionCombine::All;
        std::vector<CompiledCondition> conditions;
    };

    struct CompiledState {
        Uuid        id;
        std::string name;
        uint32_t    outputNode = kInvalidCompiledIdx;
        Name        enterEvent;
        Name        exitEvent;
    };

    struct CompiledStateMachine {
        Uuid                            ownerNode;
        uint32_t                        entryState = 0;
        std::vector<CompiledState>      states;
        std::vector<CompiledTransition> transitions;
    };

    struct CompiledParameter {
        Uuid               id;
        std::string        name;
        GraphParameterType type         = GraphParameterType::Float;
        AnimationParam     defaultValue = 0.f;
    };

    struct CompiledAnimationProgram::Impl {
        SkeletonPtr                               skeleton;
        BoneIndex                                 locomotionRootBone = INVALID_BONE_ID;
        uint32_t                                  rootNodeIdx        = kInvalidCompiledIdx;
        uint32_t                                  numSyncGroups      = 0;
        std::vector<CompiledParameter>            parameters;
        std::unordered_map<Uuid, uint32_t>        paramById;
        std::unordered_map<std::string, uint32_t> paramByName;
        std::vector<AnimationBoneMask>            boneMasks;
        std::vector<CompiledNode>                 nodes;
        std::vector<CompiledClipBinding>          clips;
        std::vector<CompiledStateMachine>         machines;
        std::vector<std::string>                  montageSlots;
        std::unordered_map<std::string, uint32_t> slotByName;
    };

} // namespace sky::animation
