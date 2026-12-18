#include <animation/assets/SkeletonAssetReflection.h>

#include <animation/assets/SkeletonAsset.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/SerializationContext.h>

namespace sky::animation {

    void RegisterSkeletonAssetTypes(SerializationContext *context)
    {
        context->Register<SkeletonAssetData>("SkeletonAssetData")
            .BinLoad<&SkeletonAssetData::Load>()
            .BinSave<&SkeletonAssetData::Save>();
        AssetManager::Get()->RegisterAssetHandler<Skeleton>();
    }

} // namespace sky::animation
