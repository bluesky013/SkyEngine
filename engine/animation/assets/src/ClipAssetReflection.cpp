#include <animation/assets/ClipAssetReflection.h>

#include <animation/assets/AnimationAsset.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/SerializationContext.h>

namespace sky::animation {

    void RegisterClipAssetTypes(SerializationContext *context)
    {
        context->Register<AnimationClipAssetData>("AnimationClipAssetData")
            .BinLoad<&AnimationClipAssetData::Load>()
            .BinSave<&AnimationClipAssetData::Save>();
        AssetManager::Get()->RegisterAssetHandler<AnimationClip>();
    }

} // namespace sky::animation
