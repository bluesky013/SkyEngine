#pragma once

#include "AnimationEvalScheduler.h"
#include "SocketAttachmentResolver.h"

#include <animation/IAnimationClipSource.h>
#include <animation/IAnimationPoseQuery.h>
#include <animation/IAnimationSkeletonSource.h>
#include <animation/assets/AnimationComponentData.h>
#include <animation/assets/GraphAsset.h>
#include <animation/core/AnimationMath.h>
#include <animation/core/AnimationPlayer.h>
#include <animation/core/AnimationPose.h>
#include <animation/graph/CompiledProgram.h>
#include <animation/world/AnimationWorldHost.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sky {
    class Actor;
    class World;
}

namespace sky::animation {

    class AnimationComponent;
    class AnimationWorldSystemImpl;

    struct BindingSpec {
        AnimationMode                           mode       = AnimationMode::Clip;
        Uuid                                    skeleton;
        Uuid                                    clip;
        Uuid                                    graph;
        AnimationRootPolicy                     rootPolicy = AnimationRootPolicy::KeepInPose;
        AnimLodTier                             lodTier    = AnimLodTier::Full;
        bool                                    autoplay   = true;
        bool                                    loop       = true;
        float                                   playRate   = 1.f;
        std::vector<AnimationParameterOverride> parameters;

        bool SameAssetBinding(const BindingSpec &o) const
        {
            return mode == o.mode && skeleton == o.skeleton && clip == o.clip && graph == o.graph;
        }
        bool SameAssetBinding(const AnimationComponentData &d) const
        {
            return mode == d.mode && skeleton == d.skeleton && clip == d.clip && graph == d.graph;
        }
        bool SameRuntimeConfig(const AnimationComponentData &d) const
        {
            return loop == d.loop && rootPolicy == d.rootPolicy && lodTier == d.lodTier && playRate == d.playRate && parameters == d.parameters;
        }
    };

    struct DynamicSocketEntry {
        Name            name;
        BoneIndex       boneIndex = INVALID_BONE_ID;
        std::string     boneName;
        Transform       localOffset;
        SocketScaleRule scaleRule = SocketScaleRule::InheritBone;
    };

    struct ContributorSlot {
        Uuid                                       tokenId;
        std::shared_ptr<IAnimationPoseContributor> contributor;
    };

    struct ProgramCacheKey {
        Uuid     graphGen;
        uint64_t graphRev         = 0;
        Uuid     skelGen;
        uint64_t skelRev          = 0;
        uint64_t skelLayout       = 0;
        uint64_t clipVersionsHash = 0;
        bool     operator==(const ProgramCacheKey &) const = default;
    };

    struct ProgramCacheHash {
        size_t operator()(const ProgramCacheKey &k) const noexcept
        {
            uint64_t h = HashInit();
            h          = HashBytes(h, &k.graphGen, sizeof(k.graphGen));
            h          = HashBytes(h, &k.graphRev, sizeof(k.graphRev));
            h          = HashBytes(h, &k.skelGen, sizeof(k.skelGen));
            h          = HashBytes(h, &k.skelRev, sizeof(k.skelRev));
            h          = HashBytes(h, &k.skelLayout, sizeof(k.skelLayout));
            h          = HashBytes(h, &k.clipVersionsHash, sizeof(k.clipVersionsHash));
            return static_cast<size_t>(h);
        }
    };

    struct PendingRequests {
        AnimationSourceRequest<Skeleton>                                skeletonReq;
        AnimationSourceRequest<AnimationClip>                           clipReq;
        std::shared_ptr<Asset<GraphAsset>>                              graphAsset;
        std::unordered_map<Uuid, AnimationSourceRequest<AnimationClip>> graphClipReqs;
        bool                                                            graphClipsRequested = false;
        bool                                                            active              = false;
    };

    struct BoundRuntime {
        std::shared_ptr<const void>              skeletonLease;
        std::shared_ptr<const void>              clipLease;
        std::shared_ptr<const void>              graphLease;
        std::vector<std::shared_ptr<const void>> graphClipLeases;
        std::vector<AnimationAssetVersion>       graphClipVersions;

        AnimationAssetVersion skeletonVersion;
        AnimationAssetVersion animationVersion;
        SkeletonPtr           skeleton;

        AnimClipPtr             clip;
        BoundClipLayout         clipLayout;
        AnimationSequencePlayer player;

        std::shared_ptr<const CompiledAnimationProgram> program;
        AnimationInstanceWorkspace                      workspace;

        std::vector<Transform> localPose;
        std::vector<Matrix4>   baseModels;
        std::vector<Matrix4>   workerModels;
        std::vector<Matrix4>   workerNormals;
        std::vector<Matrix4>   commitModels;
        std::vector<Matrix4>   commitNormals;
        AnimEventQueue         clipEvents;
        Transform              lastRootDelta;
    };

    struct ActorInstance {
        Uuid                          actorId;
        Uuid                          attachmentId;
        Uuid                          generation;
        BindingSpec                   spec;
        PendingRequests               pending;
        std::unique_ptr<BoundRuntime> bound;

        AnimationSourceState state                     = AnimationSourceState::Pending;
        AnimationStatus      diagnostic;
        bool                 retainedVersion           = false;
        bool                 dirtyEval                 = true;
        bool                 hasWorkerContributors     = false;
        bool                 hasMainThreadContributors = false;
        size_t               firstMainThreadStage      = static_cast<size_t>(PoseContributionStage::END);
        uint32_t             lodTickCounter            = 0;
        uint64_t             seenTick                  = 0;
        uint64_t             dynamicSocketVersion      = 0;
        uint64_t             observedSkelSerial        = 0;
        uint64_t             observedClipSerial        = 0;
        uint64_t             observedMgrSerial         = 0;

        uint64_t                    poseRevision = 0;
        std::vector<Matrix4>        frozenModels;
        std::vector<Matrix4>        frozenNormals;
        std::vector<AnimFiredEvent> lastEvents;

        std::array<ContributorSlot, static_cast<size_t>(PoseContributionStage::END)> contributors;
        std::vector<DynamicSocketEntry>                                              dynamicSockets;

        bool  playingOverride = true;
        float rateOverride    = 1.f;
    };

    struct HostSharedState {
        AnimationEvalScheduler                                                                                scheduler;
        std::unordered_map<const World *, AnimationWorldSystemImpl *>                                         systems;
        std::unordered_map<ProgramCacheKey, std::weak_ptr<const CompiledAnimationProgram>, ProgramCacheHash> programCache;
        std::unordered_map<Uuid, std::pair<const World *, Uuid>>                                              tokenOwners;
    };

    BindingSpec    ReadSpec(const AnimationComponent &comp);
    AnimationParam OverrideToParam(const AnimationParameterOverride &ov);
    bool           EvaluateClipBound(BoundRuntime           &b,
                                     float                   deltaTime,
                                     bool                    advanceClock,
                                     bool                    lockRoots,
                                     const Uuid             &actorId,
                                     AnimationWorkerScratch &scratch,
                                     AnimationStatus        &outStatus);
    bool           ApplyContributorChainRange(ActorInstance        &inst,
                                              const World          *world,
                                              const Uuid           &worldEpoch,
                                              size_t                beginStage,
                                              size_t                endStage,
                                              std::vector<Matrix4> &inOutModels,
                                              std::vector<Matrix4> &inOutNormals,
                                              AnimationStatus      &outDiag);
    void           RefreshContributorFlags(ActorInstance &inst) noexcept;

    class AnimationWorldSystemImpl final : public IWorldSubSystem {
    public:
        AnimationWorldSystemImpl(std::shared_ptr<HostSharedState> inShared, const AnimationWorldConfig &inConfig);
        ~AnimationWorldSystemImpl() override;

        void OnAttachToWorld(World &inWorld) override;
        void OnDetachFromWorld(World &inWorld) override;
        void OnWorldReset(World &inWorld) override;
        void StartSimulation() override;
        void StopSimulation() override;
        void Tick(float deltaTime) override;

        void ClearInstances();
        void StartRequests(ActorInstance &inst);
        void PollPending(ActorInstance &inst);
        void FinalizeCandidate(ActorInstance &inst, std::unique_ptr<BoundRuntime> candidate);
        void SetHostQuery(const IAnimationPoseQuery *query) noexcept { hostQuery = query; }

        struct EvalWork {
            ActorInstance  *inst                      = nullptr;
            bool            advanceClock              = false;
            bool            skipPoseEval              = false;
            bool            lockRoots                 = false;
            bool            hasWorkerContributors     = false;
            bool            hasMainThreadContributors = false;
            bool            hasWorkerNormals          = false;
            AnimationStatus status;
        };

        World                                                    *world      = nullptr;
        Uuid                                                      worldEpoch;
        bool                                                      simulating = false;
        std::shared_ptr<HostSharedState>                          shared;
        AnimationWorldConfig                                      worldConfig;
        const IAnimationPoseQuery                                *hostQuery  = nullptr;
        std::unordered_map<Uuid, std::unique_ptr<ActorInstance>>  instances;
        std::vector<EvalWork>                                     workList;
        std::vector<Actor *>                                      attachedActors;
        SocketAttachmentResolver                                  attachmentResolver;
        uint64_t                                                  tickStamp  = 0;

        EvalBatchStats lastEvalStats;
        double         lastCommitCpuMs     = 0.0;
        uint32_t       lastAttachmentCount = 0;
    };

} // namespace sky::animation
