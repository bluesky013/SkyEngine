#include <animation/world/AnimationWorldHost.h>

#include "AnimationWorldInternal.h"

#include <animation/world/AnimationComponent.h>
#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>

#include <algorithm>
#include <cmath>
#include <memory>

namespace sky::animation {

    namespace {
        class AnimationWorldHostImpl final : public AnimationWorldHost {
        public:
            AnimationWorldHostImpl() : shared(std::make_shared<HostSharedState>()) {}
            ~AnimationWorldHostImpl() override
            {
                Drain();
                for (auto &[w, sys] : shared->systems) {
                    if (sys != nullptr) {
                        sys->SetHostQuery(nullptr);
                    }
                }
            }

            std::unique_ptr<IWorldSubSystem> CreateSystem() override
            {
                return CreateSystem(AnimationWorldConfig{});
            }

            std::unique_ptr<IWorldSubSystem> CreateSystem(const AnimationWorldConfig &config) override
            {
                auto sys = std::make_unique<AnimationWorldSystemImpl>(shared, config);
                sys->SetHostQuery(this);
                return sys;
            }

            void SetForceSerialEval(bool serial) override
            {
                shared->scheduler.SetForceSerial(serial);
            }

            void Drain() override
            {
                shared->scheduler.Drain();
                for (auto &[w, sys] : shared->systems) {
                    if (sys != nullptr) {
                        sys->ClearInstances();
                    }
                }
                shared->programCache.clear();
            }

            // -------- IAnimationInstanceControl --------
            AnimationInstanceStatus Find(const World *world, const Uuid &actor) const override
            {
                AnimationInstanceStatus status;
                auto *sys = FindSystem(world);
                if (sys == nullptr) {
                    status.state      = AnimationSourceState::Error;
                    status.diagnostic = AnimationStatus::Error(AnimationError::MissingProvider, "world has no Animation subsystem");
                    return status;
                }
                auto *inst = FindInstance(*sys, actor);
                if (inst == nullptr) {
                    status.state      = AnimationSourceState::Pending;
                    status.diagnostic = AnimationStatus::Error(AnimationError::InvalidAsset, "actor has no Animation instance");
                    return status;
                }
                return BuildStatus(*sys, *inst);
            }

            AnimationStatus Control(const AnimationInstanceHandle &handle, AnimationControlOp op, float value) override
            {
                if (!IsValidAnimationControlOp(static_cast<uint32_t>(op))) {
                    return AnimationStatus::Error(AnimationError::InvalidPlayback, "invalid AnimationControlOp");
                }
                auto *sys = FindSystem(handle.world);
                if (sys == nullptr || sys->worldEpoch != handle.worldEpoch) {
                    return AnimationStatus::Error(AnimationError::StaleGeneration, "stale animation world epoch");
                }
                auto *inst = FindInstance(*sys, handle.actor);
                if (inst == nullptr || inst->generation != handle.generation) {
                    return AnimationStatus::Error(AnimationError::StaleGeneration, "stale animation instance generation");
                }

                switch (op) {
                case AnimationControlOp::Play:
                    inst->playingOverride = true;
                    if (inst->bound) {
                        inst->bound->player.SetPlaying(true);
                        inst->bound->workspace.SetPlaying(true);
                    }
                    inst->dirtyEval = true;
                    return AnimationStatus::Ok();
                case AnimationControlOp::Pause:
                    inst->playingOverride = false;
                    if (inst->bound) {
                        inst->bound->player.SetPlaying(false);
                        inst->bound->workspace.SetPlaying(false);
                    }
                    return AnimationStatus::Ok();
                case AnimationControlOp::Stop:
                    inst->playingOverride = false;
                    if (inst->bound) {
                        inst->bound->player.Stop();
                        inst->bound->workspace.SetPlaying(false);
                        inst->bound->workspace.ResetToEntry(true);
                    }
                    inst->dirtyEval = true;
                    EvaluateImmediate(*sys, *inst);
                    return inst->diagnostic;
                case AnimationControlOp::Seek:
                    if (!std::isfinite(value)) {
                        return AnimationStatus::Error(AnimationError::InvalidPlayback, "seek time must be finite");
                    }
                    if (inst->spec.mode == AnimationMode::Graph) {
                        return AnimationStatus::Error(AnimationError::Unsupported, "Seek is unsupported for Graph mode");
                    }
                    if (!inst->bound || !inst->bound->clip) {
                        return AnimationStatus::Error(AnimationError::MissingClip, "clip is not bound");
                    }
                    inst->bound->player.Seek(value);
                    inst->dirtyEval = true;
                    EvaluateImmediate(*sys, *inst);
                    return inst->diagnostic;
                case AnimationControlOp::SetRate:
                    if (!std::isfinite(value) || value < 0.f) {
                        return AnimationStatus::Error(AnimationError::InvalidPlayback, "playRate must be finite and non-negative");
                    }
                    inst->rateOverride = value;
                    if (inst->bound) {
                        inst->bound->player.SetPlayRate(value);
                        inst->bound->workspace.SetPlayRate(value);
                    }
                    return AnimationStatus::Ok();
                case AnimationControlOp::Reload:
                    sys->StartRequests(*inst);
                    return AnimationStatus::Ok();
                case AnimationControlOp::EvaluateNow:
                    inst->dirtyEval = true;
                    EvaluateImmediate(*sys, *inst);
                    return inst->diagnostic;
                case AnimationControlOp::END:
                    break;
                }
                return AnimationStatus::Error(AnimationError::Unsupported, "unsupported control op");
            }

            AnimationStatus SetParameter(const AnimationInstanceHandle &handle, const Uuid &parameter, const AnimationParam &value) override
            {
                auto *sys = FindSystem(handle.world);
                if (sys == nullptr || sys->worldEpoch != handle.worldEpoch) {
                    return AnimationStatus::Error(AnimationError::StaleGeneration, "stale animation world epoch");
                }
                auto *inst = FindInstance(*sys, handle.actor);
                if (inst == nullptr || inst->generation != handle.generation) {
                    return AnimationStatus::Error(AnimationError::StaleGeneration, "stale animation instance generation");
                }
                if (!inst->bound || !inst->bound->workspace.IsInitialized()) {
                    return AnimationStatus::Error(AnimationError::InvalidGraph, "graph workspace not ready");
                }
                const auto s = inst->bound->workspace.SetParameter(parameter, value);
                if (s) {
                    inst->dirtyEval = true;
                    // Defer to parallel Phase B while simulating & playing; evaluate immediately when paused or editing.
                    if (!sys->simulating || !inst->bound->workspace.IsPlaying()) {
                        EvaluateImmediate(*sys, *inst);
                    }
                }
                return s;
            }

            AnimationStatus SetParameterByName(const AnimationInstanceHandle &handle, std::string_view name, const AnimationParam &value) override
            {
                auto *sys = FindSystem(handle.world);
                if (sys == nullptr || sys->worldEpoch != handle.worldEpoch) {
                    return AnimationStatus::Error(AnimationError::StaleGeneration, "stale animation world epoch");
                }
                auto *inst = FindInstance(*sys, handle.actor);
                if (inst == nullptr || inst->generation != handle.generation) {
                    return AnimationStatus::Error(AnimationError::StaleGeneration, "stale animation instance generation");
                }
                if (!inst->bound || !inst->bound->workspace.IsInitialized()) {
                    return AnimationStatus::Error(AnimationError::InvalidGraph, "graph workspace not ready");
                }
                const auto s = inst->bound->workspace.SetParameterByName(name, value);
                if (s) {
                    inst->dirtyEval = true;
                    // Defer to parallel Phase B while simulating & playing; evaluate immediately when paused or editing.
                    if (!sys->simulating || !inst->bound->workspace.IsPlaying()) {
                        EvaluateImmediate(*sys, *inst);
                    }
                }
                return s;
            }

            AnimationStatus FireTrigger(const AnimationInstanceHandle &handle, std::string_view name) override
            {
                auto *sys = FindSystem(handle.world);
                if (sys == nullptr || sys->worldEpoch != handle.worldEpoch) {
                    return AnimationStatus::Error(AnimationError::StaleGeneration, "stale animation world epoch");
                }
                auto *inst = FindInstance(*sys, handle.actor);
                if (inst == nullptr || inst->generation != handle.generation) {
                    return AnimationStatus::Error(AnimationError::StaleGeneration, "stale animation instance generation");
                }
                if (!inst->bound || !inst->bound->workspace.IsInitialized()) {
                    return AnimationStatus::Error(AnimationError::InvalidGraph, "graph workspace not ready");
                }
                const auto s = inst->bound->workspace.FireTriggerByName(name);
                if (s) {
                    inst->dirtyEval = true;
                    if (!sys->simulating || !inst->bound->workspace.IsPlaying()) {
                        EvaluateImmediate(*sys, *inst);
                    }
                }
                return s;
            }

            AnimationWorldTelemetry CollectTelemetry(const World *world) const override
            {
                AnimationWorldTelemetry tel;
                const auto             *sys = FindSystem(world);
                if (sys == nullptr) {
                    return tel;
                }
                tel.activeInstances = static_cast<uint32_t>(sys->instances.size());
                tel.evaluatedCount  = sys->lastEvalStats.evaluatedCount;
                tel.attachmentCount = sys->lastAttachmentCount;
                tel.parallelChunks  = sys->lastEvalStats.parallelChunks;
                tel.serialFallback  = sys->lastEvalStats.serialFallback;
                tel.evalCpuMs       = sys->lastEvalStats.evalCpuMs;
                tel.commitCpuMs     = sys->lastCommitCpuMs;
                tel.instances.reserve(sys->instances.size());
                for (const auto &[id, inst] : sys->instances) {
                    tel.instances.push_back(BuildStatus(*sys, *inst));
                }
                return tel;
            }

            std::vector<AnimFiredEvent> ConsumeActorEvents(const World *world, const Uuid &actor) const override
            {
                auto *sys  = FindSystem(world);
                auto *inst = sys ? FindInstance(*sys, actor) : nullptr;
                return inst ? inst->lastEvents : std::vector<AnimFiredEvent>{};
            }

            // -------- IAnimationPoseQuery --------
            AnimationSocketTransformResult QueryBoneTransform(const World *world, const Uuid &actor, const Name &boneName) const override
            {
                AnimationSocketTransformResult out;
                auto                          *sys  = FindSystem(world);
                auto                          *inst = sys ? FindInstance(*sys, actor) : nullptr;
                if (inst == nullptr || !inst->bound || !inst->bound->skeleton) {
                    out.status = AnimationStatus::Error(AnimationError::InvalidSkeleton, "actor has no bound skeleton");
                    return out;
                }
                const BoneIndex bi = inst->bound->skeleton->FindBoneIndex(boneName);
                if (bi == INVALID_BONE_ID) {
                    out.status = AnimationStatus::Error(AnimationError::InvalidSkeleton, "bone not found: " + std::string(boneName.GetStr()));
                    return out;
                }
                const std::vector<Matrix4> *models = &inst->frozenModels;
                std::vector<Matrix4>        refFallback;
                if (models->size() != inst->bound->skeleton->GetNumBones()) {
                    inst->bound->skeleton->GetRefPos()->ToModelMatrices(refFallback, Transform::GetIdentity());
                    models                = &refFallback;
                    out.fromReferencePose = true;
                }
                out.modelMatrix  = (*models)[bi];
                out.poseRevision = inst->poseRevision;
                const Matrix4 wMat = ReadActorWorldMatrix(world, actor);
                out.worldMatrix  = wMat * out.modelMatrix;
                out.status       = AnimationStatus::Ok();
                return out;
            }

            AnimationSocketTransformResult QuerySocketTransform(const World *world, const Uuid &actor, const Name &socketName) const override
            {
                AnimationSocketTransformResult out;
                auto                          *sys  = FindSystem(world);
                auto                          *inst = sys ? FindInstance(*sys, actor) : nullptr;
                if (inst == nullptr || !inst->bound || !inst->bound->skeleton) {
                    out.status = AnimationStatus::Error(AnimationError::InvalidSocket, "actor has no bound skeleton");
                    return out;
                }

                const std::vector<Matrix4> *models = &inst->frozenModels;
                std::vector<Matrix4>        refFallback;
                if (models->size() != inst->bound->skeleton->GetNumBones()) {
                    inst->bound->skeleton->GetRefPos()->ToModelMatrices(refFallback, Transform::GetIdentity());
                    models                = &refFallback;
                    out.fromReferencePose = true;
                }

                // Dynamic runtime sockets override authored skeleton sockets of the same name.
                for (const auto &ds : inst->dynamicSockets) {
                    if (ds.name == socketName && ds.boneIndex < models->size()) {
                        ResolvedSocket rs{ds.name, ds.boneIndex, ds.localOffset, ds.scaleRule};
                        out.modelMatrix  = Skeleton::EvaluateSocketMatrix(rs, *models);
                        out.poseRevision = inst->poseRevision;
                        out.worldMatrix  = ReadActorWorldMatrix(world, actor) * out.modelMatrix;
                        out.status       = AnimationStatus::Ok();
                        return out;
                    }
                }

                const auto *sock = inst->bound->skeleton->FindSocket(socketName);
                if (sock == nullptr) {
                    out.status = AnimationStatus::Error(AnimationError::InvalidSocket, "socket not found: " + std::string(socketName.GetStr()));
                    return out;
                }
                out.modelMatrix  = Skeleton::EvaluateSocketMatrix(*sock, *models);
                out.poseRevision = inst->poseRevision;
                out.worldMatrix  = ReadActorWorldMatrix(world, actor) * out.modelMatrix;
                out.status       = AnimationStatus::Ok();
                return out;
            }

            std::vector<std::string> ListBones(const World *world, const Uuid &actor) const override
            {
                std::vector<std::string> names;
                auto                    *sys  = FindSystem(world);
                auto                    *inst = sys ? FindInstance(*sys, actor) : nullptr;
                if (inst == nullptr || !inst->bound || !inst->bound->skeleton) {
                    return names;
                }
                const auto &skel = *inst->bound->skeleton;
                names.reserve(skel.GetNumBones());
                for (size_t i = 0; i < skel.GetNumBones(); ++i) {
                    names.emplace_back(skel.GetBoneByIndex(static_cast<BoneIndex>(i))->name.GetStr());
                }
                return names;
            }

            std::vector<AnimationSocketSummary> ListSockets(const World *world, const Uuid &actor) const override
            {
                std::vector<AnimationSocketSummary> out;
                auto                               *sys  = FindSystem(world);
                auto                               *inst = sys ? FindInstance(*sys, actor) : nullptr;
                if (inst == nullptr || !inst->bound || !inst->bound->skeleton) {
                    return out;
                }
                const auto &skel = *inst->bound->skeleton;
                for (const auto &s : skel.GetSockets()) {
                    const auto *b = skel.GetBoneByIndex(s.boneIndex);
                    out.push_back({std::string(s.name.GetStr()), b ? std::string(b->name.GetStr()) : std::string{}, s.localOffset, s.scaleRule,
                                   false});
                }
                for (const auto &ds : inst->dynamicSockets) {
                    out.push_back({std::string(ds.name.GetStr()), ds.boneName, ds.localOffset, ds.scaleRule, true});
                }
                return out;
            }

            AnimationStatus AddDynamicSocket(const World     *world,
                                             const Uuid      &actor,
                                             const Name      &socketName,
                                             const Name      &boneName,
                                             const Transform &localOffset,
                                             SocketScaleRule  scaleRule) override
            {
                auto *sys  = FindSystem(world);
                auto *inst = sys ? FindInstance(*sys, actor) : nullptr;
                if (inst == nullptr || !inst->bound || !inst->bound->skeleton) {
                    return AnimationStatus::Error(AnimationError::InvalidSkeleton, "actor has no bound skeleton");
                }
                const BoneIndex bi = inst->bound->skeleton->FindBoneIndex(boneName);
                if (bi == INVALID_BONE_ID) {
                    return AnimationStatus::Error(AnimationError::InvalidSocket, "unknown bone for dynamic socket");
                }
                for (auto &ds : inst->dynamicSockets) {
                    if (ds.name == socketName) {
                        ds.boneIndex   = bi;
                        ds.boneName    = std::string(boneName.GetStr());
                        ds.localOffset = localOffset;
                        ds.scaleRule   = scaleRule;
                        ++inst->dynamicSocketVersion;
                        return AnimationStatus::Ok();
                    }
                }
                inst->dynamicSockets.push_back({socketName, bi, std::string(boneName.GetStr()), localOffset, scaleRule});
                ++inst->dynamicSocketVersion;
                return AnimationStatus::Ok();
            }

            AnimationStatus RemoveDynamicSocket(const World *world, const Uuid &actor, const Name &socketName) override
            {
                auto *sys  = FindSystem(world);
                auto *inst = sys ? FindInstance(*sys, actor) : nullptr;
                if (inst == nullptr) {
                    return AnimationStatus::Error(AnimationError::InvalidSocket, "actor instance not found");
                }
                const auto it = std::find_if(inst->dynamicSockets.begin(), inst->dynamicSockets.end(),
                                             [&](const DynamicSocketEntry &e) { return e.name == socketName; });
                if (it == inst->dynamicSockets.end()) {
                    return AnimationStatus::Error(AnimationError::InvalidSocket, "dynamic socket not found");
                }
                inst->dynamicSockets.erase(it);
                ++inst->dynamicSocketVersion;
                return AnimationStatus::Ok();
            }

            // -------- IAnimationPoseContributionRegistry --------
            AnimationStatus RegisterPoseContributor(const AnimationPoseBinding                &binding,
                                                    std::shared_ptr<IAnimationPoseContributor> contributor,
                                                    AnimationPoseContributionToken            &out) override
            {
                if (!contributor) {
                    return AnimationStatus::Error(AnimationError::InvalidAsset, "pose contributor cannot be null");
                }
                const auto stage = contributor->GetStage();
                if (!IsValidPoseContributionStage(static_cast<uint32_t>(stage))) {
                    return AnimationStatus::Error(AnimationError::InvalidAsset, "invalid pose contributor stage");
                }
                auto *sys = FindSystem(binding.instance.world);
                if (sys == nullptr || sys->worldEpoch != binding.instance.worldEpoch) {
                    return AnimationStatus::Error(AnimationError::StaleGeneration, "stale world epoch for pose contributor");
                }
                auto *inst = FindInstance(*sys, binding.instance.actor);
                if (inst == nullptr || inst->generation != binding.instance.generation) {
                    return AnimationStatus::Error(AnimationError::StaleGeneration, "stale instance generation for pose contributor");
                }
                if (!inst->bound || (binding.skeleton.asset && inst->bound->skeletonVersion != binding.skeleton)) {
                    return AnimationStatus::Error(AnimationError::InvalidSkeleton, "pose contributor skeleton version mismatch");
                }
                auto &slot = inst->contributors[static_cast<size_t>(stage)];
                if (slot.contributor != nullptr) {
                    return AnimationStatus::Error(AnimationError::InvalidPlayback, "pose contributor stage slot already occupied");
                }
                slot.tokenId     = Uuid::Create();
                slot.contributor = std::move(contributor);
                RefreshContributorFlags(*inst);
                shared->tokenOwners[slot.tokenId] = {binding.instance.world, binding.instance.actor};
                out                               = AnimationPoseContributionToken{slot.tokenId, binding};
                inst->dirtyEval                   = true;
                return AnimationStatus::Ok();
            }

            AnimationStatus UnregisterPoseContributor(const AnimationPoseContributionToken &token) override
            {
                const auto ownerIt = shared->tokenOwners.find(token.id);
                if (ownerIt == shared->tokenOwners.end()) {
                    return AnimationStatus::Error(AnimationError::StaleGeneration, "pose contributor token not found");
                }
                auto *sys  = FindSystem(ownerIt->second.first);
                auto *inst = sys ? FindInstance(*sys, ownerIt->second.second) : nullptr;
                shared->tokenOwners.erase(ownerIt);
                if (inst != nullptr) {
                    for (auto &slot : inst->contributors) {
                        if (slot.tokenId == token.id) {
                            slot.tokenId     = {};
                            slot.contributor.reset();
                            RefreshContributorFlags(*inst);
                            inst->dirtyEval  = true;
                            return AnimationStatus::Ok();
                        }
                    }
                }
                return AnimationStatus::Ok();
            }

            // -------- aurora::ISkeletalPoseSource (Zero Re-eval: Reads Frozen Snapshot Only!) --------
            aurora::SkeletalPoseResult Describe(const void *worldPtr, const Uuid &actor) const override
            {
                aurora::SkeletalPoseResult res;
                auto                      *sys = FindSystem(static_cast<const World *>(worldPtr));
                if (sys == nullptr) {
                    res.state      = aurora::SkeletalPoseState::Error;
                    res.diagnostic = "world has no Animation subsystem";
                    return res;
                }
                auto *inst = FindInstance(*sys, actor);
                if (inst == nullptr) {
                    res.state      = aurora::SkeletalPoseState::Pending;
                    res.diagnostic = "actor has no Animation instance";
                    return res;
                }
                return BuildFrozenPoseResult(*sys, *inst);
            }

            aurora::SkeletalPoseResult Query(const aurora::SkeletalPoseIdentity &identity,
                                             const aurora::SkeletalRigVersion   &expectedSkeleton) const override
            {
                aurora::SkeletalPoseResult res;
                auto                      *sys = FindSystem(static_cast<const World *>(identity.world));
                if (sys == nullptr || sys->worldEpoch != identity.worldEpoch) {
                    res.state      = aurora::SkeletalPoseState::Error;
                    res.diagnostic = "stale skeletal pose world identity";
                    return res;
                }
                auto *inst = FindInstance(*sys, identity.actor);
                if (inst == nullptr || inst->generation != identity.generation) {
                    res.state      = aurora::SkeletalPoseState::Error;
                    res.diagnostic = "stale skeletal pose instance identity";
                    return res;
                }
                res = BuildFrozenPoseResult(*sys, *inst);
                if (res.state == aurora::SkeletalPoseState::Ready && expectedSkeleton.asset && res.skeleton != expectedSkeleton) {
                    res.state      = aurora::SkeletalPoseState::Error;
                    res.diagnostic = "skeleton version mismatch between AnimationComponent and SkeletalMeshComponent";
                }
                return res;
            }

        private:
            AnimationWorldSystemImpl *FindSystem(const World *world) const noexcept
            {
                const auto it = shared->systems.find(world);
                return it != shared->systems.end() ? it->second : nullptr;
            }

            static ActorInstance *FindInstance(AnimationWorldSystemImpl &sys, const Uuid &actor) noexcept
            {
                const auto it = sys.instances.find(actor);
                return it != sys.instances.end() ? it->second.get() : nullptr;
            }

            static Matrix4 ReadActorWorldMatrix(const World *world, const Uuid &actorId)
            {
                if (world == nullptr) {
                    return Matrix4::Identity();
                }
                auto *actor = const_cast<World *>(world)->GetActorByUuid(actorId);
                if (actor == nullptr) {
                    return Matrix4::Identity();
                }
                auto *tr = actor->GetComponent<TransformComponent>();
                return tr ? tr->GetWorldMatrix() : Matrix4::Identity();
            }

            static aurora::SkeletalPoseResult BuildFrozenPoseResult(const AnimationWorldSystemImpl &sys, const ActorInstance &inst)
            {
                aurora::SkeletalPoseResult res;
                res.instance = {sys.world, sys.worldEpoch, inst.actorId, inst.generation};
                res.revision        = inst.poseRevision;
                res.retainedVersion = inst.retainedVersion;
                if (inst.bound) {
                    res.skeleton = {inst.bound->skeletonVersion.asset, inst.bound->skeletonVersion.generation,
                                    inst.bound->skeletonVersion.revision, inst.bound->skeletonVersion.layout};
                }
                if (inst.state == AnimationSourceState::Ready && !inst.frozenModels.empty()) {
                    res.state        = aurora::SkeletalPoseState::Ready;
                    res.models       = inst.frozenModels;
                    res.modelNormals = inst.frozenNormals;
                } else if (inst.state == AnimationSourceState::Error) {
                    res.state      = aurora::SkeletalPoseState::Error;
                    res.diagnostic = inst.diagnostic.message;
                } else {
                    res.state      = aurora::SkeletalPoseState::Pending;
                    res.diagnostic = inst.diagnostic.message;
                }
                return res;
            }

            static AnimationInstanceStatus BuildStatus(const AnimationWorldSystemImpl &sys, const ActorInstance &inst)
            {
                AnimationInstanceStatus st;
                st.handle          = {sys.world, sys.worldEpoch, inst.actorId, inst.generation};
                st.state           = inst.state;
                st.diagnostic      = inst.diagnostic;
                st.poseRevision    = inst.poseRevision;
                st.rate            = inst.rateOverride;
                st.playing         = inst.playingOverride;
                st.retainedVersion = inst.retainedVersion;
                if (inst.bound) {
                    st.skeleton      = inst.bound->skeletonVersion;
                    st.animation     = inst.bound->animationVersion;
                    st.lastRootDelta = inst.bound->lastRootDelta;
                    if (inst.spec.mode == AnimationMode::Clip && inst.bound->clip) {
                        st.time     = inst.bound->player.GetCurrentTime();
                        st.duration = inst.bound->player.GetDuration();
                        st.playing  = inst.bound->player.IsPlaying();
                        st.rate     = inst.bound->player.GetPlayRate();
                    } else if (inst.spec.mode == AnimationMode::Graph && inst.bound->workspace.IsInitialized()) {
                        st.playing   = inst.bound->workspace.IsPlaying();
                        st.rate      = inst.bound->workspace.GetPlayRate();
                        const auto d = inst.bound->workspace.BuildDebugState();
                        st.activeState        = d.activeState;
                        st.destinationState   = d.destinationState;
                        st.transition         = d.transition;
                        st.transitionProgress = d.transitionProgress;
                        for (const auto &[pid, pval] : d.parameters) {
                            std::string pname;
                            if (inst.bound->program) {
                                const uint32_t pIdx = inst.bound->program->FindParameterIndex(pid);
                                pname               = std::string(inst.bound->program->GetParameterName(pIdx));
                            }
                            st.parameters.push_back({pid, std::move(pname), pval});
                        }
                        for (const auto &nd : d.nodes) {
                            st.nodes.push_back({nd.node, nd.time, nd.elapsed, nd.active});
                        }
                    }
                }
                return st;
            }

            void EvaluateImmediate(AnimationWorldSystemImpl &sys, ActorInstance &inst)
            {
                if (!inst.bound || !inst.bound->skeleton) {
                    return;
                }
                AnimationWorkerScratch scratch;
                scratch.Reserve(inst.bound->skeleton->GetNumBones());
                const bool lockRoots = (inst.spec.rootPolicy == AnimationRootPolicy::LockToReference ||
                                        inst.spec.rootPolicy == AnimationRootPolicy::ExtractDelta);
                AnimationStatus status;
                if (inst.spec.mode == AnimationMode::Clip) {
                    EvaluateClipBound(*inst.bound, 0.f, false, lockRoots, inst.actorId, scratch, status);
                } else if (inst.spec.mode == AnimationMode::Graph) {
                    status = inst.bound->workspace.TickControl(0.f);
                    if (status) {
                        status = inst.bound->workspace.EvaluateData(scratch, inst.bound->baseModels, &inst.bound->lastRootDelta, lockRoots);
                    }
                } else {
                    inst.bound->localPose = inst.bound->skeleton->GetRefPos()->transforms;
                    status = AnimPose::ComputeModelMatrices(*inst.bound->skeleton, inst.bound->localPose, Transform::GetIdentity(),
                                                            inst.bound->baseModels);
                }
                if (!status) {
                    inst.diagnostic      = status;
                    inst.retainedVersion = !inst.frozenModels.empty();
                    inst.dirtyEval       = false;
                    return;
                }
                std::vector<Matrix4> models = inst.bound->baseModels;
                std::vector<Matrix4> normals;
                AnimationStatus      cDiag;
                if (ApplyContributorChainRange(inst, sys.world, sys.worldEpoch, 0, inst.contributors.size(), models, normals, cDiag)) {
                    inst.frozenModels    = std::move(models);
                    inst.frozenNormals   = std::move(normals);
                    ++inst.poseRevision;
                    inst.diagnostic      = AnimationStatus::Ok();
                    inst.retainedVersion = false;
                } else {
                    inst.diagnostic      = cDiag;
                    inst.retainedVersion = !inst.frozenModels.empty();
                }
                inst.dirtyEval = false;
            }

            std::shared_ptr<HostSharedState> shared;
        };
    } // namespace

    Uuid AnimationWorldHost::GetComponentType() const
    {
        return TypeInfo<AnimationComponent>::RegisteredId();
    }

    std::unique_ptr<AnimationWorldHost> CreateAnimationWorldHost()
    {
        return std::make_unique<AnimationWorldHostImpl>();
    }

} // namespace sky::animation
