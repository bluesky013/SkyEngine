#include "CompiledProgramInternal.h"

#include <animation/core/AnimationMath.h>
#include <animation/core/AnimationPose.h>
#include <animation/rig/IkSolvers.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace sky::animation {

    namespace {
        struct ClipRuntimeClock {
            float  time        = 0.f;
            double elapsed     = 0.0;
            bool   active      = false;
            bool   atStartZero = true;
        };

        struct MachineRuntimeState {
            uint32_t               activeState      = 0;
            uint32_t               destState        = kInvalidCompiledIdx;
            uint32_t               activeTransition = kInvalidCompiledIdx;
            float                  fadeElapsed      = 0.f;
            float                  fadeDuration     = 0.f;
            bool                   inertialActive   = false;
            float                  inertialElapsed  = 0.f;
            float                  inertialDuration = 0.f;
            bool                   captureInertial  = false;
            std::vector<Transform> lastOutputPose;
            std::vector<Transform> inertialDeltaPose;
        };

        struct MontageSlotRuntime {
            bool            active   = false;
            AnimClipPtr     clip;
            BoundClipLayout layout;
            float           time     = 0.f;
            float           blendIn  = 0.1f;
            float           blendOut = 0.15f;
            float           playRate = 1.f;
        };

        template <typename T>
        bool CompareOrdered(T a, T b, GraphComparison cmp) noexcept
        {
            switch (cmp) {
            case GraphComparison::Equal:        return a == b;
            case GraphComparison::NotEqual:     return a != b;
            case GraphComparison::Less:         return a < b;
            case GraphComparison::LessEqual:    return a <= b;
            case GraphComparison::Greater:      return a > b;
            case GraphComparison::GreaterEqual: return a >= b;
            case GraphComparison::END:          break;
            }
            return false;
        }

        bool EvaluateCondition(const CompiledCondition &cond, const std::vector<AnimationParam> &params) noexcept
        {
            if (cond.paramIdx >= params.size()) {
                return false;
            }
            const auto &curr = params[cond.paramIdx];
            if (curr.index() != cond.value.index()) {
                return false;
            }
            if (std::holds_alternative<bool>(curr)) {
                const bool eq = std::get<bool>(curr) == std::get<bool>(cond.value);
                return cond.comparison == GraphComparison::Equal ? eq : !eq;
            }
            if (std::holds_alternative<int32_t>(curr)) {
                return CompareOrdered(std::get<int32_t>(curr), std::get<int32_t>(cond.value), cond.comparison);
            }
            if (std::holds_alternative<float>(curr)) {
                return CompareOrdered(std::get<float>(curr), std::get<float>(cond.value), cond.comparison);
            }
            return false;
        }

        struct BlendSpaceWeights {
            std::array<uint32_t, 3> idx{0, 0, 0};
            std::array<float, 3>    weight{0.f, 0.f, 0.f};
            uint32_t                count = 0;
        };

        BlendSpaceWeights ComputeBlendSpaceWeights(const CompiledNode                  &node,
                                                   const CompiledAnimationProgram::Impl &prog,
                                                   float                                xVal,
                                                   float                                yVal) noexcept
        {
            BlendSpaceWeights res;
            if (node.clipCount == 0) {
                return res;
            }
            if (node.kind == GraphNodeKind::BlendSpace1D) {
                uint32_t leftIdx = 0, rightIdx = 0, minIdx = 0, maxIdx = 0;
                float    bestL = -std::numeric_limits<float>::infinity();
                float    bestR = std::numeric_limits<float>::infinity();
                for (uint32_t c = 0; c < node.clipCount; ++c) {
                    const float sx = prog.clips[node.clipStart + c].x;
                    if (sx < prog.clips[node.clipStart + minIdx].x) { minIdx = c; }
                    if (sx > prog.clips[node.clipStart + maxIdx].x) { maxIdx = c; }
                    if (sx <= xVal && sx >= bestL) { bestL = sx; leftIdx = c; }
                    if (sx >= xVal && sx <= bestR) { bestR = sx; rightIdx = c; }
                }
                if (!std::isfinite(bestL)) { leftIdx = rightIdx = minIdx; }
                else if (!std::isfinite(bestR)) { leftIdx = rightIdx = maxIdx; }
                if (leftIdx == rightIdx) {
                    res.idx[0] = leftIdx; res.weight[0] = 1.f; res.count = 1;
                } else {
                    const float span = prog.clips[node.clipStart + rightIdx].x - prog.clips[node.clipStart + leftIdx].x;
                    const float wB   = span > 1e-6f ? std::clamp((xVal - prog.clips[node.clipStart + leftIdx].x) / span, 0.f, 1.f) : 0.f;
                    res.idx[0] = leftIdx;  res.weight[0] = 1.f - wB;
                    res.idx[1] = rightIdx; res.weight[1] = wB;
                    res.count  = 2;
                }
                return res;
            }

            const uint32_t       kPick = std::min<uint32_t>(3u, node.clipCount);
            std::array<float, 3> bestDist{std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(),
                                          std::numeric_limits<float>::infinity()};
            for (uint32_t c = 0; c < node.clipCount; ++c) {
                const float dx = prog.clips[node.clipStart + c].x - xVal;
                const float dy = prog.clips[node.clipStart + c].y - yVal;
                const float d  = std::sqrt(dx * dx + dy * dy);
                for (uint32_t k = 0; k < kPick; ++k) {
                    if (d < bestDist[k]) {
                        for (uint32_t s = kPick - 1; s > k; --s) {
                            bestDist[s] = bestDist[s - 1];
                            res.idx[s]  = res.idx[s - 1];
                        }
                        bestDist[k] = d;
                        res.idx[k]  = c;
                        break;
                    }
                }
            }
            if (bestDist[0] < 1e-5f || !std::isfinite(bestDist[0])) {
                res.weight[0] = 1.f;
                res.count     = 1;
                return res;
            }
            float totalW = 0.f;
            for (uint32_t k = 0; k < kPick; ++k) {
                if (std::isfinite(bestDist[k])) {
                    res.weight[k] = 1.f / (bestDist[k] * bestDist[k] + 1e-6f);
                    totalW += res.weight[k];
                    ++res.count;
                }
            }
            if (totalW > 1e-6f) {
                for (uint32_t k = 0; k < res.count; ++k) {
                    res.weight[k] /= totalW;
                }
            } else {
                res.weight[0] = 1.f;
                res.count     = 1;
            }
            return res;
        }
    } // namespace

    void AnimationWorkerScratch::Reserve(size_t maxBones)
    {
        if (models.capacity() < maxBones)    { models.reserve(maxBones); }
        if (tempPoseA.capacity() < maxBones) { tempPoseA.reserve(maxBones); }
        if (tempPoseB.capacity() < maxBones) { tempPoseB.reserve(maxBones); }
    }

    struct AnimationInstanceWorkspace::Impl {
        std::shared_ptr<const CompiledAnimationProgram> program;
        size_t                                          numBones   = 0;
        bool                                            playing    = true;
        float                                           playRate   = 1.f;
        uint32_t                                        tickStamp  = 1;
        uint32_t                                        evalStamp  = 1;
        uint32_t                                        resetStamp = 1;

        std::vector<AnimationParam>      parameters;
        std::vector<ClipRuntimeClock>    clipClocks;
        std::vector<uint32_t>            nodeActiveStamp;
        std::vector<uint32_t>            nodeEvalStamp;
        std::vector<uint32_t>            nodeResetStamp;
        std::vector<MachineRuntimeState> machineStates;
        std::vector<MontageSlotRuntime>  slotStates;
        std::vector<float>               syncGroupPhase;

        std::vector<Transform> posePool;
        std::vector<Transform> finalLocalPose;
        AnimEventQueue         eventQueue;
        Transform              lastRootDelta;

        std::span<Transform> NodePoseSpan(uint32_t nodeIdx) noexcept
        {
            return std::span<Transform>(posePool.data() + static_cast<size_t>(nodeIdx) * numBones, numBones);
        }

        float ReadFloatParam(uint32_t paramIdx, float fallback) const noexcept
        {
            return (paramIdx < parameters.size() && std::holds_alternative<float>(parameters[paramIdx])) ? std::get<float>(parameters[paramIdx])
                                                                                                         : fallback;
        }

        Vector3 ReadVec3Param(uint32_t paramIdx, const Vector3 &fallback) const noexcept
        {
            return (paramIdx < parameters.size() && std::holds_alternative<Vector3>(parameters[paramIdx])) ? std::get<Vector3>(parameters[paramIdx])
                                                                                                           : fallback;
        }

        AnimationStatus EvaluateInputOrRef(uint32_t inputIdx, std::span<Transform> outSpan, AnimationWorkerScratch &scratch)
        {
            if (inputIdx != kInvalidCompiledIdx) {
                if (const auto s = EvaluateNode(inputIdx, scratch); !s) {
                    return s;
                }
                const auto span = NodePoseSpan(inputIdx);
                std::copy(span.begin(), span.end(), outSpan.begin());
            } else {
                const auto &refPose = program->GetImpl().skeleton->GetRefPos()->transforms;
                std::copy(refPose.begin(), refPose.end(), outSpan.begin());
            }
            return AnimationStatus::Ok();
        }

        void AccumulateRootDelta(const AnimationClip &clip, float prevTime, float curTime, bool wrapped, float weight)
        {
            const auto &prog = program->GetImpl();
            if (prog.locomotionRootBone == INVALID_BONE_ID || weight <= ANIM_BLEND_WEIGHT_THRESHOLD) {
                return;
            }
            const Transform d = clip.ExtractRootDelta(*prog.skeleton, prog.locomotionRootBone, prevTime, curTime, wrapped);
            lastRootDelta.translation = lastRootDelta.translation + d.translation * weight;
            lastRootDelta.rotation    = lastRootDelta.rotation * SlerpShortest(Quaternion{1.f, 0.f, 0.f, 0.f}, d.rotation, weight);
            lastRootDelta.rotation.Normalize();
        }

        void ResetSubtreeClocks(uint32_t nodeIdx, bool skipActiveCaches = false)
        {
            if (++resetStamp == 0) {
                std::fill(nodeResetStamp.begin(), nodeResetStamp.end(), 0);
                resetStamp = 1;
            }
            ResetSubtreeClocksImpl(nodeIdx, skipActiveCaches);
        }

        void ResetSubtreeClocksImpl(uint32_t nodeIdx, bool skipActiveCaches)
        {
            const auto &prog = program->GetImpl();
            if (nodeIdx >= prog.nodes.size() || nodeResetStamp[nodeIdx] == resetStamp) {
                return;
            }
            nodeResetStamp[nodeIdx] = resetStamp;
            const auto &node        = prog.nodes[nodeIdx];
            for (uint32_t c = 0; c < node.clipCount; ++c) {
                clipClocks[node.clipStart + c] = {};
            }
            if (node.inputA != kInvalidCompiledIdx) { ResetSubtreeClocksImpl(node.inputA, skipActiveCaches); }
            if (node.inputB != kInvalidCompiledIdx) { ResetSubtreeClocksImpl(node.inputB, skipActiveCaches); }
            if (node.kind == GraphNodeKind::UseCachedPose && node.cacheSource != kInvalidCompiledIdx &&
                (!skipActiveCaches || nodeActiveStamp[node.cacheSource] != tickStamp)) {
                ResetSubtreeClocksImpl(node.cacheSource, skipActiveCaches);
            }
            if (node.kind == GraphNodeKind::StateMachine && node.machineIdx < machineStates.size()) {
                auto       &ms = machineStates[node.machineIdx];
                const auto &mc = prog.machines[node.machineIdx];
                ms.activeState      = mc.entryState;
                ms.destState        = kInvalidCompiledIdx;
                ms.activeTransition = kInvalidCompiledIdx;
                ms.fadeElapsed      = 0.f;
                ms.fadeDuration     = 0.f;
                ms.inertialActive   = false;
                ms.captureInertial  = false;
                if (ms.activeState < mc.states.size()) {
                    ResetSubtreeClocksImpl(mc.states[ms.activeState].outputNode, skipActiveCaches);
                }
            }
        }

        void TickNodeTree(uint32_t nodeIdx, float dt, float weight)
        {
            const auto &prog = program->GetImpl();
            if (nodeIdx >= prog.nodes.size() || nodeActiveStamp[nodeIdx] == tickStamp) {
                return;
            }
            nodeActiveStamp[nodeIdx] = tickStamp;
            const auto &node         = prog.nodes[nodeIdx];

            if (node.kind == GraphNodeKind::Clip && node.clipCount == 1) {
                const auto &binding = prog.clips[node.clipStart];
                auto       &clk     = clipClocks[node.clipStart];
                clk.active          = true;
                const float dur     = binding.clip->GetDuration();
                if (dt > 0.f && dur > 0.f && node.playRate > 0.f) {
                    const float  prevTime = clk.time;
                    const double step     = static_cast<double>(dt) * static_cast<double>(node.playRate);
                    clk.elapsed += step;
                    const double raw        = static_cast<double>(clk.time) + step;
                    bool         loopedWrap = node.loop && (raw >= static_cast<double>(dur));
                    clk.time = node.loop ? static_cast<float>(std::fmod(raw, static_cast<double>(dur)))
                                         : std::min(dur, static_cast<float>(raw));
                    if (node.syncGroup < syncGroupPhase.size()) {
                        if (syncGroupPhase[node.syncGroup] < 0.f) {
                            syncGroupPhase[node.syncGroup] = clk.time / dur;
                        } else {
                            clk.time   = syncGroupPhase[node.syncGroup] * dur;
                            loopedWrap = node.loop && (clk.time < prevTime);
                        }
                    }
                    if (!binding.clip->GetEvents().empty() && weight > ANIM_BLEND_WEIGHT_THRESHOLD) {
                        CollectCrossedClipMarkers(binding.clip->GetEvents(), prevTime, clk.time, dur, loopedWrap, clk.atStartZero, weight, node.id,
                                                  eventQueue);
                    }
                    AccumulateRootDelta(*binding.clip, prevTime, clk.time, loopedWrap, weight);
                    clk.atStartZero = false;
                }
                return;
            }

            if ((node.kind == GraphNodeKind::BlendSpace1D || node.kind == GraphNodeKind::BlendSpace2D) && node.clipCount > 0) {
                const auto bs = ComputeBlendSpaceWeights(node, prog, ReadFloatParam(node.xParam, 0.f), ReadFloatParam(node.yParam, 0.f));
                float      masterPhase = (node.syncGroup < syncGroupPhase.size()) ? syncGroupPhase[node.syncGroup] : -1.f;
                for (uint32_t c = 0; c < node.clipCount; ++c) {
                    const auto &binding = prog.clips[node.clipStart + c];
                    auto       &clk     = clipClocks[node.clipStart + c];
                    clk.active          = true;
                    const float dur     = binding.clip->GetDuration();
                    const float effRate = binding.playRate * node.playRate;
                    if (dt > 0.f && dur > 0.f && effRate > 0.f) {
                        const float  prevTime = clk.time;
                        const double step     = static_cast<double>(dt) * static_cast<double>(effRate);
                        clk.elapsed += step;
                        const double raw     = static_cast<double>(clk.time) + step;
                        bool         wrapped = node.loop && raw >= static_cast<double>(dur);
                        clk.time = node.loop ? static_cast<float>(std::fmod(raw, static_cast<double>(dur)))
                                             : std::min(dur, static_cast<float>(raw));
                        if (masterPhase < 0.f && node.syncGroup < syncGroupPhase.size()) {
                            masterPhase                    = clk.time / dur;
                            syncGroupPhase[node.syncGroup] = masterPhase;
                        } else if (masterPhase >= 0.f) {
                            clk.time = masterPhase * dur;
                            wrapped  = node.loop && (clk.time < prevTime);
                        }
                        float sampleW = 0.f;
                        for (uint32_t k = 0; k < bs.count; ++k) {
                            if (bs.idx[k] == c) {
                                sampleW = bs.weight[k] * weight;
                                break;
                            }
                        }
                        if (sampleW > ANIM_BLEND_WEIGHT_THRESHOLD) {
                            if (!binding.clip->GetEvents().empty()) {
                                CollectCrossedClipMarkers(binding.clip->GetEvents(), prevTime, clk.time, dur, wrapped, clk.atStartZero, sampleW,
                                                          node.id, eventQueue);
                            }
                            AccumulateRootDelta(*binding.clip, prevTime, clk.time, wrapped, sampleW);
                        }
                        clk.atStartZero = false;
                    }
                }
                return;
            }

            if (node.kind == GraphNodeKind::StateMachine && node.machineIdx < prog.machines.size()) {
                TickStateMachine(node.machineIdx, dt, weight);
                return;
            }
            if (node.kind == GraphNodeKind::UseCachedPose && node.cacheSource != kInvalidCompiledIdx) {
                TickNodeTree(node.cacheSource, dt, weight);
                return;
            }
            if (node.kind == GraphNodeKind::Blend2) {
                const float alpha = std::clamp(ReadFloatParam(node.alphaParam, node.alpha), 0.f, 1.f);
                if (node.inputA != kInvalidCompiledIdx) { TickNodeTree(node.inputA, dt, weight * (1.f - alpha)); }
                if (node.inputB != kInvalidCompiledIdx) { TickNodeTree(node.inputB, dt, weight * alpha); }
                return;
            }
            if (node.kind == GraphNodeKind::LayeredBoneBlend || node.kind == GraphNodeKind::AdditiveBlend) {
                const float alpha = std::clamp(ReadFloatParam(node.alphaParam, node.alpha), 0.f, 1.f);
                if (node.inputA != kInvalidCompiledIdx) { TickNodeTree(node.inputA, dt, weight); }
                if (node.inputB != kInvalidCompiledIdx) { TickNodeTree(node.inputB, dt, weight * alpha); }
                return;
            }
            if (node.inputA != kInvalidCompiledIdx) { TickNodeTree(node.inputA, dt, weight); }
            if (node.inputB != kInvalidCompiledIdx) { TickNodeTree(node.inputB, dt, weight); }
        }

        void TickStateMachine(uint32_t machineIdx, float dt, float weight)
        {
            const auto &prog = program->GetImpl();
            const auto &mc   = prog.machines[machineIdx];
            auto       &ms   = machineStates[machineIdx];
            if (mc.states.empty()) {
                return;
            }

            auto canFire = [&](const CompiledTransition &tr) -> bool {
                if (!tr.fromAnyState && tr.fromState != ms.activeState) { return false; }
                if (tr.fromAnyState && tr.toState == ms.activeState)    { return false; }
                if (tr.hasExitTime) {
                    uint32_t clockNode = tr.timeNodeIdx;
                    if (clockNode == kInvalidCompiledIdx && ms.activeState < mc.states.size()) {
                        clockNode = mc.states[ms.activeState].outputNode;
                    }
                    if (clockNode < prog.nodes.size() && prog.nodes[clockNode].clipCount > 0) {
                        const auto  &cb   = prog.clips[prog.nodes[clockNode].clipStart];
                        const auto  &clk  = clipClocks[prog.nodes[clockNode].clipStart];
                        const float  dur  = cb.clip->GetDuration();
                        const double norm = dur > 0.f ? (clk.elapsed / static_cast<double>(dur)) : 1.0;
                        if (norm < static_cast<double>(tr.exitTime)) {
                            return false;
                        }
                    }
                }
                if (tr.conditions.empty()) {
                    return true;
                }
                if (tr.combine == GraphConditionCombine::Any) {
                    return std::any_of(tr.conditions.begin(), tr.conditions.end(),
                                       [&](const auto &c) { return EvaluateCondition(c, parameters); });
                }
                return std::all_of(tr.conditions.begin(), tr.conditions.end(),
                                   [&](const auto &c) { return EvaluateCondition(c, parameters); });
            };

            const bool inCrossfade = (ms.destState != kInvalidCompiledIdx);
            const bool allowStart =
                !inCrossfade || (ms.activeTransition < mc.transitions.size() && mc.transitions[ms.activeTransition].interruptible);

            if (allowStart && dt >= 0.f) {
                for (uint32_t tIdx = 0; tIdx < static_cast<uint32_t>(mc.transitions.size()); ++tIdx) {
                    const auto &tr = mc.transitions[tIdx];
                    if ((inCrossfade && tr.toState == ms.destState) || !canFire(tr)) {
                        continue;
                    }
                    for (const auto &c : tr.conditions) {
                        if (c.paramIdx < prog.parameters.size() && prog.parameters[c.paramIdx].type == GraphParameterType::Trigger) {
                            parameters[c.paramIdx] = false;
                        }
                    }
                    const uint32_t exitingState = inCrossfade ? ms.destState : ms.activeState;
                    if (exitingState < mc.states.size() && !mc.states[exitingState].exitEvent.Empty()) {
                        eventQueue.Push({AnimEventKind::StateExit, mc.states[exitingState].exitEvent, 0.f, weight,
                                         mc.states[exitingState].id, {}});
                    }
                    eventQueue.Push({AnimEventKind::TransitionStart, Name(mc.states[tr.toState].name.c_str()), 0.f, weight, tr.id, {}});
                    if (!mc.states[tr.toState].enterEvent.Empty()) {
                        eventQueue.Push({AnimEventKind::StateEnter, mc.states[tr.toState].enterEvent, 0.f, weight, mc.states[tr.toState].id, {}});
                    }

                    const bool useInertial = (tr.blendMode == GraphTransitionBlendMode::Inertialization) || inCrossfade;
                    ResetSubtreeClocks(mc.states[tr.toState].outputNode, !useInertial && tr.duration > 0.f);
                    if (tr.duration <= 0.f || useInertial) {
                        ms.activeState      = tr.toState;
                        ms.destState        = kInvalidCompiledIdx;
                        ms.activeTransition = kInvalidCompiledIdx;
                        ms.fadeElapsed      = 0.f;
                        ms.fadeDuration     = 0.f;
                        ms.inertialActive   = useInertial && tr.duration > 0.f;
                        ms.inertialElapsed  = 0.f;
                        ms.inertialDuration = tr.duration;
                        ms.captureInertial  = ms.inertialActive;
                    } else {
                        ms.destState        = tr.toState;
                        ms.activeTransition = tIdx;
                        ms.fadeElapsed      = 0.f;
                        ms.fadeDuration     = tr.duration;
                    }
                    break;
                }
            }

            if (ms.inertialActive && dt > 0.f) {
                ms.inertialElapsed += dt;
                if (ms.inertialElapsed >= ms.inertialDuration) {
                    ms.inertialActive  = false;
                    ms.captureInertial = false;
                }
            }

            if (ms.destState != kInvalidCompiledIdx) {
                const float remaining = std::max(0.f, ms.fadeDuration - ms.fadeElapsed);
                const float srcDt     = std::min(dt, remaining);
                ms.fadeElapsed += dt;
                const float alpha = ms.fadeDuration > 0.f ? std::clamp(ms.fadeElapsed / ms.fadeDuration, 0.f, 1.f) : 1.f;
                TickNodeTree(mc.states[ms.activeState].outputNode, srcDt, weight * (1.f - alpha));
                TickNodeTree(mc.states[ms.destState].outputNode, dt, weight * alpha);
                if (ms.fadeElapsed >= ms.fadeDuration) {
                    ms.activeState      = ms.destState;
                    ms.destState        = kInvalidCompiledIdx;
                    ms.activeTransition = kInvalidCompiledIdx;
                    ms.fadeElapsed      = 0.f;
                    ms.fadeDuration     = 0.f;
                }
            } else {
                TickNodeTree(mc.states[ms.activeState].outputNode, dt, weight);
            }
        }

        AnimationStatus EvaluateNode(uint32_t nodeIdx, AnimationWorkerScratch &scratch)
        {
            const auto &prog = program->GetImpl();
            if (nodeIdx >= prog.nodes.size()) {
                return AnimationStatus::Error(AnimationError::InvalidGraph, "node index out of range");
            }
            if (nodeEvalStamp[nodeIdx] == evalStamp) {
                return AnimationStatus::Ok();
            }
            nodeEvalStamp[nodeIdx] = evalStamp;

            const auto          &node    = prog.nodes[nodeIdx];
            const auto          &refPose = prog.skeleton->GetRefPos()->transforms;
            std::span<Transform> outSpan = NodePoseSpan(nodeIdx);

            switch (node.kind) {
            case GraphNodeKind::RefPose:
                std::copy(refPose.begin(), refPose.end(), outSpan.begin());
                return AnimationStatus::Ok();

            case GraphNodeKind::Clip: {
                const auto &binding = prog.clips[node.clipStart];
                return binding.clip->SampleBound(*prog.skeleton, binding.layout, clipClocks[node.clipStart].time, outSpan, nullptr,
                                                 &scratch.aclScratch);
            }

            case GraphNodeKind::BlendSpace1D:
            case GraphNodeKind::BlendSpace2D: {
                if (node.clipCount == 0) {
                    std::copy(refPose.begin(), refPose.end(), outSpan.begin());
                    return AnimationStatus::Ok();
                }
                const auto bs = ComputeBlendSpaceWeights(node, prog, ReadFloatParam(node.xParam, 0.f), ReadFloatParam(node.yParam, 0.f));
                float      accum = 0.f;
                scratch.tempPoseA.resize(numBones);
                for (uint32_t k = 0; k < bs.count; ++k) {
                    if (bs.weight[k] <= ANIM_BLEND_WEIGHT_THRESHOLD) {
                        continue;
                    }
                    const uint32_t ci = node.clipStart + bs.idx[k];
                    if (accum <= ANIM_BLEND_WEIGHT_THRESHOLD) {
                        if (const auto s = prog.clips[ci].clip->SampleBound(*prog.skeleton, prog.clips[ci].layout, clipClocks[ci].time, outSpan,
                                                                            nullptr, &scratch.aclScratch);
                            !s) {
                            return s;
                        }
                        accum = bs.weight[k];
                    } else {
                        if (const auto s = prog.clips[ci].clip->SampleBound(*prog.skeleton, prog.clips[ci].layout, clipClocks[ci].time,
                                                                            scratch.tempPoseA, nullptr, &scratch.aclScratch);
                            !s) {
                            return s;
                        }
                        accum += bs.weight[k];
                        const float blendFactor = bs.weight[k] / accum;
                        for (size_t b = 0; b < numBones; ++b) {
                            outSpan[b] = BlendTransformOverride(outSpan[b], scratch.tempPoseA[b], blendFactor);
                        }
                    }
                }
                if (accum <= ANIM_BLEND_WEIGHT_THRESHOLD) {
                    const uint32_t ci = node.clipStart + bs.idx[0];
                    return prog.clips[ci].clip->SampleBound(*prog.skeleton, prog.clips[ci].layout, clipClocks[ci].time, outSpan, nullptr,
                                                            &scratch.aclScratch);
                }
                return AnimationStatus::Ok();
            }

            case GraphNodeKind::Blend2: {
                if (const auto s = EvaluateNode(node.inputA, scratch); !s) { return s; }
                if (const auto s = EvaluateNode(node.inputB, scratch); !s) { return s; }
                const float alpha = std::clamp(ReadFloatParam(node.alphaParam, node.alpha), 0.f, 1.f);
                const auto  spanA = NodePoseSpan(node.inputA);
                const auto  spanB = NodePoseSpan(node.inputB);
                for (size_t b = 0; b < numBones; ++b) {
                    outSpan[b] = BlendTransformOverride(spanA[b], spanB[b], alpha);
                }
                return AnimationStatus::Ok();
            }

            case GraphNodeKind::LayeredBoneBlend:
            case GraphNodeKind::AdditiveBlend: {
                if (const auto s = EvaluateNode(node.inputA, scratch); !s) { return s; }
                if (const auto s = EvaluateNode(node.inputB, scratch); !s) { return s; }
                const float              alpha = std::clamp(ReadFloatParam(node.alphaParam, node.alpha), 0.f, 1.f);
                const auto               spanA = NodePoseSpan(node.inputA);
                const auto               spanB = NodePoseSpan(node.inputB);
                const AnimationBoneMask *mask =
                    (node.kind == GraphNodeKind::LayeredBoneBlend && node.boneMaskIdx < prog.boneMasks.size()) ? &prog.boneMasks[node.boneMaskIdx]
                                                                                                               : nullptr;
                std::copy(spanA.begin(), spanA.end(), outSpan.begin());
                if (node.blendMode == PoseBlendMode::MeshSpaceAdditive) {
                    ApplyMeshSpaceAdditive(*prog.skeleton, outSpan, spanB, refPose, alpha, mask, scratch);
                } else {
                    const bool isLocalAdditive =
                        (node.kind == GraphNodeKind::AdditiveBlend) || (node.blendMode == PoseBlendMode::LocalAdditive);
                    for (size_t b = 0; b < numBones; ++b) {
                        if (mask != nullptr && !mask->CheckBit(static_cast<uint32_t>(b))) {
                            continue;
                        }
                        if (isLocalAdditive) {
                            outSpan[b] = BlendTransformAdditiveLocal(outSpan[b], MakeAdditiveDeltaLocal(spanB[b], refPose[b]), alpha);
                        } else {
                            outSpan[b] = BlendTransformOverride(outSpan[b], spanB[b], alpha);
                        }
                    }
                }
                return AnimationStatus::Ok();
            }

            case GraphNodeKind::SaveCachedPose:
            case GraphNodeKind::Output:
                return EvaluateInputOrRef(node.inputA, outSpan, scratch);

            case GraphNodeKind::UseCachedPose:
                return EvaluateInputOrRef(node.cacheSource, outSpan, scratch);

            case GraphNodeKind::Slot: {
                if (const auto s = EvaluateInputOrRef(node.inputA, outSpan, scratch); !s) { return s; }
                if (node.montageSlot < slotStates.size() && slotStates[node.montageSlot].active && slotStates[node.montageSlot].clip) {
                    const auto &slot = slotStates[node.montageSlot];
                    const float dur  = slot.clip->GetDuration();
                    float       w    = 1.f;
                    if (slot.blendIn > 0.f && slot.time < slot.blendIn) {
                        w = std::clamp(slot.time / slot.blendIn, 0.f, 1.f);
                    }
                    if (slot.blendOut > 0.f && dur > 0.f && (dur - slot.time) < slot.blendOut) {
                        w = std::min(w, std::clamp((dur - slot.time) / slot.blendOut, 0.f, 1.f));
                    }
                    scratch.tempPoseA.resize(numBones);
                    if (const auto s =
                            slot.clip->SampleBound(*prog.skeleton, slot.layout, slot.time, scratch.tempPoseA, nullptr, &scratch.aclScratch);
                        !s) {
                        return s;
                    }
                    for (size_t b = 0; b < numBones; ++b) {
                        outSpan[b] = BlendTransformOverride(outSpan[b], scratch.tempPoseA[b], w);
                    }
                }
                return AnimationStatus::Ok();
            }

            case GraphNodeKind::ModifyBone: {
                if (const auto s = EvaluateInputOrRef(node.inputA, outSpan, scratch); !s) { return s; }
                const float w = std::clamp(ReadFloatParam(node.alphaParam, node.alpha > 0.f ? node.alpha : 1.f), 0.f, 1.f);
                if (node.boneA < numBones) {
                    outSpan[node.boneA] =
                        BlendTransformAdditiveLocal(outSpan[node.boneA], MakeAdditiveDeltaLocal(node.modifyDelta, Transform::GetIdentity()), w);
                }
                return AnimationStatus::Ok();
            }

            case GraphNodeKind::TwoBoneIK: {
                if (const auto s = EvaluateInputOrRef(node.inputA, outSpan, scratch); !s) { return s; }
                TwoBoneIkRequest req;
                req.rootBone       = node.boneA;
                req.midBone        = node.boneB;
                req.tipBone        = node.boneC;
                req.targetModelPos = ReadVec3Param(node.targetParam, node.targetPos);
                req.poleModelPos   = ReadVec3Param(node.poleParam, node.polePos);
                req.usePoleVector  = node.usePole;
                req.weight         = std::clamp(ReadFloatParam(node.alphaParam, node.alpha > 0.f ? node.alpha : 1.f), 0.f, 1.f);
                return SolveTwoBoneIK(*prog.skeleton, req, outSpan, scratch.models);
            }

            case GraphNodeKind::LookAt: {
                if (const auto s = EvaluateInputOrRef(node.inputA, outSpan, scratch); !s) { return s; }
                LookAtRequest req;
                req.bone           = node.boneA;
                req.targetModelPos = ReadVec3Param(node.targetParam, node.targetPos);
                req.forwardLocal   = node.forwardAxis;
                req.maxAngleRad    = node.maxAngleRad;
                req.weight         = std::clamp(ReadFloatParam(node.alphaParam, node.alpha > 0.f ? node.alpha : 1.f), 0.f, 1.f);
                return SolveLookAt(*prog.skeleton, req, outSpan, scratch.models);
            }

            case GraphNodeKind::FABRIK: {
                if (const auto s = EvaluateInputOrRef(node.inputA, outSpan, scratch); !s) { return s; }
                FabrikRequest req;
                req.chain          = node.fabrikChain;
                req.targetModelPos = ReadVec3Param(node.targetParam, node.targetPos);
                req.maxIterations  = node.maxIter;
                req.weight         = std::clamp(ReadFloatParam(node.alphaParam, node.alpha > 0.f ? node.alpha : 1.f), 0.f, 1.f);
                return SolveFABRIK(*prog.skeleton, req, outSpan, scratch.models);
            }

            case GraphNodeKind::StateMachine:
                return EvaluateStateMachine(node.machineIdx, outSpan, scratch);

            case GraphNodeKind::END:
                break;
            }
            return AnimationStatus::Error(AnimationError::InvalidGraph, "unsupported node kind");
        }

        AnimationStatus EvaluateStateMachine(uint32_t machineIdx, std::span<Transform> outSpan, AnimationWorkerScratch &scratch)
        {
            const auto &prog = program->GetImpl();
            if (machineIdx >= prog.machines.size()) {
                return AnimationStatus::Error(AnimationError::InvalidGraph, "invalid state machine index");
            }
            const auto &mc = prog.machines[machineIdx];
            auto       &ms = machineStates[machineIdx];
            if (mc.states.empty()) {
                const auto &refPose = prog.skeleton->GetRefPos()->transforms;
                std::copy(refPose.begin(), refPose.end(), outSpan.begin());
                return AnimationStatus::Ok();
            }

            const uint32_t srcNode = mc.states[ms.activeState].outputNode;
            if (const auto s = EvaluateNode(srcNode, scratch); !s) { return s; }
            const auto srcSpan = NodePoseSpan(srcNode);

            if (ms.destState != kInvalidCompiledIdx) {
                const uint32_t dstNode = mc.states[ms.destState].outputNode;
                if (const auto s = EvaluateNode(dstNode, scratch); !s) { return s; }
                const auto    dstSpan   = NodePoseSpan(dstNode);
                const float   rawAlpha  = ms.fadeDuration > 0.f ? std::clamp(ms.fadeElapsed / ms.fadeDuration, 0.f, 1.f) : 1.f;
                const uint8_t curveKind =
                    ms.activeTransition < mc.transitions.size() ? static_cast<uint8_t>(mc.transitions[ms.activeTransition].curve) : 0u;
                const float alpha = EvaluateEaseCurve(rawAlpha, curveKind);
                for (size_t b = 0; b < numBones; ++b) {
                    outSpan[b] = BlendTransformOverride(srcSpan[b], dstSpan[b], alpha);
                }
            } else {
                std::copy(srcSpan.begin(), srcSpan.end(), outSpan.begin());
                if (ms.inertialActive) {
                    if (ms.captureInertial) {
                        ms.captureInertial = false;
                        for (size_t b = 0; b < numBones; ++b) {
                            ms.inertialDeltaPose[b] = MakeAdditiveDeltaLocal(ms.lastOutputPose[b], outSpan[b]);
                        }
                    }
                    const float u     = ms.inertialDuration > 0.f ? std::clamp(ms.inertialElapsed / ms.inertialDuration, 0.f, 1.f) : 1.f;
                    const float decay = 1.f - (u * u * u * (u * (u * 6.f - 15.f) + 10.f));
                    for (size_t b = 0; b < numBones; ++b) {
                        outSpan[b] = BlendTransformAdditiveLocal(outSpan[b], ms.inertialDeltaPose[b], decay);
                    }
                }
            }

            std::copy(outSpan.begin(), outSpan.end(), ms.lastOutputPose.begin());
            return AnimationStatus::Ok();
        }

        void ApplyMeshSpaceAdditive(const Skeleton            &skel,
                                    std::span<Transform>       baseOut,
                                    std::span<const Transform> srcPose,
                                    std::span<const Transform> refPose,
                                    float                      alpha,
                                    const AnimationBoneMask   *mask,
                                    AnimationWorkerScratch    &scratch) const noexcept
        {
            if (alpha <= ANIM_BLEND_WEIGHT_THRESHOLD) {
                return;
            }
            scratch.tempPoseA.resize(numBones);
            const auto &order = skel.GetTopologicalOrder();
            for (const BoneIndex idx : order) {
                const Bone *b = skel.GetBoneByIndex(idx);
                scratch.tempPoseA[idx].rotation =
                    (b->parent == INVALID_BONE_ID) ? baseOut[idx].rotation : (scratch.tempPoseA[b->parent].rotation * baseOut[idx].rotation);
                scratch.tempPoseA[idx].rotation.Normalize();
            }
            for (const BoneIndex idx : order) {
                if (mask != nullptr && !mask->CheckBit(idx)) {
                    continue;
                }
                const Bone      *b        = skel.GetBoneByIndex(idx);
                const Transform  delta    = MakeAdditiveDeltaLocal(srcPose[idx], refPose[idx]);
                const Quaternion addRot   = NLerpShortest(Quaternion{1.f, 0.f, 0.f, 0.f}, delta.rotation, alpha);
                const Quaternion newModel = addRot * scratch.tempPoseA[idx].rotation;
                baseOut[idx].rotation =
                    (b->parent == INVALID_BONE_ID) ? newModel : (scratch.tempPoseA[b->parent].rotation.Conjugate() * newModel);
                baseOut[idx].rotation.Normalize();
                baseOut[idx].translation = baseOut[idx].translation + delta.translation * alpha;
                baseOut[idx].scale       = baseOut[idx].scale + delta.scale * alpha;
            }
        }
    };

    AnimationInstanceWorkspace::AnimationInstanceWorkspace() : impl(std::make_unique<Impl>()) {}
    AnimationInstanceWorkspace::~AnimationInstanceWorkspace()                                                 = default;
    AnimationInstanceWorkspace::AnimationInstanceWorkspace(AnimationInstanceWorkspace &&) noexcept            = default;
    AnimationInstanceWorkspace &AnimationInstanceWorkspace::operator=(AnimationInstanceWorkspace &&) noexcept = default;

    AnimationStatus AnimationInstanceWorkspace::Initialize(std::shared_ptr<const CompiledAnimationProgram> program)
    {
        if (!program || !program->GetSkeleton()) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "cannot initialize workspace with null program");
        }
        if (!impl) {
            impl = std::make_unique<Impl>();
        }
        impl->program  = std::move(program);
        const auto &p  = impl->program->GetImpl();
        impl->numBones = p.skeleton->GetNumBones();
        impl->playing  = true;
        impl->playRate = 1.f;

        impl->parameters.resize(p.parameters.size());
        for (size_t i = 0; i < p.parameters.size(); ++i) {
            impl->parameters[i] = p.parameters[i].defaultValue;
        }
        impl->clipClocks.assign(p.clips.size(), {});
        impl->nodeActiveStamp.assign(p.nodes.size(), 0);
        impl->nodeEvalStamp.assign(p.nodes.size(), 0);
        impl->nodeResetStamp.assign(p.nodes.size(), 0);
        impl->syncGroupPhase.assign(p.numSyncGroups, -1.f);
        impl->slotStates.assign(p.montageSlots.size(), {});

        impl->machineStates.resize(p.machines.size());
        const auto &refTransforms = p.skeleton->GetRefPos()->transforms;
        for (size_t i = 0; i < p.machines.size(); ++i) {
            auto &ms          = impl->machineStates[i];
            ms                = {};
            ms.activeState    = p.machines[i].entryState;
            ms.lastOutputPose = refTransforms;
            ms.inertialDeltaPose.assign(impl->numBones, Transform::GetIdentity());
        }

        impl->posePool.assign(p.nodes.size() * impl->numBones, Transform::GetIdentity());
        impl->finalLocalPose = refTransforms;
        impl->eventQueue.Clear();
        impl->lastRootDelta = Transform::GetIdentity();
        return AnimationStatus::Ok();
    }

    void AnimationInstanceWorkspace::ResetToEntry(bool preserveParameters)
    {
        if (!impl || !impl->program) {
            return;
        }
        const auto &p             = impl->program->GetImpl();
        const auto &refTransforms = p.skeleton->GetRefPos()->transforms;
        if (!preserveParameters) {
            for (size_t i = 0; i < p.parameters.size(); ++i) {
                impl->parameters[i] = p.parameters[i].defaultValue;
            }
        }
        std::fill(impl->clipClocks.begin(), impl->clipClocks.end(), ClipRuntimeClock{});
        std::fill(impl->syncGroupPhase.begin(), impl->syncGroupPhase.end(), -1.f);
        for (size_t i = 0; i < p.machines.size(); ++i) {
            auto &ms            = impl->machineStates[i];
            ms.activeState      = p.machines[i].entryState;
            ms.destState        = kInvalidCompiledIdx;
            ms.activeTransition = kInvalidCompiledIdx;
            ms.fadeElapsed      = 0.f;
            ms.fadeDuration     = 0.f;
            ms.inertialActive   = false;
            ms.captureInertial  = false;
            ms.lastOutputPose   = refTransforms;
        }
        for (auto &slot : impl->slotStates) {
            slot.active = false;
            slot.time   = 0.f;
        }
        impl->finalLocalPose = refTransforms;
        impl->eventQueue.Clear();
        impl->lastRootDelta = Transform::GetIdentity();
    }

    bool AnimationInstanceWorkspace::IsInitialized() const noexcept { return impl && impl->program != nullptr; }

    AnimationStatus AnimationInstanceWorkspace::SetParameter(const Uuid &id, const AnimationParam &value)
    {
        if (!IsInitialized()) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "workspace is not initialized");
        }
        const uint32_t idx = impl->program->FindParameterIndex(id);
        if (idx == kInvalidCompiledIdx) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "unknown graph parameter id");
        }
        const auto &decl = impl->program->GetImpl().parameters[idx];
        if (decl.defaultValue.index() != value.index()) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "parameter value type mismatch for " + decl.name);
        }
        if ((std::holds_alternative<float>(value) && !std::isfinite(std::get<float>(value))) ||
            (std::holds_alternative<Vector3>(value) && !IsFiniteVec3(std::get<Vector3>(value)))) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "parameter value must be finite");
        }
        impl->parameters[idx] = value;
        return AnimationStatus::Ok();
    }

    AnimationStatus AnimationInstanceWorkspace::SetParameterByName(std::string_view name, const AnimationParam &value)
    {
        if (!IsInitialized()) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "workspace is not initialized");
        }
        const uint32_t idx = impl->program->FindParameterIndexByName(name);
        if (idx == kInvalidCompiledIdx) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "unknown graph parameter: " + std::string(name));
        }
        return SetParameter(impl->program->GetImpl().parameters[idx].id, value);
    }

    AnimationStatus AnimationInstanceWorkspace::FireTrigger(const Uuid &id)
    {
        if (!IsInitialized()) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "workspace is not initialized");
        }
        const uint32_t idx = impl->program->FindParameterIndex(id);
        if (idx == kInvalidCompiledIdx) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "unknown graph trigger id");
        }
        const auto &decl = impl->program->GetImpl().parameters[idx];
        if (decl.type != GraphParameterType::Trigger) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "parameter is not a Trigger: " + decl.name);
        }
        impl->parameters[idx] = true;
        return AnimationStatus::Ok();
    }

    AnimationStatus AnimationInstanceWorkspace::FireTriggerByName(std::string_view name)
    {
        if (!IsInitialized()) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "workspace is not initialized");
        }
        const uint32_t idx = impl->program->FindParameterIndexByName(name);
        if (idx == kInvalidCompiledIdx) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "unknown graph trigger: " + std::string(name));
        }
        return FireTrigger(impl->program->GetImpl().parameters[idx].id);
    }

    AnimationStatus AnimationInstanceWorkspace::PlayMontageSlot(std::string_view  slotName,
                                                                const AnimClipPtr &clip,
                                                                float              blendIn,
                                                                float              blendOut,
                                                                float              playRate)
    {
        if (!IsInitialized() || !clip) {
            return AnimationStatus::Error(AnimationError::MissingClip, "invalid montage slot request");
        }
        if (!std::isfinite(blendIn) || blendIn < 0.f || !std::isfinite(blendOut) || blendOut < 0.f ||
            !std::isfinite(playRate) || playRate < 0.f) {
            return AnimationStatus::Error(AnimationError::InvalidPlayback, "montage blendIn/blendOut/playRate must be finite and non-negative");
        }
        const auto &p  = impl->program->GetImpl();
        const auto  it = p.slotByName.find(std::string(slotName));
        if (it == p.slotByName.end()) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "unknown montage slot: " + std::string(slotName));
        }
        BoundClipLayout layout;
        if (const auto s = clip->BindToSkeleton(*p.skeleton, layout); !s) {
            return s;
        }
        auto &slot    = impl->slotStates[it->second];
        slot.active   = true;
        slot.clip     = clip;
        slot.layout   = std::move(layout);
        slot.time     = 0.f;
        slot.blendIn  = blendIn;
        slot.blendOut = blendOut;
        slot.playRate = playRate;
        return AnimationStatus::Ok();
    }

    void AnimationInstanceWorkspace::StopMontageSlot(std::string_view slotName)
    {
        if (!IsInitialized()) {
            return;
        }
        const auto &p  = impl->program->GetImpl();
        const auto  it = p.slotByName.find(std::string(slotName));
        if (it != p.slotByName.end()) {
            impl->slotStates[it->second].active = false;
        }
    }

    void  AnimationInstanceWorkspace::SetPlaying(bool playing) noexcept { if (impl) { impl->playing = playing; } }
    bool  AnimationInstanceWorkspace::IsPlaying() const noexcept        { return impl ? impl->playing : false; }
    float AnimationInstanceWorkspace::GetPlayRate() const noexcept      { return impl ? impl->playRate : 1.f; }
    bool  AnimationInstanceWorkspace::SetPlayRate(float rate) noexcept
    {
        if (!impl || !std::isfinite(rate) || rate < 0.f) {
            return false;
        }
        impl->playRate = rate;
        return true;
    }

    AnimationStatus AnimationInstanceWorkspace::TickControl(float deltaTime)
    {
        if (!IsInitialized()) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "workspace is not initialized");
        }
        if (!std::isfinite(deltaTime) || deltaTime < 0.f) {
            return AnimationStatus::Error(AnimationError::InvalidPlayback, "deltaTime must be finite and non-negative");
        }

        impl->eventQueue.Clear();
        impl->lastRootDelta = Transform::GetIdentity();
        for (auto &clk : impl->clipClocks) { clk.active = false; }
        std::fill(impl->syncGroupPhase.begin(), impl->syncGroupPhase.end(), -1.f);

        const float scaledDt = (impl->playing && impl->playRate > 0.f) ? (deltaTime * impl->playRate) : 0.f;
        if (++impl->tickStamp == 0) {
            std::fill(impl->nodeActiveStamp.begin(), impl->nodeActiveStamp.end(), 0);
            impl->tickStamp = 1;
        }

        for (auto &slot : impl->slotStates) {
            if (slot.active && slot.clip && scaledDt > 0.f && slot.playRate > 0.f) {
                slot.time += scaledDt * slot.playRate;
                if (slot.time >= slot.clip->GetDuration()) {
                    slot.active = false;
                }
            }
        }

        const auto &p = impl->program->GetImpl();
        if (p.rootNodeIdx != kInvalidCompiledIdx) {
            impl->TickNodeTree(p.rootNodeIdx, scaledDt, 1.f);
        }
        return AnimationStatus::Ok();
    }

    AnimationStatus AnimationInstanceWorkspace::EvaluateData(AnimationWorkerScratch &scratch,
                                                             std::vector<Matrix4>   &outModels,
                                                             Transform              *outRootDelta,
                                                             bool                    lockRootsToReference)
    {
        if (!IsInitialized()) {
            return AnimationStatus::Error(AnimationError::InvalidGraph, "workspace is not initialized");
        }
        const auto &p = impl->program->GetImpl();
        if (++impl->evalStamp == 0) {
            std::fill(impl->nodeEvalStamp.begin(), impl->nodeEvalStamp.end(), 0);
            impl->evalStamp = 1;
        }

        if (p.rootNodeIdx != kInvalidCompiledIdx) {
            if (const auto s = impl->EvaluateNode(p.rootNodeIdx, scratch); !s) {
                return s;
            }
            const auto rootSpan = impl->NodePoseSpan(p.rootNodeIdx);
            std::copy(rootSpan.begin(), rootSpan.end(), impl->finalLocalPose.begin());
        } else {
            const auto &refPose = p.skeleton->GetRefPos()->transforms;
            std::copy(refPose.begin(), refPose.end(), impl->finalLocalPose.begin());
        }

        if (lockRootsToReference) {
            const auto &refPose = p.skeleton->GetRefPos()->transforms;
            for (const Bone *root : p.skeleton->GetRoots()) {
                impl->finalLocalPose[root->index] = refPose[root->index];
            }
        }
        if (outRootDelta != nullptr) {
            *outRootDelta = impl->lastRootDelta;
        }
        return AnimPose::ComputeModelMatrices(*p.skeleton, impl->finalLocalPose, Transform::GetIdentity(), outModels);
    }

    std::span<const Transform> AnimationInstanceWorkspace::GetFinalLocalPose() const noexcept
    {
        return impl ? std::span<const Transform>(impl->finalLocalPose) : std::span<const Transform>{};
    }
    const AnimEventQueue &AnimationInstanceWorkspace::GetEventQueue() const noexcept
    {
        static const AnimEventQueue kEmptyEvents;
        return impl ? impl->eventQueue : kEmptyEvents;
    }
    const Transform &AnimationInstanceWorkspace::GetLastRootDelta() const noexcept
    {
        static const Transform kIdentityDelta = Transform::GetIdentity();
        return impl ? impl->lastRootDelta : kIdentityDelta;
    }
    const std::shared_ptr<const CompiledAnimationProgram> &AnimationInstanceWorkspace::GetProgram() const noexcept
    {
        static const std::shared_ptr<const CompiledAnimationProgram> kNullProgram;
        return impl ? impl->program : kNullProgram;
    }

    GraphDebugState AnimationInstanceWorkspace::BuildDebugState() const
    {
        GraphDebugState dbg;
        if (!IsInitialized()) {
            return dbg;
        }
        const auto &p = impl->program->GetImpl();
        if (!p.machines.empty()) {
            const auto &mc = p.machines[0];
            const auto &ms = impl->machineStates[0];
            if (ms.activeState < mc.states.size())      { dbg.activeState = mc.states[ms.activeState].id; }
            if (ms.destState < mc.states.size())        { dbg.destinationState = mc.states[ms.destState].id; }
            if (ms.activeTransition < mc.transitions.size()) {
                dbg.transition         = mc.transitions[ms.activeTransition].id;
                dbg.transitionProgress = ms.fadeDuration > 0.f ? std::clamp(ms.fadeElapsed / ms.fadeDuration, 0.f, 1.f) : 0.f;
            }
        }
        dbg.parameters.reserve(p.parameters.size());
        for (size_t i = 0; i < p.parameters.size(); ++i) {
            dbg.parameters.emplace_back(p.parameters[i].id, impl->parameters[i]);
        }
        dbg.nodes.reserve(p.nodes.size());
        for (uint32_t i = 0; i < static_cast<uint32_t>(p.nodes.size()); ++i) {
            GraphNodeDebug nd;
            nd.node   = p.nodes[i].id;
            nd.active = (impl->nodeActiveStamp[i] == impl->tickStamp);
            if (p.nodes[i].clipCount > 0) {
                nd.time    = impl->clipClocks[p.nodes[i].clipStart].time;
                nd.elapsed = impl->clipClocks[p.nodes[i].clipStart].elapsed;
            }
            dbg.nodes.push_back(nd);
        }
        return dbg;
    }

} // namespace sky::animation
