#include <animation/IAnimationClipSource.h>
#include <animation/IAnimationSkeletonSource.h>
#include <animation/world/AnimationClipSource.h>
#include <animation/world/AnimationComponent.h>
#include <animation/world/AnimationSkeletonSource.h>
#include <animation/world/AnimationWorldHost.h>
#include <framework/interface/IModule.h>
#include <framework/interface/Interface.h>
#include <framework/world/WorldSubSystemRegistry.h>

namespace sky::animation {
    class AnimationWorldModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            AnimationComponent::Reflect(SerializationContext::Get());
        }
        bool Init(const StartArguments &) override
        {
            if (host) {
                return true;
            }
            if (Interface<IAnimationInstanceControl>::Get()->GetApi() || Interface<IAnimationPoseContributionRegistry>::Get()->GetApi() ||
                Interface<aurora::ISkeletalPoseSource>::Get()->GetApi() || WorldSubSystemRegistry::Get().IsRegistered(Name(ANIMATION_WORLD_SYSTEM)) ||
                Interface<IAnimationClipSource>::Get()->GetApi() || Interface<IAnimationSkeletonSource>::Get()->GetApi()) {
                return false;
            }
            auto nextClips     = content::CreateAnimationClipSource();
            auto nextSkeletons = aurora::CreateAnimationSkeletonSource();
            auto nextHost      = CreateAnimationWorldHost();
            if (!nextClips || !nextSkeletons || !nextHost) {
                return false;
            }
            WorldSubSystemRegistration registration;
            registration.factory = [this](World &, const Any &) { return host->CreateSystem(); };
            if (!WorldSubSystemRegistry::Get().Register(Name(ANIMATION_WORLD_SYSTEM), std::move(registration))) {
                return false;
            }
            clips     = std::move(nextClips);
            skeletons = std::move(nextSkeletons);
            host      = std::move(nextHost);
            Interface<IAnimationClipSource>::Get()->Register(*clips);
            Interface<IAnimationSkeletonSource>::Get()->Register(*skeletons);
            Interface<IAnimationInstanceControl>::Get()->Register(*host);
            Interface<IAnimationPoseContributionRegistry>::Get()->Register(*host);
            Interface<aurora::ISkeletalPoseSource>::Get()->Register(*host);
            return true;
        }
        void Shutdown() override
        {
            if (!host) {
                return;
            }
            WorldSubSystemRegistry::Get().Unregister(Name(ANIMATION_WORLD_SYSTEM));
            if (Interface<IAnimationInstanceControl>::Get()->GetApi() == host.get()) {
                Interface<IAnimationInstanceControl>::Get()->UnRegister();
            }
            if (Interface<IAnimationPoseContributionRegistry>::Get()->GetApi() == host.get()) {
                Interface<IAnimationPoseContributionRegistry>::Get()->UnRegister();
            }
            if (Interface<aurora::ISkeletalPoseSource>::Get()->GetApi() == host.get()) {
                Interface<aurora::ISkeletalPoseSource>::Get()->UnRegister();
            }
            if (Interface<IAnimationClipSource>::Get()->GetApi() == clips.get()) {
                Interface<IAnimationClipSource>::Get()->UnRegister();
            }
            if (Interface<IAnimationSkeletonSource>::Get()->GetApi() == skeletons.get()) {
                Interface<IAnimationSkeletonSource>::Get()->UnRegister();
            }
            host->Drain();
            host.reset();
            clips.reset();
            skeletons.reset();
        }

    private:
        std::unique_ptr<AnimationWorldHost>       host;
        std::unique_ptr<IAnimationClipSource>     clips;
        std::unique_ptr<IAnimationSkeletonSource> skeletons;
    };
} // namespace sky::animation
REGISTER_MODULE_TAGGED(sky::animation::AnimationWorldModule)
