#include <animation/assets/ClipAssetReflection.h>
#include <animation/assets/SkeletonAssetReflection.h>
#include <aurora/adaptor/assets/AuroraAssetReflection.h>
#include <aurora/cook/image/ImageCookSettings.h>
#include <content/assets/ContentReflection.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    auto *ctx = sky::SerializationContext::Get();
    sky::content::RegisterContentAssets(ctx);
    sky::animation::RegisterClipAssetTypes(ctx);
    sky::animation::RegisterSkeletonAssetTypes(ctx);
    sky::aurora::RegisterAuroraAssetTypes(ctx);
    sky::aurora::cook::RegisterImageCookSettings();
    return RUN_ALL_TESTS();
}
