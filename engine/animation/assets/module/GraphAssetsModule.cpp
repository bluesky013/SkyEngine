#include <animation/assets/ClipAssetReflection.h>
#include <animation/assets/GraphAsset.h>
#include <animation/assets/SkeletonAssetReflection.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>

namespace sky::animation {

    class GraphAssetsModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            RegisterClipAssetTypes(SerializationContext::Get());
            RegisterGraphAssets(SerializationContext::Get());
            RegisterSkeletonAssetTypes(SerializationContext::Get());
        }
    };

} // namespace sky::animation

REGISTER_MODULE_TAGGED(sky::animation::GraphAssetsModule)
