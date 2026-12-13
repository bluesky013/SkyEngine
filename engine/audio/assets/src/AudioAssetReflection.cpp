//
// Created on 2026/11/26.
//

#include <audio/AudioAssetReflection.h>

#include <audio/AudioClipAsset.h>
#include <audio/AudioComponentData.h>
#include <core/hash/Fnv1a.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/WorldSubSystemRegistry.h>

namespace sky {

    void RegisterAudioAssetTypes(SerializationContext *context)
    {
        context->Register<AudioLoadMode>("AudioLoadMode").Enum(AudioLoadMode::InMemory, "InMemory").Enum(AudioLoadMode::Streaming, "Streaming");

        context->Register<AttenuationModel>("AttenuationModel")
            .Enum(AttenuationModel::None, "None")
            .Enum(AttenuationModel::Inverse, "Inverse")
            .Enum(AttenuationModel::Linear, "Linear")
            .Enum(AttenuationModel::Exponential, "Exponential");

        context->Register<AudioClipDesc>("AudioClipDesc")
            .Member<&AudioClipDesc::source>("source")
            .Member<&AudioClipDesc::loadMode>("loadMode")
            .Member<&AudioClipDesc::defaultBus>("defaultBus")
            .Member<&AudioClipDesc::loop>("loop")
            .Member<&AudioClipDesc::duration>("duration")
            .Member<&AudioClipDesc::channels>("channels")
            .Member<&AudioClipDesc::sampleRate>("sampleRate");

        context->Register<AudioClipData>("AudioClipData")
            .Member<&AudioClipData::desc>("desc")
            .BinLoad<&AudioClipData::Load>()
            .BinSave<&AudioClipData::Save>();

        context->Register<AudioSourceData>("AudioSourceData")
            .Member<&AudioSourceData::clip>("clip")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<AudioClip>::ASSET_TYPE))
            .Member<&AudioSourceData::volume>("volume")
            .Member<&AudioSourceData::pitch>("pitch")
            .Member<&AudioSourceData::loop>("loop")
            .Member<&AudioSourceData::playOnStart>("playOnStart")
            .Member<&AudioSourceData::spatialBlend>("spatialBlend")
            .Member<&AudioSourceData::minDistance>("minDistance")
            .Member<&AudioSourceData::maxDistance>("maxDistance")
            .Member<&AudioSourceData::bus>("bus");
        context->Register<AudioListenerData>("AudioListenerData").Member<&AudioListenerData::active>("active");

        const bool source = ComponentFactory::Get()->RegisterPersistentDataType<AudioSourceData>(kAudioSourceComponentName);
        SKY_ASSERT(source);
        const bool listener = ComponentFactory::Get()->RegisterPersistentDataType<AudioListenerData>(kAudioListenerComponentName);
        SKY_ASSERT(listener);
        const bool subsystem = WorldSubSystemRegistry::Get().RegisterPersistentSchema(Name("Audio"), {});
        SKY_ASSERT(subsystem);

        AssetManager::Get()->RegisterAssetHandler<AudioClip>();
    }

} // namespace sky
