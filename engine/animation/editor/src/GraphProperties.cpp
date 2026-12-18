#include "animation/editor/GraphProperties.h"

#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>

#include <cmath>
#include <unordered_map>

namespace sky::animation::editor {
    void RegisterGraphProperties()
    {
        auto *context = SerializationContext::Get();
        context->Register<GraphParameterType>("GraphParameterType")
            .EnumRange(GraphParameterType::Bool, GraphParameterType::END)
            .Enum(GraphParameterType::Bool, "Bool")
            .Enum(GraphParameterType::Int, "Int")
            .Enum(GraphParameterType::Float, "Float")
            .Enum(GraphParameterType::Trigger, "Trigger")
            .Enum(GraphParameterType::Vec3, "Vec3");
        context->Register<GraphComparison>("GraphComparison")
            .EnumRange(GraphComparison::Equal, GraphComparison::END)
            .Enum(GraphComparison::Equal, "Equal")
            .Enum(GraphComparison::NotEqual, "NotEqual")
            .Enum(GraphComparison::Less, "Less")
            .Enum(GraphComparison::LessEqual, "LessEqual")
            .Enum(GraphComparison::Greater, "Greater")
            .Enum(GraphComparison::GreaterEqual, "GreaterEqual");
        context->Register<ParameterProperties>("GraphParameterDefaults")
            .Member<&ParameterProperties::id>("id")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("GraphParameter")))
            .Property(CommonPropertyKey::READONLY, Any(true))
            .Member<&ParameterProperties::name>("name")
            .Member<&ParameterProperties::type>("type")
            .Member<&ParameterProperties::booleanDefault>("booleanDefault")
            .Member<&ParameterProperties::floatDefault>("floatDefault");
        context->Register<ConditionProperties>("GraphConditionSettings")
            .Member<&ConditionProperties::parameter>("parameter")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("GraphParameter")))
            .Member<&ConditionProperties::comparison>("comparison")
            .Member<&ConditionProperties::type>("type")
            .Member<&ConditionProperties::booleanValue>("booleanValue")
            .Member<&ConditionProperties::floatValue>("floatValue");
        context->Register<StateProperties>("GraphStateSettings")
            .Member<&StateProperties::id>("id")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("GraphState")))
            .Property(CommonPropertyKey::READONLY, Any(true))
            .Member<&StateProperties::name>("name")
            .Member<&StateProperties::output>("output")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("GraphNode")));
        context->Register<TransitionProperties>("GraphTransitionSettings")
            .Member<&TransitionProperties::id>("id")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("GraphTransition")))
            .Property(CommonPropertyKey::READONLY, Any(true))
            .Member<&TransitionProperties::from>("from")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("GraphState")))
            .Member<&TransitionProperties::to>("to")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("GraphState")))
            .Member<&TransitionProperties::conditions>("conditions")
            .Member<&TransitionProperties::priority>("priority")
            .Member<&TransitionProperties::duration>("duration")
            .Member<&TransitionProperties::hasExitTime>("hasExitTime")
            .Member<&TransitionProperties::timeSourceNode>("timeSourceNode")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("GraphNode")))
            .Member<&TransitionProperties::exitTime>("exitTime")
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.f))
            .Property(CommonPropertyKey::RANGE_MAX, Any(1.f));
        context->Register<GraphProperties>("GraphSettings")
            .Member<&GraphProperties::skeleton>("skeleton")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("AuroraSkeleton")))
            .Member<&GraphProperties::output>("output")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("GraphNode")))
            .Member<&GraphProperties::entryState>("entryState")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("GraphState")))
            .Member<&GraphProperties::parameters>("parameters")
            .Member<&GraphProperties::states>("states")
            .Member<&GraphProperties::transitions>("transitions");
        context->Register<ClipNodeProperties>("GraphClipNodeSettings")
            .Member<&ClipNodeProperties::clip>("clip")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("AnimationClip")))
            .Member<&ClipNodeProperties::loop>("loop")
            .Member<&ClipNodeProperties::rate>("rate");
        context->Register<BlendNodeProperties>("GraphBlendNodeSettings")
            .Member<&BlendNodeProperties::alpha>("alpha")
            .Property(CommonPropertyKey::RANGE_MIN, Any(0.f))
            .Property(CommonPropertyKey::RANGE_MAX, Any(1.f))
            .Member<&BlendNodeProperties::alphaParameter>("alphaParameter")
            .Property(CommonPropertyKey::ASSET_TYPE, Any(std::string("GraphParameter")));
    }
    GraphProperties ReadGraphProperties(const GraphDefinition &graph)
    {
        Uuid primaryEntry;
        for (const auto &n : graph.nodes) {
            if (n.kind == GraphNodeKind::StateMachine) {
                primaryEntry = n.entryState;
                break;
            }
        }
        GraphProperties result{graph.skeleton, graph.output, primaryEntry};
        for (const auto &p : graph.parameters) {
            const bool  bDef = std::holds_alternative<bool>(p.defaultValue) ? std::get<bool>(p.defaultValue) : false;
            const float fDef = std::holds_alternative<float>(p.defaultValue)     ? std::get<float>(p.defaultValue)
                               : std::holds_alternative<int32_t>(p.defaultValue) ? static_cast<float>(std::get<int32_t>(p.defaultValue))
                                                                                 : 0.f;
            result.parameters.push_back({p.id, p.name, p.type, bDef, fDef});
        }
        for (const auto &s : graph.states)
            result.states.push_back({s.id, s.name, s.output});
        for (const auto &t : graph.transitions) {
            TransitionProperties next{t.id, t.from, t.to, {}, t.priority, t.duration, t.hasExitTime, t.timeSourceNode, t.exitTime};
            for (const auto &c : t.conditions) {
                GraphParameterType cType = GraphParameterType::Float;
                bool               bVal  = false;
                float              fVal  = 0.f;
                if (const auto *b = std::get_if<bool>(&c.value)) {
                    cType = GraphParameterType::Bool;
                    bVal  = *b;
                } else if (const auto *iv = std::get_if<int32_t>(&c.value)) {
                    cType = GraphParameterType::Int;
                    fVal  = static_cast<float>(*iv);
                } else if (const auto *fv = std::get_if<float>(&c.value)) {
                    cType = GraphParameterType::Float;
                    fVal  = *fv;
                } else if (std::holds_alternative<Vector3>(c.value)) {
                    cType = GraphParameterType::Vec3;
                }
                next.conditions.push_back({c.parameter, c.comparison, cType, bVal, fVal});
            }
            result.transitions.push_back(std::move(next));
        }
        return result;
    }
    void WriteGraphProperties(const GraphProperties &properties, GraphDefinition &graph)
    {
        // Preserve Graph v3 fields not represented in GraphProperties by merging by UUID.
        std::unordered_map<Uuid, GraphParameter>  prevParams;
        std::unordered_map<Uuid, GraphState>      prevStates;
        std::unordered_map<Uuid, GraphTransition> prevTransitions;
        for (const auto &p : graph.parameters) {
            prevParams.emplace(p.id, p);
        }
        for (const auto &s : graph.states) {
            prevStates.emplace(s.id, s);
        }
        for (const auto &t : graph.transitions) {
            prevTransitions.emplace(t.id, t);
        }

        graph.skeleton = properties.skeleton;
        graph.output   = properties.output;
        Uuid primaryMachine;
        for (auto &n : graph.nodes) {
            if (n.kind == GraphNodeKind::StateMachine) {
                n.entryState   = properties.entryState;
                primaryMachine = n.id;
                break;
            }
        }
        graph.parameters.clear();
        graph.states.clear();
        graph.transitions.clear();

        for (const auto &p : properties.parameters) {
            AnimationParam defVal = 0.f;
            if (p.type == GraphParameterType::Bool || p.type == GraphParameterType::Trigger) {
                defVal = p.booleanDefault;
            } else if (p.type == GraphParameterType::Int) {
                defVal = static_cast<int32_t>(std::lround(p.floatDefault));
            } else if (p.type == GraphParameterType::Vec3) {
                const auto it = prevParams.find(p.id);
                defVal        = (it != prevParams.end() && std::holds_alternative<Vector3>(it->second.defaultValue))
                                    ? it->second.defaultValue
                                    : AnimationParam(VEC3_ZERO);
            } else {
                defVal = p.floatDefault;
            }
            graph.parameters.push_back({p.id, p.name, p.type, defVal});
        }
        for (const auto &s : properties.states) {
            GraphState st;
            if (const auto it = prevStates.find(s.id); it != prevStates.end()) {
                st = it->second;
            }
            st.id     = s.id;
            st.name   = s.name;
            st.output = s.output;
            if (!st.ownerMachine) {
                st.ownerMachine = primaryMachine;
            }
            graph.states.push_back(std::move(st));
        }
        for (const auto &t : properties.transitions) {
            GraphTransition next;
            if (const auto it = prevTransitions.find(t.id); it != prevTransitions.end()) {
                next = it->second;
            }
            next.id             = t.id;
            next.from           = t.from;
            next.to             = t.to;
            if (!next.ownerMachine) {
                next.ownerMachine = primaryMachine;
            }
            next.priority       = t.priority;
            next.duration       = t.duration;
            next.hasExitTime    = t.hasExitTime;
            next.timeSourceNode = t.timeSourceNode;
            next.exitTime       = t.exitTime;
            next.conditions.clear();
            for (const auto &c : t.conditions) {
                AnimationParam cv = c.floatValue;
                if (c.type == GraphParameterType::Bool || c.type == GraphParameterType::Trigger) {
                    cv = c.booleanValue;
                } else if (c.type == GraphParameterType::Int) {
                    cv = static_cast<int32_t>(std::lround(c.floatValue));
                }
                next.conditions.push_back({c.parameter, c.comparison, cv});
            }
            graph.transitions.push_back(std::move(next));
        }
    }
} // namespace sky::animation::editor
