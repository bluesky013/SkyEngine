//
// Created on 2026/11/26.
//

#include <audio/AudioAssetReflection.h>
#include <audio/components/AudioListenerComponent.h>
#include <audio/components/AudioSourceComponent.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    auto *context = sky::SerializationContext::Get();
    sky::RegisterAudioAssetTypes(context);
    sky::AudioSourceComponent::Reflect(context);
    sky::AudioListenerComponent::Reflect(context);
    return RUN_ALL_TESTS();
}
