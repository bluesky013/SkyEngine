#include <animation/assets/ClipAssetReflection.h>
#include <animation/assets/GraphAsset.h>
#include <animation/assets/SkeletonAssetReflection.h>
#include <animation/world/AnimationComponent.h>
#include <animation/world/SocketAttachmentComponent.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    auto *ctx = sky::SerializationContext::Get();
    sky::animation::RegisterClipAssetTypes(ctx);
    sky::animation::RegisterGraphAssets(ctx);
    sky::animation::RegisterSkeletonAssetTypes(ctx);
    sky::animation::AnimationComponent::Reflect(ctx);
    sky::animation::SocketAttachmentComponent::Reflect(ctx);
    return RUN_ALL_TESTS();
}
