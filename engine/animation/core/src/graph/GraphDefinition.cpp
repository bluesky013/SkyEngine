#include <animation/graph/GraphDefinition.h>

#include <animation/core/AnimationMath.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace sky::animation {

    namespace {
        constexpr uint32_t kMaxNodes       = 4096u;
        constexpr uint32_t kMaxLinks       = 8192u;
        constexpr uint32_t kMaxParameters  = 256u;
        constexpr uint32_t kMaxBoneMasks   = 256u;
        constexpr uint32_t kMaxStates      = 256u;
        constexpr uint32_t kMaxTransitions = 4096u;
        constexpr uint32_t kMaxConditions  = 256u;

        constexpr std::array<const char *, static_cast<size_t>(GraphNodeKind::END)> kNodeKindNames = {
            "Clip",           "RefPose",        "Blend2",       "BlendSpace1D", "BlendSpace2D", "LayeredBoneBlend",
            "AdditiveBlend",  "SaveCachedPose", "UseCachedPose","Slot",         "ModifyBone",   "TwoBoneIK",
            "LookAt",         "FABRIK",         "StateMachine", "Output",
        };

        constexpr std::array<const char *, static_cast<size_t>(GraphPin::END)> kPinNames = {
            "Pose", "PoseA", "PoseB", "BasePose", "BlendPose", "AdditivePose", "Result",
        };

        constexpr std::array<const char *, static_cast<size_t>(GraphParameterType::END)> kParamTypeNames = {
            "Bool", "Int", "Float", "Trigger", "Vec3",
        };

        constexpr std::array<const char *, static_cast<size_t>(GraphComparison::END)> kCompNames = {
            "Equal", "NotEqual", "Less", "LessEqual", "Greater", "GreaterEqual",
        };

        void PushDiag(GraphValidation &out,
                      std::string      message,
                      const Uuid      &node       = {},
                      const Uuid      &state      = {},
                      const Uuid      &transition = {},
                      GraphPin         pin        = GraphPin::Result,
                      AnimationError   err        = AnimationError::InvalidGraph)
        {
            out.diagnostics.push_back(GraphDiagnostic{err, std::move(message), node, state, transition, pin});
        }

        bool ParamMatchesType(GraphParameterType type, const AnimationParam &val) noexcept
        {
            switch (type) {
            case GraphParameterType::Bool:
            case GraphParameterType::Trigger:
                return std::holds_alternative<bool>(val);
            case GraphParameterType::Int:
                return std::holds_alternative<int32_t>(val);
            case GraphParameterType::Float:
                return std::holds_alternative<float>(val) && std::isfinite(std::get<float>(val));
            case GraphParameterType::Vec3:
                return std::holds_alternative<Vector3>(val) && IsFiniteVec3(std::get<Vector3>(val));
            case GraphParameterType::END:
                break;
            }
            return false;
        }

        bool IsValidInputPinForNode(GraphNodeKind kind, GraphPin pin) noexcept
        {
            switch (kind) {
            case GraphNodeKind::Output:
            case GraphNodeKind::SaveCachedPose:
            case GraphNodeKind::Slot:
            case GraphNodeKind::ModifyBone:
            case GraphNodeKind::TwoBoneIK:
            case GraphNodeKind::LookAt:
            case GraphNodeKind::FABRIK:
                return pin == GraphPin::Pose;
            case GraphNodeKind::Blend2:
                return pin == GraphPin::PoseA || pin == GraphPin::PoseB;
            case GraphNodeKind::LayeredBoneBlend:
                return pin == GraphPin::BasePose || pin == GraphPin::BlendPose;
            case GraphNodeKind::AdditiveBlend:
                return pin == GraphPin::BasePose || pin == GraphPin::AdditivePose;
            default:
                return false;
            }
        }
    } // namespace

    const char *GraphNodeKindToString(GraphNodeKind kind) noexcept
    {
        const uint32_t idx = static_cast<uint32_t>(kind);
        return idx < kNodeKindNames.size() ? kNodeKindNames[idx] : "Unknown";
    }

    bool ParseGraphNodeKind(std::string_view text, GraphNodeKind &out) noexcept
    {
        for (size_t i = 0; i < kNodeKindNames.size(); ++i) {
            if (text == kNodeKindNames[i]) {
                out = static_cast<GraphNodeKind>(i);
                return true;
            }
        }
        return false;
    }

    const char *GraphPinToString(GraphPin pin) noexcept
    {
        const uint32_t idx = static_cast<uint32_t>(pin);
        return idx < kPinNames.size() ? kPinNames[idx] : "Unknown";
    }

    bool ParseGraphPin(std::string_view text, GraphPin &out) noexcept
    {
        for (size_t i = 0; i < kPinNames.size(); ++i) {
            if (text == kPinNames[i]) {
                out = static_cast<GraphPin>(i);
                return true;
            }
        }
        return false;
    }

    const char *GraphParameterTypeToString(GraphParameterType type) noexcept
    {
        const uint32_t idx = static_cast<uint32_t>(type);
        return idx < kParamTypeNames.size() ? kParamTypeNames[idx] : "Unknown";
    }

    bool ParseGraphParameterType(std::string_view text, GraphParameterType &out) noexcept
    {
        for (size_t i = 0; i < kParamTypeNames.size(); ++i) {
            if (text == kParamTypeNames[i]) {
                out = static_cast<GraphParameterType>(i);
                return true;
            }
        }
        return false;
    }

    const char *GraphComparisonToString(GraphComparison comp) noexcept
    {
        const uint32_t idx = static_cast<uint32_t>(comp);
        return idx < kCompNames.size() ? kCompNames[idx] : "Unknown";
    }

    bool ParseGraphComparison(std::string_view text, GraphComparison &out) noexcept
    {
        for (size_t i = 0; i < kCompNames.size(); ++i) {
            if (text == kCompNames[i]) {
                out = static_cast<GraphComparison>(i);
                return true;
            }
        }
        return false;
    }

    GraphValidation ValidateGraph(const GraphDefinition &def, GraphValidationMode mode)
    {
        GraphValidation res;
        if (def.version != GRAPH_VERSION && def.version != GRAPH_LEGACY_VERSION) {
            PushDiag(res, "unsupported graph version", {}, {}, {}, GraphPin::Result, AnimationError::UnsupportedVersion);
            return res;
        }
        if (def.nodes.size() > kMaxNodes || def.links.size() > kMaxLinks || def.parameters.size() > kMaxParameters ||
            def.boneMasks.size() > kMaxBoneMasks || def.states.size() > kMaxStates || def.transitions.size() > kMaxTransitions) {
            PushDiag(res, "graph exceeds structural element budget", {}, {}, {}, GraphPin::Result, AnimationError::BudgetExceeded);
            return res;
        }

        const bool executable = (mode == GraphValidationMode::Executable);
        if (executable && !def.skeleton) {
            PushDiag(res, "graph requires a skeleton UUID");
        }

        // Parameters.
        std::unordered_map<Uuid, const GraphParameter *> paramById;
        std::unordered_set<std::string>                  paramNames;
        for (const auto &p : def.parameters) {
            if (!p.id) {
                PushDiag(res, "parameter id cannot be empty");
                continue;
            }
            if (!paramById.emplace(p.id, &p).second) {
                PushDiag(res, "duplicate parameter id");
            }
            if (p.name.empty() || !paramNames.insert(p.name).second) {
                PushDiag(res, "parameter name must be unique and non-empty: " + p.name);
            }
            if (!IsValidGraphParameterType(static_cast<uint32_t>(p.type))) {
                PushDiag(res, "invalid parameter type for " + p.name);
            } else if (!ParamMatchesType(p.type, p.defaultValue)) {
                PushDiag(res, "parameter default value does not match declared type for " + p.name);
            }
        }

        // Bone masks.
        std::unordered_map<Uuid, const GraphBoneMask *> maskById;
        std::unordered_set<std::string>                 maskNames;
        for (const auto &m : def.boneMasks) {
            if (!m.id || !maskById.emplace(m.id, &m).second) {
                PushDiag(res, "bone mask requires a unique non-empty id");
            }
            if (m.name.empty() || !maskNames.insert(m.name).second) {
                PushDiag(res, "bone mask name must be unique and non-empty");
            }
        }

        // Nodes.
        std::unordered_map<Uuid, uint32_t>   nodeIndexById;
        std::unordered_map<std::string, Uuid> cacheDefByName;
        std::vector<Uuid>                    outputNodes;

        for (uint32_t i = 0; i < static_cast<uint32_t>(def.nodes.size()); ++i) {
            const auto &n = def.nodes[i];
            if (!n.id) {
                PushDiag(res, "graph node id cannot be empty");
                continue;
            }
            if (!nodeIndexById.emplace(n.id, i).second) {
                PushDiag(res, "duplicate graph node id", n.id);
            }
            if (!IsValidGraphNodeKind(static_cast<uint32_t>(n.kind))) {
                PushDiag(res, "unknown graph node kind", n.id);
                continue;
            }
            if (!std::isfinite(n.playRate) || n.playRate < 0.f) {
                PushDiag(res, "node playRate must be finite and non-negative", n.id);
            }
            if (!std::isfinite(n.alpha)) {
                PushDiag(res, "node alpha must be finite", n.id);
            }
            if (n.alphaParameter) {
                const auto it = paramById.find(n.alphaParameter);
                if (it == paramById.end() || it->second->type != GraphParameterType::Float) {
                    PushDiag(res, "alphaParameter must reference a Float parameter", n.id);
                }
            }
            if (n.xParameter) {
                const auto it = paramById.find(n.xParameter);
                if (it == paramById.end() || it->second->type != GraphParameterType::Float) {
                    PushDiag(res, "xParameter must reference a Float parameter", n.id);
                }
            }
            if (n.yParameter) {
                const auto it = paramById.find(n.yParameter);
                if (it == paramById.end() || it->second->type != GraphParameterType::Float) {
                    PushDiag(res, "yParameter must reference a Float parameter", n.id);
                }
            }
            if (n.targetParameter) {
                const auto it = paramById.find(n.targetParameter);
                if (it == paramById.end() || it->second->type != GraphParameterType::Vec3) {
                    PushDiag(res, "targetParameter must reference a Vec3 parameter", n.id);
                }
            }
            if (n.poleParameter) {
                const auto it = paramById.find(n.poleParameter);
                if (it == paramById.end() || it->second->type != GraphParameterType::Vec3) {
                    PushDiag(res, "poleParameter must reference a Vec3 parameter", n.id);
                }
            }

            switch (n.kind) {
            case GraphNodeKind::Clip:
                if (executable && !n.clip) {
                    PushDiag(res, "Clip node requires a clip asset UUID", n.id);
                }
                break;
            case GraphNodeKind::BlendSpace1D:
            case GraphNodeKind::BlendSpace2D:
                if (executable && n.samples.empty()) {
                    PushDiag(res, "BlendSpace node requires at least one sample", n.id);
                }
                for (const auto &s : n.samples) {
                    if (!std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.playRate) || s.playRate < 0.f) {
                        PushDiag(res, "BlendSpace sample values must be finite with non-negative playRate", n.id);
                    }
                    if (executable && !s.clip) {
                        PushDiag(res, "BlendSpace sample requires a clip asset UUID", n.id);
                    }
                }
                break;
            case GraphNodeKind::LayeredBoneBlend:
                if (!IsValidPoseBlendMode(static_cast<uint32_t>(n.blendMode))) {
                    PushDiag(res, "LayeredBoneBlend has invalid blendMode", n.id);
                }
                if (n.boneMask && !maskById.contains(n.boneMask)) {
                    PushDiag(res, "LayeredBoneBlend references unknown boneMask", n.id);
                }
                break;
            case GraphNodeKind::AdditiveBlend:
                if (n.blendMode != PoseBlendMode::LocalAdditive && n.blendMode != PoseBlendMode::MeshSpaceAdditive) {
                    PushDiag(res, "AdditiveBlend requires LocalAdditive or MeshSpaceAdditive mode", n.id);
                }
                break;
            case GraphNodeKind::SaveCachedPose:
                if (n.cacheName.empty()) {
                    PushDiag(res, "SaveCachedPose requires a non-empty cacheName", n.id);
                } else if (!cacheDefByName.emplace(n.cacheName, n.id).second) {
                    PushDiag(res, "duplicate SaveCachedPose cacheName: " + n.cacheName, n.id);
                }
                break;
            case GraphNodeKind::UseCachedPose:
                if (n.cacheName.empty()) {
                    PushDiag(res, "UseCachedPose requires a non-empty cacheName", n.id);
                }
                break;
            case GraphNodeKind::Slot:
                if (n.slotName.empty()) {
                    PushDiag(res, "Slot node requires a non-empty slotName", n.id);
                }
                break;
            case GraphNodeKind::ModifyBone:
                if (executable && n.boneName.empty()) {
                    PushDiag(res, "ModifyBone requires a boneName", n.id);
                }
                if (!IsFiniteTransform(n.modifyDelta)) {
                    PushDiag(res, "ModifyBone transform delta must be finite", n.id);
                }
                break;
            case GraphNodeKind::TwoBoneIK:
                if (executable) {
                    if (n.boneName.empty() || n.midBoneName.empty() || n.tipBoneName.empty()) {
                        PushDiag(res, "TwoBoneIK requires boneName (root), midBoneName, and tipBoneName", n.id);
                    } else if (n.boneName == n.midBoneName || n.midBoneName == n.tipBoneName || n.boneName == n.tipBoneName) {
                        PushDiag(res, "TwoBoneIK requires three distinct bone names", n.id);
                    }
                }
                if (!IsFiniteVec3(n.targetPosition) || !IsFiniteVec3(n.polePosition)) {
                    PushDiag(res, "TwoBoneIK target/pole positions must be finite", n.id);
                }
                break;
            case GraphNodeKind::LookAt:
                if (executable && n.boneName.empty()) {
                    PushDiag(res, "LookAt requires boneName", n.id);
                }
                if (!IsFiniteVec3(n.targetPosition) || !IsFiniteVec3(n.forwardAxis) || n.forwardAxis.Length() < 1e-5f ||
                    !std::isfinite(n.maxAngleDeg) || n.maxAngleDeg < 0.f) {
                    PushDiag(res, "LookAt target/forwardAxis/maxAngleDeg invalid", n.id);
                }
                break;
            case GraphNodeKind::FABRIK:
                if (executable && n.chainBoneNames.size() < 2) {
                    PushDiag(res, "FABRIK requires chainBoneNames with at least 2 bones", n.id);
                }
                if (!IsFiniteVec3(n.targetPosition)) {
                    PushDiag(res, "FABRIK targetPosition must be finite", n.id);
                }
                break;
            case GraphNodeKind::Output:
                outputNodes.push_back(n.id);
                break;
            case GraphNodeKind::RefPose:
            case GraphNodeKind::Blend2:
            case GraphNodeKind::StateMachine:
            case GraphNodeKind::END:
                break;
            }
        }

        // Verify UseCachedPose references.
        for (const auto &n : def.nodes) {
            if (n.kind == GraphNodeKind::UseCachedPose && !n.cacheName.empty()) {
                if (executable && !cacheDefByName.contains(n.cacheName)) {
                    PushDiag(res, "UseCachedPose references undefined cache: " + n.cacheName, n.id);
                }
            }
        }

        // Links & input pin cardinality.
        std::unordered_map<uint64_t, Uuid> inputPinSource; // (nodeIdx << 8 | pin) -> fromNode
        std::vector<std::vector<uint32_t>> deps(def.nodes.size());

        for (const auto &link : def.links) {
            const auto fromIt = nodeIndexById.find(link.fromNode);
            const auto toIt   = nodeIndexById.find(link.toNode);
            if (fromIt == nodeIndexById.end() || toIt == nodeIndexById.end()) {
                PushDiag(res, "graph link references unknown node", link.toNode, {}, {}, link.toPin);
                continue;
            }
            if (!IsValidGraphPin(static_cast<uint32_t>(link.fromPin)) || !IsValidGraphPin(static_cast<uint32_t>(link.toPin))) {
                PushDiag(res, "graph link has invalid pin", link.toNode, {}, {}, link.toPin);
                continue;
            }
            if (link.fromPin != GraphPin::Result) {
                PushDiag(res, "link source pin must be Result", link.fromNode, {}, {}, link.fromPin);
            }
            const auto &fromNode = def.nodes[fromIt->second];
            const auto &toNode   = def.nodes[toIt->second];
            if (fromNode.kind == GraphNodeKind::Output || fromNode.kind == GraphNodeKind::SaveCachedPose) {
                PushDiag(res, "Output and SaveCachedPose nodes cannot feed links directly", link.fromNode, {}, {}, link.fromPin);
            }
            if (!IsValidInputPinForNode(toNode.kind, link.toPin)) {
                PushDiag(res, "invalid destination pin for node kind", link.toNode, {}, {}, link.toPin);
            }
            const uint64_t pinKey = (static_cast<uint64_t>(toIt->second) << 8u) | static_cast<uint64_t>(link.toPin);
            if (!inputPinSource.emplace(pinKey, link.fromNode).second) {
                PushDiag(res, "multiple links connected to the same input pin", link.toNode, {}, {}, link.toPin);
            }
            deps[toIt->second].push_back(fromIt->second);
        }

        // Add UseCachedPose -> SaveCachedPose dependency edges for cycle detection.
        for (uint32_t i = 0; i < static_cast<uint32_t>(def.nodes.size()); ++i) {
            if (def.nodes[i].kind == GraphNodeKind::UseCachedPose) {
                const auto it = cacheDefByName.find(def.nodes[i].cacheName);
                if (it != cacheDefByName.end()) {
                    const auto nIt = nodeIndexById.find(it->second);
                    if (nIt != nodeIndexById.end()) {
                        deps[i].push_back(nIt->second);
                    }
                }
            }
        }

        // States & StateMachine nodes (unified model: every state belongs to a StateMachine node).
        std::unordered_map<Uuid, const GraphState *> stateById;
        std::unordered_map<Uuid, std::vector<Uuid>>  statesPerMachine;

        for (const auto &st : def.states) {
            if (!st.id || !stateById.emplace(st.id, &st).second) {
                PushDiag(res, "graph state requires a unique non-empty id", {}, st.id);
                continue;
            }
            if (st.name.empty()) {
                PushDiag(res, "graph state requires a non-empty name", {}, st.id);
            }
            const auto mIt = st.ownerMachine ? nodeIndexById.find(st.ownerMachine) : nodeIndexById.end();
            if (mIt == nodeIndexById.end() || def.nodes[mIt->second].kind != GraphNodeKind::StateMachine) {
                PushDiag(res, "state must reference an owning StateMachine node", st.ownerMachine, st.id);
            } else {
                statesPerMachine[st.ownerMachine].push_back(st.id);
                if (st.output) {
                    const auto outIt = nodeIndexById.find(st.output);
                    if (outIt != nodeIndexById.end()) {
                        deps[mIt->second].push_back(outIt->second);
                    }
                }
            }

            if (st.output) {
                const auto outIt = nodeIndexById.find(st.output);
                if (outIt == nodeIndexById.end()) {
                    PushDiag(res, "state output references unknown node", st.output, st.id);
                } else if (def.nodes[outIt->second].kind == GraphNodeKind::SaveCachedPose ||
                           def.nodes[outIt->second].kind == GraphNodeKind::Output) {
                    PushDiag(res, "state output cannot reference SaveCachedPose or Output node", st.output, st.id);
                }
            } else if (executable) {
                PushDiag(res, "state requires an output node", {}, st.id);
            }
        }

        // Verify each StateMachine node has at least one state and valid entryState when executable.
        for (const auto &n : def.nodes) {
            if (n.kind == GraphNodeKind::StateMachine) {
                const auto it = statesPerMachine.find(n.id);
                if (executable && (it == statesPerMachine.end() || it->second.empty())) {
                    PushDiag(res, "StateMachine node has no states", n.id);
                }
                if (n.entryState) {
                    const auto stIt = stateById.find(n.entryState);
                    if (stIt == stateById.end() || stIt->second->ownerMachine != n.id) {
                        PushDiag(res, "StateMachine entryState does not belong to this machine", n.id, n.entryState);
                    }
                } else if (executable && it != statesPerMachine.end() && !it->second.empty()) {
                    PushDiag(res, "executable StateMachine node requires an entryState", n.id);
                }
            }
        }

        // Every executable graph has exactly one root Output node.
        if (executable) {
            if (def.output) {
                const auto outIt = nodeIndexById.find(def.output);
                if (outIt == nodeIndexById.end() || def.nodes[outIt->second].kind != GraphNodeKind::Output) {
                    PushDiag(res, "graph root output must reference an Output node", def.output);
                }
            }
            if (outputNodes.size() != 1) {
                PushDiag(res, "executable graph requires exactly one Output node");
            }
        }

        // Transitions.
        std::unordered_set<Uuid> transitionIds;
        for (const auto &tr : def.transitions) {
            if (!tr.id || !transitionIds.insert(tr.id).second) {
                PushDiag(res, "transition requires a unique non-empty id", {}, {}, tr.id);
                continue;
            }
            const auto toIt = stateById.find(tr.to);
            if (toIt == stateById.end()) {
                PushDiag(res, "transition destination state does not exist", {}, {}, tr.id);
                continue;
            }
            const Uuid machine = tr.ownerMachine ? tr.ownerMachine : toIt->second->ownerMachine;
            if (toIt->second->ownerMachine != machine) {
                PushDiag(res, "transition destination belongs to a different state machine", {}, tr.to, tr.id);
            }
            if (!tr.fromAnyState) {
                const auto fromIt = stateById.find(tr.from);
                if (fromIt == stateById.end()) {
                    PushDiag(res, "transition source state does not exist", {}, tr.from, tr.id);
                } else {
                    if (fromIt->second->ownerMachine != machine) {
                        PushDiag(res, "transition source belongs to a different state machine", {}, tr.from, tr.id);
                    }
                    if (tr.from == tr.to) {
                        PushDiag(res, "self-transition is disallowed", {}, tr.from, tr.id);
                    }
                }
            }
            if (!std::isfinite(tr.duration) || tr.duration < 0.f) {
                PushDiag(res, "transition duration must be finite and non-negative", {}, {}, tr.id);
            }
            if (!IsValidGraphTransitionBlendMode(static_cast<uint32_t>(tr.blendMode))) {
                PushDiag(res, "invalid transition blend mode", {}, {}, tr.id);
            }
            if (!IsValidGraphTransitionCurve(static_cast<uint32_t>(tr.curve))) {
                PushDiag(res, "invalid transition curve", {}, {}, tr.id);
            }
            if (!IsValidGraphConditionCombine(static_cast<uint32_t>(tr.combine))) {
                PushDiag(res, "invalid transition condition combine mode", {}, {}, tr.id);
            }
            if (tr.timeSourceNode) {
                const auto nIt = nodeIndexById.find(tr.timeSourceNode);
                if (nIt == nodeIndexById.end() || def.nodes[nIt->second].kind != GraphNodeKind::Clip) {
                    PushDiag(res, "transition timeSourceNode must reference a Clip node", tr.timeSourceNode, {}, tr.id);
                }
            }
            if (tr.hasExitTime) {
                if (!std::isfinite(tr.exitTime) || tr.exitTime < 0.f || tr.exitTime > 1.f) {
                    PushDiag(res, "transition exitTime must be in [0, 1]", {}, {}, tr.id);
                }
            }
            if (tr.conditions.size() > kMaxConditions) {
                PushDiag(res, "transition exceeds max condition count", {}, {}, tr.id, GraphPin::Result, AnimationError::BudgetExceeded);
            }
            for (const auto &cond : tr.conditions) {
                if (!IsValidGraphComparison(static_cast<uint32_t>(cond.comparison))) {
                    PushDiag(res, "invalid condition comparison operator", {}, {}, tr.id);
                    continue;
                }
                const auto pIt = paramById.find(cond.parameter);
                if (pIt == paramById.end()) {
                    PushDiag(res, "condition references unknown parameter", {}, {}, tr.id);
                    continue;
                }
                const GraphParameterType pType = pIt->second->type;
                if (pType == GraphParameterType::Vec3) {
                    PushDiag(res, "Vec3 parameters cannot be used in scalar transition conditions", {}, {}, tr.id);
                } else if ((pType == GraphParameterType::Bool || pType == GraphParameterType::Trigger) &&
                           cond.comparison != GraphComparison::Equal && cond.comparison != GraphComparison::NotEqual) {
                    PushDiag(res, "Bool/Trigger condition only supports Equal or NotEqual", {}, {}, tr.id);
                }
                if (!ParamMatchesType(pType, cond.value)) {
                    PushDiag(res, "condition comparison value type does not match parameter type", {}, {}, tr.id);
                }
            }
        }

        // Executable required-input checks.
        if (executable) {
            auto hasInput = [&](uint32_t nodeIdx, GraphPin pin) {
                return inputPinSource.contains((static_cast<uint64_t>(nodeIdx) << 8u) | static_cast<uint64_t>(pin));
            };
            for (uint32_t i = 0; i < static_cast<uint32_t>(def.nodes.size()); ++i) {
                const auto &n = def.nodes[i];
                switch (n.kind) {
                case GraphNodeKind::Output:
                case GraphNodeKind::SaveCachedPose:
                    if (!hasInput(i, GraphPin::Pose)) {
                        PushDiag(res, "node requires Pose input connection", n.id, {}, {}, GraphPin::Pose);
                    }
                    break;
                case GraphNodeKind::Blend2:
                    if (!hasInput(i, GraphPin::PoseA)) {
                        PushDiag(res, "Blend2 requires PoseA connection", n.id, {}, {}, GraphPin::PoseA);
                    }
                    if (!hasInput(i, GraphPin::PoseB)) {
                        PushDiag(res, "Blend2 requires PoseB connection", n.id, {}, {}, GraphPin::PoseB);
                    }
                    break;
                case GraphNodeKind::LayeredBoneBlend:
                    if (!hasInput(i, GraphPin::BasePose)) {
                        PushDiag(res, "LayeredBoneBlend requires BasePose connection", n.id, {}, {}, GraphPin::BasePose);
                    }
                    if (!hasInput(i, GraphPin::BlendPose)) {
                        PushDiag(res, "LayeredBoneBlend requires BlendPose connection", n.id, {}, {}, GraphPin::BlendPose);
                    }
                    break;
                case GraphNodeKind::AdditiveBlend:
                    if (!hasInput(i, GraphPin::BasePose)) {
                        PushDiag(res, "AdditiveBlend requires BasePose connection", n.id, {}, {}, GraphPin::BasePose);
                    }
                    if (!hasInput(i, GraphPin::AdditivePose)) {
                        PushDiag(res, "AdditiveBlend requires AdditivePose connection", n.id, {}, {}, GraphPin::AdditivePose);
                    }
                    break;
                default:
                    break;
                }
            }
        }

        // Cycle detection across pose DAG (links + cache edges + state machine -> state outputs).
        std::vector<uint8_t> color(def.nodes.size(), 0); // 0=white, 1=gray, 2=black
        std::vector<uint32_t> stackNode;
        std::vector<size_t>   stackEdge;
        bool                  foundCycle = false;

        for (uint32_t start = 0; start < static_cast<uint32_t>(def.nodes.size()) && !foundCycle; ++start) {
            if (color[start] != 0) {
                continue;
            }
            color[start] = 1;
            stackNode.push_back(start);
            stackEdge.push_back(0);
            while (!stackNode.empty()) {
                const uint32_t u = stackNode.back();
                size_t        &e = stackEdge.back();
                if (e < deps[u].size()) {
                    const uint32_t v = deps[u][e++];
                    if (color[v] == 1) {
                        PushDiag(res, "cycle detected in pose/cache/state-machine graph", def.nodes[u].id, {}, {}, GraphPin::Result,
                                 AnimationError::CycleDetected);
                        foundCycle = true;
                        break;
                    }
                    if (color[v] == 0) {
                        color[v] = 1;
                        stackNode.push_back(v);
                        stackEdge.push_back(0);
                    }
                } else {
                    color[u] = 2;
                    stackNode.pop_back();
                    stackEdge.pop_back();
                }
            }
        }

        return res;
    }

    GraphValidation ValidateGraphSource(const GraphSource &source, GraphValidationMode mode)
    {
        GraphValidation res = ValidateGraph(source.definition, mode);
        if (!std::isfinite(source.editor.panX) || !std::isfinite(source.editor.panY) || !std::isfinite(source.editor.zoom) ||
            source.editor.zoom <= 0.f) {
            PushDiag(res, "editor viewport transform must be finite with positive zoom");
        }
        for (const auto &np : source.editor.nodes) {
            if (!std::isfinite(np.x) || !std::isfinite(np.y)) {
                PushDiag(res, "editor node coordinates must be finite", np.node);
            }
        }
        return res;
    }

    GraphValidation CompileGraphDefinition(const GraphDefinition &definition, CookedGraph &out)
    {
        GraphValidation res = ValidateGraph(definition, GraphValidationMode::Executable);
        if (!res) {
            return res;
        }

        CookedGraph compiled;
        compiled.definition         = definition;
        compiled.definition.version = GRAPH_VERSION;

        // Canonicalize collections by UUID so compilation output is invariant to author ordering.
        auto cmpUuid = [](const Uuid &a, const Uuid &b) { return a.ToString() < b.ToString(); };
        std::stable_sort(compiled.definition.nodes.begin(), compiled.definition.nodes.end(),
                         [&](const auto &a, const auto &b) { return cmpUuid(a.id, b.id); });
        std::stable_sort(compiled.definition.links.begin(), compiled.definition.links.end(), [&](const auto &a, const auto &b) {
            if (a.toNode != b.toNode) { return cmpUuid(a.toNode, b.toNode); }
            if (a.toPin != b.toPin)   { return static_cast<uint8_t>(a.toPin) < static_cast<uint8_t>(b.toPin); }
            return cmpUuid(a.fromNode, b.fromNode);
        });
        std::stable_sort(compiled.definition.states.begin(), compiled.definition.states.end(),
                         [&](const auto &a, const auto &b) { return cmpUuid(a.id, b.id); });
        std::stable_sort(compiled.definition.parameters.begin(), compiled.definition.parameters.end(),
                         [&](const auto &a, const auto &b) { return cmpUuid(a.id, b.id); });
        std::stable_sort(compiled.definition.boneMasks.begin(), compiled.definition.boneMasks.end(),
                         [&](const auto &a, const auto &b) { return cmpUuid(a.id, b.id); });

        // Clamp blend alphas and canonicalize transition order (priority desc, id asc).
        for (auto &n : compiled.definition.nodes) {
            if (n.kind == GraphNodeKind::Blend2 || n.kind == GraphNodeKind::LayeredBoneBlend || n.kind == GraphNodeKind::AdditiveBlend) {
                n.alpha = std::clamp(n.alpha, 0.f, 1.f);
            }
        }
        std::stable_sort(compiled.definition.transitions.begin(), compiled.definition.transitions.end(), [](const auto &a, const auto &b) {
            if (a.priority != b.priority) {
                return a.priority > b.priority;
            }
            return a.id.ToString() < b.id.ToString();
        });

        // Topological sort (inputs before consumers).
        const uint32_t                            nCount = static_cast<uint32_t>(compiled.definition.nodes.size());
        std::unordered_map<Uuid, uint32_t>        nodeIndex;
        std::unordered_map<std::string, uint32_t> cacheIndex;
        for (uint32_t i = 0; i < nCount; ++i) {
            nodeIndex.emplace(compiled.definition.nodes[i].id, i);
            if (compiled.definition.nodes[i].kind == GraphNodeKind::SaveCachedPose) {
                cacheIndex.emplace(compiled.definition.nodes[i].cacheName, i);
            }
        }

        std::vector<std::vector<uint32_t>> prereqs(nCount);
        for (const auto &link : compiled.definition.links) {
            const auto toIt   = nodeIndex.find(link.toNode);
            const auto fromIt = nodeIndex.find(link.fromNode);
            if (toIt != nodeIndex.end() && fromIt != nodeIndex.end()) {
                prereqs[toIt->second].push_back(fromIt->second);
            }
        }
        for (uint32_t i = 0; i < nCount; ++i) {
            if (compiled.definition.nodes[i].kind == GraphNodeKind::UseCachedPose) {
                const auto it = cacheIndex.find(compiled.definition.nodes[i].cacheName);
                if (it != cacheIndex.end()) {
                    prereqs[i].push_back(it->second);
                }
            }
        }
        for (const auto &st : compiled.definition.states) {
            if (st.ownerMachine && st.output) {
                const auto mIt = nodeIndex.find(st.ownerMachine);
                const auto oIt = nodeIndex.find(st.output);
                if (mIt != nodeIndex.end() && oIt != nodeIndex.end()) {
                    prereqs[mIt->second].push_back(oIt->second);
                }
            }
        }
        for (auto &p : prereqs) {
            std::sort(p.begin(), p.end());
            p.erase(std::unique(p.begin(), p.end()), p.end());
        }

        std::vector<uint8_t> visited(nCount, 0);
        compiled.topologicalNodes.reserve(nCount);
        auto dfs = [&](auto &self, uint32_t u) -> void {
            if (visited[u]) {
                return;
            }
            visited[u] = 1;
            for (const uint32_t p : prereqs[u]) {
                self(self, p);
            }
            compiled.topologicalNodes.push_back(u);
        };
        for (uint32_t i = 0; i < nCount; ++i) {
            dfs(dfs, i);
        }

        // Collect unique asset dependencies (skeleton + clips), sorted deterministically.
        std::unordered_set<Uuid> seenDeps;
        auto addDep = [&](const Uuid &id) {
            if (id && seenDeps.insert(id).second) {
                compiled.dependencies.push_back(id);
            }
        };
        addDep(compiled.definition.skeleton);
        for (const auto &n : compiled.definition.nodes) {
            if (n.kind == GraphNodeKind::Clip) {
                addDep(n.clip);
            } else if (n.kind == GraphNodeKind::BlendSpace1D || n.kind == GraphNodeKind::BlendSpace2D) {
                for (const auto &s : n.samples) {
                    addDep(s.clip);
                }
            }
        }
        std::sort(compiled.dependencies.begin(), compiled.dependencies.end(), cmpUuid);

        out = std::move(compiled);
        return res;
    }

} // namespace sky::animation
