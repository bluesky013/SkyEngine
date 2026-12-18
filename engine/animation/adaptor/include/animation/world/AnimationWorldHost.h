#pragma once

#include <animation/IAnimationInstanceControl.h>
#include <animation/IAnimationPoseContributor.h>
#include <animation/IAnimationPoseQuery.h>
#include <animation/assets/AnimationComponentData.h>
#include <aurora/renderer/ISkeletalPoseSource.h>
#include <framework/world/World.h>

#include <memory>

namespace sky::animation {

    inline constexpr const char *ANIMATION_WORLD_SYSTEM = "Animation";

    class AnimationWorldHost : public IAnimationInstanceControl,
                               public IAnimationPoseQuery,
                               public IAnimationPoseContributionRegistry,
                               public aurora::ISkeletalPoseSource {
    public:
        Uuid             GetComponentType() const override;
        std::string_view GetWorldSystemName() const override
        {
            return ANIMATION_WORLD_SYSTEM;
        }
        virtual std::unique_ptr<IWorldSubSystem> CreateSystem()                                          = 0;
        virtual std::unique_ptr<IWorldSubSystem> CreateSystem(const AnimationWorldConfig &config)        = 0;
        virtual void                             SetForceSerialEval(bool serial)                         = 0;
        virtual void                             Drain()                                                 = 0;
    };

    std::unique_ptr<AnimationWorldHost> CreateAnimationWorldHost();

} // namespace sky::animation
