#pragma once

#include <animation/AnimationSourceTypes.h>
#include <animation/core/AnimationEvent.h>
#include <animation/graph/GraphDefinition.h>
#include <core/math/Transform.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sky {
    class World;

    enum class AnimationMode : uint8_t {
        Clip = 0,
        Graph,
        ReferencePose,
        END
    };

    constexpr bool IsValidAnimationMode(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(AnimationMode::END);
    }

    enum class AnimationRootPolicy : uint8_t {
        KeepInPose = 0,
        LockToReference,
        ExtractDelta,
        END
    };

    constexpr bool IsValidAnimationRootPolicy(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(AnimationRootPolicy::END);
    }

    enum class AnimationControlOp : uint8_t {
        Play = 0,
        Pause,
        Stop,
        Seek,
        SetRate,
        Reload,
        EvaluateNow,
        END
    };

    constexpr bool IsValidAnimationControlOp(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(AnimationControlOp::END);
    }

    struct AnimationInstanceHandle {
        const World *world = nullptr;
        Uuid         worldEpoch;
        Uuid         actor;
        Uuid         generation;
        bool         operator==(const AnimationInstanceHandle &) const = default;
    };

    struct AnimationParameterState {
        Uuid           id;
        std::string    name;
        AnimationParam value;
    };

    struct AnimationNodePlayback {
        Uuid   node;
        float  time    = 0.f;
        double elapsed = 0.0;
        bool   active  = false;
    };

    struct AnimationInstanceStatus {
        Uuid                                 activeState;
        Uuid                                 destinationState;
        Uuid                                 transition;
        float                                transitionProgress = 0.f;
        std::vector<AnimationParameterState> parameters;
        std::vector<AnimationNodePlayback>   nodes;

        AnimationInstanceHandle handle;
        AnimationSourceState    state = AnimationSourceState::Pending;
        AnimationStatus         diagnostic;
        AnimationAssetVersion   skeleton;
        AnimationAssetVersion   animation;
        uint64_t                poseRevision    = 0;
        float                   time            = 0.f;
        float                   duration        = 0.f;
        float                   rate            = 1.f;
        bool                    playing         = false;
        bool                    retainedVersion = false;
        Transform               lastRootDelta;
    };

    struct AnimationWorldTelemetry {
        uint32_t activeInstances  = 0;
        uint32_t evaluatedCount   = 0;
        uint32_t attachmentCount  = 0;
        uint32_t parallelChunks   = 0;
        bool     serialFallback   = true;
        double   evalCpuMs        = 0.0;
        double   commitCpuMs      = 0.0;
        std::vector<AnimationInstanceStatus> instances;
    };

    class IAnimationInstanceControl {
    public:
        virtual ~IAnimationInstanceControl() = default;

        virtual Uuid GetComponentType() const
        {
            return {};
        }
        virtual std::string_view GetWorldSystemName() const
        {
            return {};
        }

        // Main-thread calls only. Handles become stale after detach, reset, or binding changes.
        virtual AnimationInstanceStatus Find(const World *world, const Uuid &actor) const                                                         = 0;
        virtual AnimationStatus         Control(const AnimationInstanceHandle &instance, AnimationControlOp op, float value = 0.f)                = 0;
        virtual AnimationStatus         SetParameter(const AnimationInstanceHandle &instance, const Uuid &parameter, const AnimationParam &value) = 0;

        // Optional extended controls (default-implemented for lightweight mock providers in tests).
        virtual AnimationStatus SetParameterByName(const AnimationInstanceHandle &, std::string_view, const AnimationParam &)
        {
            return AnimationStatus::Error(AnimationError::Unsupported, "SetParameterByName not supported");
        }
        virtual AnimationStatus FireTrigger(const AnimationInstanceHandle &, std::string_view)
        {
            return AnimationStatus::Error(AnimationError::Unsupported, "FireTrigger not supported");
        }
        virtual AnimationWorldTelemetry CollectTelemetry(const World *) const
        {
            return {};
        }
        virtual std::vector<animation::AnimFiredEvent> ConsumeActorEvents(const World *, const Uuid &) const
        {
            return {};
        }
    };

} // namespace sky
