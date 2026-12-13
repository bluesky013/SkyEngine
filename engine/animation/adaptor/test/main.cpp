#include <animation/assets/ClipAssetReflection.h>
#include <animation/assets/GraphAsset.h>
#include <animation/assets/SkeletonAssetReflection.h>
#include <animation/world/AnimationComponent.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    sky::ContentReflection(sky::SerializationContext::Get());
    sky::animation::RegisterGraphAssets(sky::SerializationContext::Get());
    sky::animation::RegisterSkeletonAssetTypes(sky::SerializationContext::Get());
    sky::animation::AnimationComponent::Reflect(sky::SerializationContext::Get());
    return RUN_ALL_TESTS();
}
