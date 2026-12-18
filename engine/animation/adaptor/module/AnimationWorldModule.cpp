#include <animation/IAnimationClipSource.h>
#include <animation/IAnimationInstanceControl.h>
#include <animation/IAnimationPoseContributor.h>
#include <animation/IAnimationPoseQuery.h>
#include <animation/IAnimationSkeletonSource.h>
#include <animation/world/AnimationClipSource.h>
#include <animation/world/AnimationComponent.h>
#include <animation/world/AnimationSkeletonSource.h>
#include <animation/world/AnimationWorldHost.h>
#include <animation/world/SocketAttachmentComponent.h>
#include <aurora/renderer/ISkeletalPoseSource.h>
#include <framework/interface/IModule.h>
#include <framework/interface/Interface.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include <memory>

namespace sky::animation {

    class AnimationWorldModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            auto *ctx = SerializationContext::Get();
            AnimationComponent::Reflect(ctx);
            SocketAttachmentComponent::Reflect(ctx);
        }

        bool Init(const StartArguments &) override
        {
            if (initialized) {
                return true;
            }
            if (Interface<IAnimationClipSource>::Get()->GetApi() != nullptr ||
                Interface<IAnimationSkeletonSource>::Get()->GetApi() != nullptr ||
                Interface<IAnimationInstanceControl>::Get()->GetApi() != nullptr ||
                Interface<IAnimationPoseQuery>::Get()->GetApi() != nullptr ||
                Interface<IAnimationPoseContributionRegistry>::Get()->GetApi() != nullptr ||
                Interface<aurora::ISkeletalPoseSource>::Get()->GetApi() != nullptr ||
                WorldSubSystemRegistry::Get().IsRegistered(Name(ANIMATION_WORLD_SYSTEM))) {
                return false;
            }

            clipSource     = CreateAnimationClipSource();
            skeletonSource = CreateAnimationSkeletonSource();
            host           = CreateAnimationWorldHost();
            if (!clipSource || !skeletonSource || !host) {
                clipSource.reset();
                skeletonSource.reset();
                host.reset();
                return false;
            }

            WorldSubSystemRegistration reg;
            reg.configType        = TypeInfoObj<AnimationWorldConfig>::Get()->RtInfo();
            reg.makeDefaultConfig = [] { return Any(std::in_place_type<AnimationWorldConfig>); };
            reg.validate          = [](const Any &config, std::string &error) {
                const auto *value = config.GetAsConst<AnimationWorldConfig>();
                if (config && !value) {
                    error = "Animation World config requires AnimationWorldConfig";
                    return false;
                }
                return ValidateAnimationWorldConfig(value ? *value : AnimationWorldConfig{}, error);
            };
            reg.collectAssetReferences = [](const Any &config, std::vector<AssetProductReference> &out, std::string &error) {
                const auto *value = config.GetAsConst<AnimationWorldConfig>();
                if (config && !value) {
                    error = "Animation World config requires AnimationWorldConfig";
                    return false;
                }
                if (!ValidateAnimationWorldConfig(value ? *value : AnimationWorldConfig{}, error)) {
                    return false;
                }
                out.clear();
                return true;
            };
            reg.factory = [raw = host.get()](World &, const Any &config) -> std::unique_ptr<IWorldSubSystem> {
                const auto *cfg = config.GetAsConst<AnimationWorldConfig>();
                if (config && !cfg) {
                    return {};
                }
                const AnimationWorldConfig effective = cfg ? *cfg : AnimationWorldConfig{};
                return raw->CreateSystem(effective);
            };
            const bool registeredSub = WorldSubSystemRegistry::Get().Register(Name(ANIMATION_WORLD_SYSTEM), std::move(reg));
            if (!registeredSub) {
                clipSource.reset();
                skeletonSource.reset();
                host.reset();
                return false;
            }

            Interface<IAnimationClipSource>::Get()->Register(*clipSource);
            Interface<IAnimationSkeletonSource>::Get()->Register(*skeletonSource);
            Interface<IAnimationInstanceControl>::Get()->Register(*host);
            Interface<IAnimationPoseQuery>::Get()->Register(*host);
            Interface<IAnimationPoseContributionRegistry>::Get()->Register(*host);
            Interface<aurora::ISkeletalPoseSource>::Get()->Register(*host);
            initialized = true;
            return true;
        }

        void Shutdown() override
        {
            if (!initialized) {
                return;
            }
            initialized = false;
            WorldSubSystemRegistry::Get().Unregister(Name(ANIMATION_WORLD_SYSTEM));

            if (Interface<IAnimationClipSource>::Get()->GetApi() == clipSource.get()) {
                Interface<IAnimationClipSource>::Get()->UnRegister();
            }
            if (Interface<IAnimationSkeletonSource>::Get()->GetApi() == skeletonSource.get()) {
                Interface<IAnimationSkeletonSource>::Get()->UnRegister();
            }
            if (Interface<IAnimationInstanceControl>::Get()->GetApi() == host.get()) {
                Interface<IAnimationInstanceControl>::Get()->UnRegister();
            }
            if (Interface<IAnimationPoseQuery>::Get()->GetApi() == host.get()) {
                Interface<IAnimationPoseQuery>::Get()->UnRegister();
            }
            if (Interface<IAnimationPoseContributionRegistry>::Get()->GetApi() == host.get()) {
                Interface<IAnimationPoseContributionRegistry>::Get()->UnRegister();
            }
            if (Interface<aurora::ISkeletalPoseSource>::Get()->GetApi() == host.get()) {
                Interface<aurora::ISkeletalPoseSource>::Get()->UnRegister();
            }

            if (host) {
                host->Drain();
            }
            host.reset();
            skeletonSource.reset();
            clipSource.reset();
        }

    private:
        std::unique_ptr<IAnimationClipSource>     clipSource;
        std::unique_ptr<IAnimationSkeletonSource> skeletonSource;
        std::unique_ptr<AnimationWorldHost>       host;
        bool                                      initialized = false;
    };

} // namespace sky::animation

REGISTER_MODULE_TAGGED(sky::animation::AnimationWorldModule)
