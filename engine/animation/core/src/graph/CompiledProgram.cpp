#include "CompiledProgramInternal.h"

#include <algorithm>
#include <unordered_map>

namespace sky::animation {

    namespace {
        AnimationBoneMask BuildBoneMask(const Skeleton &skeleton, const GraphBoneMask &def)
        {
            AnimationBoneMask      mask;
            std::vector<BoneIndex> seeds;
            for (const auto &bName : def.bones) {
                const BoneIndex idx = skeleton.FindBoneIndex(Name(bName.c_str()));
                if (idx != INVALID_BONE_ID) {
                    mask.SetBit(idx);
                    seeds.push_back(idx);
                }
            }
            if (def.includeDescendants) {
                std::vector<BoneIndex> stack = std::move(seeds);
                while (!stack.empty()) {
                    const BoneIndex u = stack.back();
                    stack.pop_back();
                    const Bone *b = skeleton.GetBoneByIndex(u);
                    if (b == nullptr) {
                        continue;
                    }
                    for (const BoneIndex child : b->children) {
                        if (!mask.CheckBit(child)) {
                            mask.SetBit(child);
                            stack.push_back(child);
                        }
                    }
                }
            }
            return mask;
        }
    } // namespace

    CompiledAnimationProgram::CompiledAnimationProgram(std::unique_ptr<Impl> inImpl) : impl(std::move(inImpl)) {}
    CompiledAnimationProgram::~CompiledAnimationProgram() = default;

    std::shared_ptr<const CompiledAnimationProgram> CompiledAnimationProgram::Compile(const CookedGraph    &graph,
                                                                                      const SkeletonPtr    &skeleton,
                                                                                      const ClipResolverFn &resolveClip,
                                                                                      AnimationStatus      *outStatus)
    {
        auto fail = [&](AnimationError err, std::string msg) -> std::shared_ptr<const CompiledAnimationProgram> {
            if (outStatus != nullptr) {
                *outStatus = AnimationStatus::Error(err, std::move(msg));
            }
            return {};
        };

        if (!skeleton || skeleton->GetNumBones() == 0) {
            return fail(AnimationError::InvalidSkeleton, "skeleton is required to compile animation program");
        }
        const auto validation = ValidateGraph(graph.definition, GraphValidationMode::Executable);
        if (!validation) {
            return fail(validation.diagnostics.front().error, validation.diagnostics.front().message);
        }

        const auto &def  = graph.definition;
        auto        prog = std::make_unique<Impl>();
        prog->skeleton   = skeleton;

        if (!def.locomotionRootBone.empty()) {
            prog->locomotionRootBone = skeleton->FindBoneIndex(Name(def.locomotionRootBone.c_str()));
            if (prog->locomotionRootBone == INVALID_BONE_ID) {
                return fail(AnimationError::InvalidSkeleton, "locomotionRootBone not found in skeleton: " + def.locomotionRootBone);
            }
        } else if (!skeleton->GetRoots().empty()) {
            prog->locomotionRootBone = skeleton->GetRoots().front()->index;
        }

        prog->parameters.reserve(def.parameters.size());
        for (uint32_t i = 0; i < static_cast<uint32_t>(def.parameters.size()); ++i) {
            const auto &p = def.parameters[i];
            prog->parameters.push_back(CompiledParameter{p.id, p.name, p.type, p.defaultValue});
            prog->paramById.emplace(p.id, i);
            prog->paramByName.emplace(p.name, i);
        }

        std::unordered_map<Uuid, uint32_t> maskIdxById;
        prog->boneMasks.reserve(def.boneMasks.size());
        for (uint32_t i = 0; i < static_cast<uint32_t>(def.boneMasks.size()); ++i) {
            prog->boneMasks.push_back(BuildBoneMask(*skeleton, def.boneMasks[i]));
            maskIdxById.emplace(def.boneMasks[i].id, i);
        }

        std::unordered_map<Uuid, uint32_t>        nodeIdxById;
        std::unordered_map<std::string, uint32_t> syncGroupByName;
        std::unordered_map<std::string, uint32_t> cacheNodeByName;
        prog->nodes.resize(def.nodes.size());

        for (uint32_t i = 0; i < static_cast<uint32_t>(def.nodes.size()); ++i) {
            nodeIdxById.emplace(def.nodes[i].id, i);
            if (def.nodes[i].kind == GraphNodeKind::SaveCachedPose) {
                cacheNodeByName.emplace(def.nodes[i].cacheName, i);
            }
        }

        auto getParamIdx = [&](const Uuid &id) -> uint32_t {
            if (!id) {
                return kInvalidCompiledIdx;
            }
            const auto it = prog->paramById.find(id);
            return it != prog->paramById.end() ? it->second : kInvalidCompiledIdx;
        };
        auto getOrCreateSyncGroup = [&](const std::string &name) -> uint32_t {
            if (name.empty()) {
                return kInvalidCompiledIdx;
            }
            const auto [it, inserted] = syncGroupByName.emplace(name, prog->numSyncGroups);
            if (inserted) {
                ++prog->numSyncGroups;
            }
            return it->second;
        };

        for (uint32_t i = 0; i < static_cast<uint32_t>(def.nodes.size()); ++i) {
            const auto  &src = def.nodes[i];
            CompiledNode dst;
            dst.id          = src.id;
            dst.kind        = src.kind;
            dst.name        = src.name;
            dst.loop        = src.loop;
            dst.playRate    = src.playRate;
            dst.syncGroup   = getOrCreateSyncGroup(src.syncGroup);
            dst.alpha       = std::clamp(src.alpha, 0.f, 1.f);
            dst.alphaParam  = getParamIdx(src.alphaParameter);
            dst.xParam      = getParamIdx(src.xParameter);
            dst.yParam      = getParamIdx(src.yParameter);
            dst.blendMode   = src.blendMode;
            dst.targetPos   = src.targetPosition;
            dst.polePos     = src.polePosition;
            dst.forwardAxis = src.forwardAxis;
            dst.targetParam = getParamIdx(src.targetParameter);
            dst.poleParam   = getParamIdx(src.poleParameter);
            dst.maxAngleRad = src.maxAngleDeg * (3.14159265358979323846f / 180.f);
            dst.maxIter     = src.maxIterations;
            dst.usePole     = src.usePoleVector;
            dst.modifyDelta = src.modifyDelta;

            if (src.boneMask) {
                const auto it   = maskIdxById.find(src.boneMask);
                dst.boneMaskIdx = it != maskIdxById.end() ? it->second : kInvalidCompiledIdx;
            }

            if (src.kind == GraphNodeKind::Clip) {
                AnimClipPtr clip = resolveClip ? resolveClip(src.clip) : AnimClipPtr{};
                if (!clip) {
                    return fail(AnimationError::MissingClip, "missing clip asset for node " + src.name);
                }
                BoundClipLayout layout;
                if (const auto s = clip->BindToSkeleton(*skeleton, layout); !s) {
                    return fail(s.error, s.message);
                }
                dst.clipStart = static_cast<uint32_t>(prog->clips.size());
                dst.clipCount = 1;
                prog->clips.push_back(CompiledClipBinding{std::move(clip), std::move(layout), src.playRate, 0.f, 0.f});
            } else if (src.kind == GraphNodeKind::BlendSpace1D || src.kind == GraphNodeKind::BlendSpace2D) {
                dst.clipStart = static_cast<uint32_t>(prog->clips.size());
                dst.clipCount = static_cast<uint32_t>(src.samples.size());
                for (const auto &sample : src.samples) {
                    AnimClipPtr clip = resolveClip ? resolveClip(sample.clip) : AnimClipPtr{};
                    if (!clip) {
                        return fail(AnimationError::MissingClip, "missing BlendSpace sample clip for node " + src.name);
                    }
                    BoundClipLayout layout;
                    if (const auto s = clip->BindToSkeleton(*skeleton, layout); !s) {
                        return fail(s.error, s.message);
                    }
                    prog->clips.push_back(CompiledClipBinding{std::move(clip), std::move(layout), sample.playRate, sample.x, sample.y});
                }
            } else if (src.kind == GraphNodeKind::UseCachedPose) {
                const auto it = cacheNodeByName.find(src.cacheName);
                if (it == cacheNodeByName.end()) {
                    return fail(AnimationError::InvalidGraph, "unresolved cache pose: " + src.cacheName);
                }
                dst.cacheSource = it->second;
            } else if (src.kind == GraphNodeKind::Slot) {
                const auto [it, inserted] = prog->slotByName.emplace(src.slotName, static_cast<uint32_t>(prog->montageSlots.size()));
                if (inserted) {
                    prog->montageSlots.push_back(src.slotName);
                }
                dst.montageSlot = it->second;
            } else if (src.kind == GraphNodeKind::ModifyBone || src.kind == GraphNodeKind::LookAt) {
                dst.boneA = skeleton->FindBoneIndex(Name(src.boneName.c_str()));
                if (dst.boneA == INVALID_BONE_ID) {
                    return fail(AnimationError::InvalidSkeleton, "unknown bone in ModifyBone/LookAt node: " + src.boneName);
                }
            } else if (src.kind == GraphNodeKind::TwoBoneIK) {
                dst.boneA = skeleton->FindBoneIndex(Name(src.boneName.c_str()));
                dst.boneB = skeleton->FindBoneIndex(Name(src.midBoneName.c_str()));
                dst.boneC = skeleton->FindBoneIndex(Name(src.tipBoneName.c_str()));
                if (dst.boneA == INVALID_BONE_ID || dst.boneB == INVALID_BONE_ID || dst.boneC == INVALID_BONE_ID) {
                    return fail(AnimationError::InvalidSkeleton, "unknown bone in TwoBoneIK node: " + src.name);
                }
            } else if (src.kind == GraphNodeKind::FABRIK) {
                dst.fabrikChain.reserve(src.chainBoneNames.size());
                for (const auto &bn : src.chainBoneNames) {
                    const BoneIndex bi = skeleton->FindBoneIndex(Name(bn.c_str()));
                    if (bi == INVALID_BONE_ID) {
                        return fail(AnimationError::InvalidSkeleton, "unknown bone in FABRIK chain: " + bn);
                    }
                    dst.fabrikChain.push_back(bi);
                }
            }

            prog->nodes[i] = std::move(dst);
        }

        for (const auto &link : def.links) {
            const auto fromIt = nodeIdxById.find(link.fromNode);
            const auto toIt   = nodeIdxById.find(link.toNode);
            if (fromIt == nodeIdxById.end() || toIt == nodeIdxById.end()) {
                return fail(AnimationError::InvalidGraph, "link references unknown node");
            }
            auto &dst = prog->nodes[toIt->second];
            if (link.toPin == GraphPin::Pose || link.toPin == GraphPin::PoseA || link.toPin == GraphPin::BasePose) {
                dst.inputA = fromIt->second;
            } else {
                dst.inputB = fromIt->second;
            }
        }

        // Compile every StateMachine node cleanly without legacy top-level branching.
        for (uint32_t i = 0; i < static_cast<uint32_t>(prog->nodes.size()); ++i) {
            if (prog->nodes[i].kind != GraphNodeKind::StateMachine) {
                continue;
            }
            const Uuid ownerId = def.nodes[i].id;
            const Uuid entryId = def.nodes[i].entryState;

            CompiledStateMachine               m;
            m.ownerNode = ownerId;
            std::unordered_map<Uuid, uint32_t> stateIdxById;
            for (const auto &st : def.states) {
                if (st.ownerMachine != ownerId) {
                    continue;
                }
                const auto outNodeIt = nodeIdxById.find(st.output);
                if (outNodeIt == nodeIdxById.end()) {
                    return fail(AnimationError::InvalidGraph, "state output references unknown node");
                }
                CompiledState cs;
                cs.id         = st.id;
                cs.name       = st.name;
                cs.outputNode = outNodeIt->second;
                if (!st.enterEvent.empty()) {
                    cs.enterEvent = Name(st.enterEvent.c_str());
                }
                if (!st.exitEvent.empty()) {
                    cs.exitEvent = Name(st.exitEvent.c_str());
                }
                stateIdxById.emplace(cs.id, static_cast<uint32_t>(m.states.size()));
                m.states.push_back(std::move(cs));
            }
            if (m.states.empty()) {
                return fail(AnimationError::InvalidGraph, "StateMachine node has no states");
            }
            const auto entryIt = stateIdxById.find(entryId);
            m.entryState       = entryIt != stateIdxById.end() ? entryIt->second : 0u;

            for (const auto &tr : def.transitions) {
                const auto toIt = stateIdxById.find(tr.to);
                if (toIt == stateIdxById.end()) {
                    continue;
                }
                if (tr.ownerMachine && tr.ownerMachine != ownerId) {
                    continue;
                }
                CompiledTransition ct;
                ct.id           = tr.id;
                ct.fromAnyState = tr.fromAnyState;
                if (!tr.fromAnyState) {
                    const auto fromIt = stateIdxById.find(tr.from);
                    if (fromIt == stateIdxById.end()) {
                        return fail(AnimationError::InvalidGraph, "transition source state not found");
                    }
                    ct.fromState = fromIt->second;
                }
                ct.toState       = toIt->second;
                ct.duration      = tr.duration;
                ct.blendMode     = tr.blendMode;
                ct.curve         = tr.curve;
                ct.interruptible = tr.interruptible;
                ct.hasExitTime   = tr.hasExitTime;
                if (tr.timeSourceNode) {
                    const auto tnIt = nodeIdxById.find(tr.timeSourceNode);
                    if (tnIt == nodeIdxById.end()) {
                        return fail(AnimationError::InvalidGraph, "transition timeSourceNode not found");
                    }
                    ct.timeNodeIdx = tnIt->second;
                }
                ct.exitTime = tr.exitTime;
                ct.combine  = tr.combine;
                ct.conditions.reserve(tr.conditions.size());
                for (const auto &c : tr.conditions) {
                    const auto pIt = prog->paramById.find(c.parameter);
                    if (pIt == prog->paramById.end()) {
                        return fail(AnimationError::InvalidGraph, "condition parameter not found");
                    }
                    ct.conditions.push_back(CompiledCondition{pIt->second, c.comparison, c.value});
                }
                m.transitions.push_back(std::move(ct));
            }

            prog->nodes[i].machineIdx = static_cast<uint32_t>(prog->machines.size());
            prog->machines.push_back(std::move(m));
        }

        if (def.output) {
            const auto outIt = nodeIdxById.find(def.output);
            if (outIt == nodeIdxById.end()) {
                return fail(AnimationError::InvalidGraph, "graph root output references unknown node");
            }
            prog->rootNodeIdx = outIt->second;
        } else {
            for (uint32_t i = 0; i < static_cast<uint32_t>(prog->nodes.size()); ++i) {
                if (prog->nodes[i].kind == GraphNodeKind::Output) {
                    prog->rootNodeIdx = i;
                    break;
                }
            }
        }
        if (prog->rootNodeIdx == kInvalidCompiledIdx) {
            return fail(AnimationError::InvalidGraph, "graph requires an Output node");
        }

        if (outStatus != nullptr) {
            *outStatus = AnimationStatus::Ok();
        }
        return std::shared_ptr<const CompiledAnimationProgram>(new CompiledAnimationProgram(std::move(prog)));
    }

    const SkeletonPtr &CompiledAnimationProgram::GetSkeleton() const noexcept { return impl->skeleton; }
    uint64_t           CompiledAnimationProgram::GetSkeletonLayout() const noexcept { return impl->skeleton ? impl->skeleton->GetLayoutSignature() : 0; }
    uint32_t           CompiledAnimationProgram::GetNumParameters() const noexcept { return static_cast<uint32_t>(impl->parameters.size()); }
    uint32_t           CompiledAnimationProgram::GetNumNodes() const noexcept { return static_cast<uint32_t>(impl->nodes.size()); }
    uint32_t           CompiledAnimationProgram::GetNumStates() const noexcept
    {
        uint32_t total = 0;
        for (const auto &m : impl->machines) {
            total += static_cast<uint32_t>(m.states.size());
        }
        return total;
    }
    uint32_t  CompiledAnimationProgram::GetNumSlots() const noexcept { return static_cast<uint32_t>(impl->montageSlots.size()); }
    BoneIndex CompiledAnimationProgram::GetLocomotionRootBone() const noexcept { return impl->locomotionRootBone; }

    uint32_t CompiledAnimationProgram::FindParameterIndex(const Uuid &id) const noexcept
    {
        const auto it = impl->paramById.find(id);
        return it != impl->paramById.end() ? it->second : kInvalidCompiledIdx;
    }

    uint32_t CompiledAnimationProgram::FindParameterIndexByName(std::string_view name) const noexcept
    {
        for (uint32_t i = 0; i < static_cast<uint32_t>(impl->parameters.size()); ++i) {
            if (impl->parameters[i].name == name) {
                return i;
            }
        }
        return kInvalidCompiledIdx;
    }

    std::string_view CompiledAnimationProgram::GetParameterName(uint32_t index) const noexcept
    {
        return index < impl->parameters.size() ? std::string_view(impl->parameters[index].name) : std::string_view{};
    }

} // namespace sky::animation
