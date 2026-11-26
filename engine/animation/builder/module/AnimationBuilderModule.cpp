#include <animation/builder/ClipBuilder.h>
#include <animation/builder/GraphBuilder.h>
#include <animation/builder/SkeletonBuilder.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>

namespace sky::animation {
    class AnimationBuilderModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            AssetBuilderManager::Get()->RegisterBuilder(new sky::builder::AnimationBuilder());
            AssetBuilderManager::Get()->RegisterBuilder(new GraphBuilder());
            AssetBuilderManager::Get()->RegisterBuilder(new sky::aurora::AuroraSkeletonBuilder());
        }
        bool Init(const StartArguments &) override
        {
            return true;
        }
    };
} // namespace sky::animation
REGISTER_MODULE_TAGGED(sky::animation::AnimationBuilderModule)
