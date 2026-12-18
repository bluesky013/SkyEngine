#include <animation/builder/ClipBuilder.h>
#include <animation/builder/GraphBuilder.h>
#include <animation/builder/SkeletonBuilder.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/interface/IModule.h>

namespace sky::animation {

    class AnimationBuilderModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            auto *mgr = AssetBuilderManager::Get();
            mgr->RegisterBuilder(new SkeletonBuilder());
            mgr->RegisterBuilder(new ClipBuilder());
            mgr->RegisterBuilder(new GraphBuilder());
        }
    };

} // namespace sky::animation

REGISTER_MODULE_TAGGED(sky::animation::AnimationBuilderModule)
