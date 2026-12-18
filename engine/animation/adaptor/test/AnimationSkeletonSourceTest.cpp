#include <animation/assets/SkeletonAsset.h>
#include <animation/world/AnimationSkeletonSource.h>

#include <filesystem>
#include <framework/asset/AssetManager.h>
#include <gtest/gtest.h>

using namespace sky;
using namespace sky::animation;

TEST(AnimationSkeletonSource, PollPinsRigInstanceAndLayoutWithoutBlocking)
{
    std::error_code error;
    const auto      root = std::filesystem::temp_directory_path(error) / ("sky-rig-source-" + Uuid::Create().ToString());
    ASSERT_FALSE(error);
    {
        NativeFileSystemPtr fs      = new NativeFileSystem(FilePath(root));
        auto               *manager = AssetManager::Get();
        manager->AddAssetProductBundle(new HashedAssetBundle(fs, "rig-source-test"));

        const auto id      = Uuid::Create();
        const auto product = std::static_pointer_cast<Asset<Skeleton>>(manager->CreateBuildAsset(id, Name("AuroraSkeleton")));
        ASSERT_NE(product, nullptr);
        product->Data().boneData = {{Name("root"), INVALID_BONE_ID}};
        product->Data().refPos.resize(1);
        ASSERT_TRUE(manager->SaveAsset(product, "rig-source-test"));

        auto source = CreateAnimationSkeletonSource();
        ASSERT_NE(source, nullptr);
        auto request = source->Request(id);
        ASSERT_TRUE(request);
        EXPECT_NE(request.Poll().state, AnimationSourceState::Error);

        AssetExecutor::Get()->WaitForAll();
        auto ready = request.Poll();
        ASSERT_EQ(ready.state, AnimationSourceState::Ready) << ready.status.message;

        const auto loaded = manager->FindAsset<Skeleton>(id);
        ASSERT_NE(loaded, nullptr);
        EXPECT_EQ(ready.version.generation, loaded->GetInstanceId());
        EXPECT_EQ(ready.version.revision, loaded->GetRevision());
        EXPECT_EQ(ready.version.layout, ready.resource->GetLayoutSignature());
        EXPECT_EQ(source->Request({}).Poll().state, AnimationSourceState::Error);

        source.reset();
        request = {};
        EXPECT_TRUE(ready.assetLease);
        EXPECT_EQ(ready.version.layout, ready.resource->GetLayoutSignature());
        ready = {};
        EXPECT_EQ(AnimationSourceRequest<Skeleton>{}.Poll().state, AnimationSourceState::Error);

        auto rigSource = CreateSkeletalRigSource();
        ASSERT_NE(rigSource, nullptr);
        EXPECT_EQ(rigSource->ResolveRig({}).state, aurora::SkeletalPoseState::Error);
        const auto resolved = rigSource->ResolveRig(id);
        ASSERT_EQ(resolved.state, aurora::SkeletalPoseState::Ready) << resolved.diagnostic;
        EXPECT_EQ(resolved.version.asset, id);
        EXPECT_EQ(resolved.version.generation, loaded->GetInstanceId());
        EXPECT_EQ(resolved.version.revision, loaded->GetRevision());
        ASSERT_EQ(resolved.targetLayout.paths.size(), 1u);
        EXPECT_EQ(resolved.targetLayout.paths[0], "root");
        EXPECT_EQ(resolved.targetLayout.referenceModels.size(), 1u);
        rigSource.reset();
        AssetExecutor::Get()->WaitForAll();
    }
    std::filesystem::remove_all(root, error);
    EXPECT_FALSE(error) << error.message();
}
