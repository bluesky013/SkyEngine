#include <animation/assets/SkeletonAssetReflection.h>

#include <animation/assets/SkeletonAsset.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/SerializationContext.h>

namespace sky::animation {
    void RegisterSkeletonAssetTypes(SerializationContext *context)
    {
        context->Register<aurora::SkeletonAssetData>("SkeletonAssetData")
            .BinLoad<&aurora::SkeletonAssetData::Load>()
            .BinSave<&aurora::SkeletonAssetData::Save>();
        AssetManager::Get()->RegisterAssetHandler<Skeleton>();
    }
} // namespace sky::animation
