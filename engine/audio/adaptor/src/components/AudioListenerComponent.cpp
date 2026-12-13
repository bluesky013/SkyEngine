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
        REGISTER_BEGIN(AudioListenerComponent, context)
        REGISTER_MEMBER(active, SetActive, IsActive);

        ComponentFactory::Get()->RegisterComponent<AudioListenerComponent>("Audio", {Name(AudioSystem::NAME.data())});
    }

} // namespace sky
