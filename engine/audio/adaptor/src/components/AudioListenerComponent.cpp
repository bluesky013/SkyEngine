//
// Created on 2026/09/21.
//

#include <audio/components/AudioListenerComponent.h>

#include <audio/AudioSystem.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>

namespace sky {

    void AudioListenerComponent::Reflect(SerializationContext *context)
    {
        context->Register<AudioListenerComponent>(kAudioListenerComponentName);
        ComponentFactory::Get()->RegisterComponent<AudioListenerComponent>("Audio", {Name(AudioSystem::NAME.data())});
    }

} // namespace sky
