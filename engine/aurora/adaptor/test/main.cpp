#include <animation/assets/SkeletonAssetReflection.h>
#include <aurora/adaptor/AuroraReflection.h>
#include <aurora/adaptor/assets/AuroraAssetReflection.h>
#include <aurora/shader/ShaderCacheService.h>
#include <content/assets/ContentReflection.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    sky::aurora::ShaderCacheService::Get().SetMemoryOnlyCacheEnabled(true);
    sky::content::RegisterContentAssets(sky::SerializationContext::Get());
    sky::animation::RegisterSkeletonAssetTypes(sky::SerializationContext::Get());
    sky::aurora::RegisterAuroraAssetTypes(sky::SerializationContext::Get());
    sky::aurora::RegisterAuroraRuntimeTypes(sky::SerializationContext::Get());
    return RUN_ALL_TESTS();
}
