#pragma once

#include <animation/acl/AnimationCompressedClip.h>
#include <animation/core/AnimationClip.h>
#include <animation/core/AnimationEvent.h>
#include <animation/core/AnimationStatus.h>
#include <animation/core/Skeleton.h>
#include <animation/graph/GraphDefinition.h>
#include <core/math/Matrix4.h>
#include <core/math/Transform.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace sky::animation {

    // Per-worker thread scratch buffer (bound to ThreadPool::ThreadContext or stack).
    // Enables zero-allocation, lock-free parallel evaluation across instances.
    struct AnimationWorkerScratch {
        AclDecompressionScratch aclScratch;
        std::vector<Matrix4>    models;
        std::vector<Transform>  tempPoseA;
        std::vector<Transform>  tempPoseB;

        void Reserve(size_t maxBones = ANIM_MAX_BONE);
    };

    struct GraphNodeDebug {
        Uuid   node;
        float  time    = 0.f;
        double elapsed = 0.0;
        bool   active  = false;
    };

    struct GraphDebugState {
        Uuid                                       activeState;
        Uuid                                       destinationState;
        Uuid                                       transition;
        float                                      transitionProgress = 0.f;
        std::vector<std::pair<Uuid, AnimationParam>> parameters;
        std::vector<GraphNodeDebug>                nodes;
    };

    using ClipResolverFn = std::function<AnimClipPtr(const Uuid &)>;

    // Immutable, shareable compiled graph program bound to a specific Skeleton and Clip set.
    // Multiple actor instances share one CompiledAnimationProgram concurrently without locks.
    class CompiledAnimationProgram {
    public:
        struct Impl;
        ~CompiledAnimationProgram();

        static std::shared_ptr<const CompiledAnimationProgram> Compile(const CookedGraph   &graph,
                                                                       const SkeletonPtr   &skeleton,
                                                                       const ClipResolverFn &resolveClip,
                                                                       AnimationStatus      *outStatus = nullptr);

        const SkeletonPtr &GetSkeleton() const noexcept;
        uint64_t           GetSkeletonLayout() const noexcept;
        uint32_t           GetNumParameters() const noexcept;
        uint32_t           GetNumNodes() const noexcept;
        uint32_t           GetNumStates() const noexcept;
        uint32_t           GetNumSlots() const noexcept;
        BoneIndex          GetLocomotionRootBone() const noexcept;

        // Parameter lookup helpers (immutable).
        uint32_t         FindParameterIndex(const Uuid &id) const noexcept;
        uint32_t         FindParameterIndexByName(std::string_view name) const noexcept;
        std::string_view GetParameterName(uint32_t index) const noexcept;

        const Impl &GetImpl() const noexcept { return *impl; }

    private:
        explicit CompiledAnimationProgram(std::unique_ptr<Impl> inImpl);
        std::unique_ptr<Impl> impl;
    };

    // Per-instance preallocated mutable execution workspace.
    // All buffers are allocated once at Initialize(); EvaluateData() performs zero heap allocations.
    class AnimationInstanceWorkspace {
    public:
        struct Impl;
        AnimationInstanceWorkspace();
        ~AnimationInstanceWorkspace();
        AnimationInstanceWorkspace(AnimationInstanceWorkspace &&) noexcept;
        AnimationInstanceWorkspace &operator=(AnimationInstanceWorkspace &&) noexcept;
        AnimationInstanceWorkspace(const AnimationInstanceWorkspace &)            = delete;
        AnimationInstanceWorkspace &operator=(const AnimationInstanceWorkspace &) = delete;

        AnimationStatus Initialize(std::shared_ptr<const CompiledAnimationProgram> program);
        void            ResetToEntry(bool preserveParameters = true);
        bool            IsInitialized() const noexcept;

        // Control plane operations (parameter updates, playback control, montage slot triggers).
        AnimationStatus SetParameter(const Uuid &id, const AnimationParam &value);
        AnimationStatus SetParameterByName(std::string_view name, const AnimationParam &value);
        AnimationStatus FireTrigger(const Uuid &id);
        AnimationStatus FireTriggerByName(std::string_view name);
        AnimationStatus PlayMontageSlot(std::string_view slotName,
                                        const AnimClipPtr &clip,
                                        float              blendIn  = 0.1f,
                                        float              blendOut = 0.15f,
                                        float              playRate = 1.f);
        void            StopMontageSlot(std::string_view slotName);

        void  SetPlaying(bool playing) noexcept;
        bool  IsPlaying() const noexcept;
        bool  SetPlayRate(float rate) noexcept;
        float GetPlayRate() const noexcept;

        // Control plane tick: advances clocks, state machines, transitions, sync groups, and collects events.
        // Worker-safe when no external thread mutates this workspace concurrently.
        AnimationStatus TickControl(float deltaTime);

        // Pure data plane evaluation: samples clips/blendspaces, blends layers/caches/slots, runs IK,
        // updates inertialization decay, and computes model-space bone matrices + root delta. Zero heap allocations.
        AnimationStatus EvaluateData(AnimationWorkerScratch &scratch,
                                     std::vector<Matrix4>   &outModels,
                                     Transform              *outRootDelta = nullptr,
                                     bool                    lockRootsToReference = false);

        // Local pose, event queue, root motion, and debug telemetry accessors.
        std::span<const Transform> GetFinalLocalPose() const noexcept;
        const AnimEventQueue      &GetEventQueue() const noexcept;
        const Transform           &GetLastRootDelta() const noexcept;
        GraphDebugState            BuildDebugState() const;

        const std::shared_ptr<const CompiledAnimationProgram> &GetProgram() const noexcept;

    private:
        std::unique_ptr<Impl> impl;
    };

} // namespace sky::animation
