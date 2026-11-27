#include <animation/assets/SkeletonAssetReflection.h>
#include <aurora/adaptor/assets/AuroraAssetReflection.h>
#include <aurora/cook/image/ImageCookSettings.h>
#include <content/assets/ContentReflection.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    sky::content::RegisterContentAssets(sky::SerializationContext::Get());
    sky::animation::RegisterSkeletonAssetTypes(sky::SerializationContext::Get());
    sky::aurora::RegisterAuroraAssetTypes(sky::SerializationContext::Get());
    sky::aurora::cook::RegisterImageCookSettings();
    return RUN_ALL_TESTS();
}
