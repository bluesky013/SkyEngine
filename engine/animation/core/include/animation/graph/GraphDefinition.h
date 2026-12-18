#pragma once

#include <animation/core/AnimationStatus.h>
#include <animation/core/AnimationTypes.h>
#include <core/math/Transform.h>
#include <core/math/Vector3.h>
#include <core/util/Uuid.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sky::animation {

    inline constexpr uint32_t GRAPH_VERSION        = 3;
    inline constexpr uint32_t GRAPH_LEGACY_VERSION = 2;

    enum class GraphNodeKind : uint8_t {
        Clip = 0,
        RefPose,
        Blend2,
        BlendSpace1D,
        BlendSpace2D,
        LayeredBoneBlend,
        AdditiveBlend,
        SaveCachedPose,
        UseCachedPose,
        Slot,
        ModifyBone,
        TwoBoneIK,
        LookAt,
        FABRIK,
        StateMachine,
        Output,
        END
    };

    constexpr bool IsValidGraphNodeKind(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(GraphNodeKind::END);
    }

    enum class GraphPin : uint8_t {
        Pose = 0,
        PoseA,
        PoseB,
        BasePose,
        BlendPose,
        AdditivePose,
        Result,
        END
    };

    constexpr bool IsValidGraphPin(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(GraphPin::END);
    }

    enum class GraphParameterType : uint8_t {
        Bool = 0,
        Int,
        Float,
        Trigger,
        Vec3,
        END
    };

    constexpr bool IsValidGraphParameterType(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(GraphParameterType::END);
    }

    enum class GraphComparison : uint8_t {
        Equal = 0,
        NotEqual,
        Less,
        LessEqual,
        Greater,
        GreaterEqual,
        END
    };

    constexpr bool IsValidGraphComparison(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(GraphComparison::END);
    }

    enum class GraphTransitionBlendMode : uint8_t {
        Crossfade = 0,
        Inertialization,
        END
    };

    constexpr bool IsValidGraphTransitionBlendMode(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(GraphTransitionBlendMode::END);
    }

    enum class GraphTransitionCurve : uint8_t {
        Linear = 0,
        SmoothStep,
        CubicEaseInOut,
        END
    };

    constexpr bool IsValidGraphTransitionCurve(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(GraphTransitionCurve::END);
    }

    enum class GraphConditionCombine : uint8_t {
        All = 0,
        Any,
        END
    };

    constexpr bool IsValidGraphConditionCombine(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(GraphConditionCombine::END);
    }

    enum class GraphValidationMode : uint8_t {
        Draft = 0,
        Executable,
        END
    };

    constexpr bool IsValidGraphValidationMode(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(GraphValidationMode::END);
    }

    struct GraphParameter {
        Uuid               id;
        std::string        name;
        GraphParameterType type         = GraphParameterType::Float;
        AnimationParam     defaultValue = 0.f;
    };

    struct GraphBoneMask {
        Uuid                     id;
        std::string              name;
        std::vector<std::string> bones;
        // When true, all descendants of listed bones are automatically included.
        bool includeDescendants = true;
    };

    struct BlendSpaceSample {
        Uuid  clip;
        float x        = 0.f;
        float y        = 0.f;
        float playRate = 1.f;
    };

    struct GraphNode {
        Uuid          id;
        GraphNodeKind kind = GraphNodeKind::Clip;
        std::string   name;

        // Clip / SyncGroup fields.
        Uuid        clip;
        bool        loop     = true;
        float       playRate = 1.f;
        std::string syncGroup;

        // Blend2 / BlendSpace / Layered / Additive fields.
        float         alpha = 0.f;
        Uuid          alphaParameter;
        Uuid          xParameter;
        Uuid          yParameter;
        Uuid          boneMask;
        PoseBlendMode blendMode = PoseBlendMode::Override;
        std::vector<BlendSpaceSample> samples;

        // SaveCachedPose / UseCachedPose / Slot fields.
        std::string cacheName;
        std::string slotName;

        // ModifyBone / TwoBoneIK / LookAt / FABRIK fields.
        std::string              boneName;
        std::string              midBoneName;
        std::string              tipBoneName;
        std::vector<std::string> chainBoneNames;
        Transform                modifyDelta;
        Vector3                  targetPosition = VEC3_ZERO;
        Vector3                  polePosition   = {0.f, 0.f, 1.f};
        Vector3                  forwardAxis    = {0.f, 0.f, 1.f};
        Uuid                     targetParameter;
        Uuid                     poleParameter;
        float                    maxAngleDeg    = 90.f;
        uint32_t                 maxIterations  = 12;
        bool                     usePoleVector  = true;

        // StateMachine node fields.
        Uuid entryState;
    };

    struct GraphLink {
        Uuid     id;
        Uuid     fromNode;
        GraphPin fromPin = GraphPin::Result;
        Uuid     toNode;
        GraphPin toPin   = GraphPin::Pose;
    };

    struct GraphState {
        Uuid        id;
        std::string name;
        Uuid        ownerMachine; // Owning StateMachine node id
        Uuid        output;
        std::string enterEvent;
        std::string exitEvent;
    };

    struct GraphCondition {
        Uuid            parameter;
        GraphComparison comparison = GraphComparison::Equal;
        AnimationParam  value      = 0.f;
    };

    struct GraphTransition {
        Uuid                     id;
        Uuid                     ownerMachine;
        // Empty `from` + `fromAnyState == true` represents an Any-State transition.
        Uuid                     from;
        bool                     fromAnyState  = false;
        Uuid                     to;
        int32_t                  priority      = 0;
        float                    duration      = 0.2f;
        GraphTransitionBlendMode blendMode     = GraphTransitionBlendMode::Crossfade;
        GraphTransitionCurve     curve         = GraphTransitionCurve::Linear;
        bool                     interruptible = true;
        bool                     hasExitTime   = false;
        Uuid                     timeSourceNode;
        float                    exitTime      = 1.f;
        GraphConditionCombine    combine       = GraphConditionCombine::All;
        std::vector<GraphCondition> conditions;
    };

    struct GraphDefinition {
        uint32_t                    version = GRAPH_VERSION;
        Uuid                        document;
        Uuid                        skeleton;
        Uuid                        output;
        std::string                 locomotionRootBone;
        std::vector<GraphParameter> parameters;
        std::vector<GraphBoneMask>  boneMasks;
        std::vector<GraphNode>      nodes;
        std::vector<GraphLink>      links;
        std::vector<GraphState>     states;
        std::vector<GraphTransition> transitions;
    };

    struct GraphNodePosition {
        Uuid  node;
        float x = 0.f;
        float y = 0.f;
    };

    struct GraphEditorLayout {
        std::vector<GraphNodePosition> nodes;
        float                          panX = 0.f;
        float                          panY = 0.f;
        float                          zoom = 1.f;
    };

    struct GraphSource {
        GraphDefinition   definition;
        GraphEditorLayout editor;
    };

    struct GraphDiagnostic {
        AnimationError error = AnimationError::InvalidGraph;
        std::string    message;
        Uuid           node;
        Uuid           state;
        Uuid           transition;
        GraphPin       pin = GraphPin::Result;
    };

    struct GraphValidation {
        std::vector<GraphDiagnostic> diagnostics;
        explicit operator bool() const noexcept
        {
            return diagnostics.empty();
        }
    };

    // Validated, canonicalized, dependency-indexed graph ready for binary asset storage and compilation.
    struct CookedGraph {
        GraphDefinition       definition;
        std::vector<uint32_t> topologicalNodes;
        std::vector<Uuid>     dependencies; // Unique Skeleton + Clip asset UUIDs
    };

    GraphValidation ValidateGraph(const GraphDefinition &definition, GraphValidationMode mode = GraphValidationMode::Executable);
    GraphValidation ValidateGraphSource(const GraphSource &source, GraphValidationMode mode = GraphValidationMode::Draft);
    GraphValidation CompileGraphDefinition(const GraphDefinition &definition, CookedGraph &out);

    const char *GraphNodeKindToString(GraphNodeKind kind) noexcept;
    bool        ParseGraphNodeKind(std::string_view text, GraphNodeKind &out) noexcept;
    const char *GraphPinToString(GraphPin pin) noexcept;
    bool        ParseGraphPin(std::string_view text, GraphPin &out) noexcept;
    const char *GraphParameterTypeToString(GraphParameterType type) noexcept;
    bool        ParseGraphParameterType(std::string_view text, GraphParameterType &out) noexcept;
    const char *GraphComparisonToString(GraphComparison comp) noexcept;
    bool        ParseGraphComparison(std::string_view text, GraphComparison &out) noexcept;

} // namespace sky::animation
