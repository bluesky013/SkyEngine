//
// Created on 2026/11/26.
//

#include <audio/AudioAssetReflection.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>

namespace sky {
    class AudioMetadataModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            RegisterAudioAssetTypes(SerializationContext::Get());
        }
    };
} // namespace sky

REGISTER_MODULE_TAGGED(sky::AudioMetadataModule)
