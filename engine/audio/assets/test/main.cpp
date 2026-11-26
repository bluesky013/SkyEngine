//
// Created on 2026/11/26.
//

#include <audio/AudioAssetReflection.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    sky::RegisterAudioAssetTypes(sky::SerializationContext::Get());
    return RUN_ALL_TESTS();
}
