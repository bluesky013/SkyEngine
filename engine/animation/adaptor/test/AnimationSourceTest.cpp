#include <animation/assets/AnimationAsset.h>
#include <animation/world/AnimationClipSource.h>

#include <filesystem>
#include <framework/asset/AssetManager.h>
#include <gtest/gtest.h>

using namespace sky;
using namespace sky::animation;

TEST(AnimationClipSource, PollOwnsExactSnapshotAfterSourceAndRequestAreReleased)
{
    std::error_code error;
    const auto      root = std::filesystem::temp_directory_path(error) / ("sky-clip-source-" + Uuid::Create().ToString());
    ASSERT_FALSE(error);
    {
        NativeFileSystemPtr fs      = new NativeFileSystem(FilePath(root));
        auto               *manager = AssetManager::Get();
        manager->AddAssetProductBundle(new HashedAssetBundle(fs, "clip-source-test"));

        const auto id      = Uuid::Create();
        const auto product = std::static_pointer_cast<Asset<AnimationClip>>(manager->CreateBuildAsset(id, Name("AnimationClip")));
        ASSERT_NE(product, nullptr);

        AnimationClip clip(Name("clip"));
        clip.SetFrameRate(30.f);
        clip.SetSourceFrameCount(30);
        AnimBoneTrack track;
        track.boneName        = Name("root");
        track.position.times  = {0};
        track.position.values = {{1.f, 0.f, 0.f}};
        ASSERT_TRUE(clip.AddTrack(std::move(track)));

        auto &data = product->Data();
        ASSERT_TRUE(data.PopulateFromClip(clip, Uuid{}));
        std::vector<uint8_t> bulk;
        ASSERT_TRUE(data.BuildBulk(bulk));
        product->AddBulk(bulk.data(), bulk.size());
        ASSERT_TRUE(manager->SaveAsset(product, "clip-source-test"));

        auto source = CreateAnimationClipSource();
        ASSERT_NE(source, nullptr);
        auto request = source->Request(id);
        ASSERT_TRUE(request);
        EXPECT_NE(request.Poll().state, AnimationSourceState::Error);

        AssetExecutor::Get()->WaitForAll();
        auto ready = request.Poll();
        ASSERT_EQ(ready.state, AnimationSourceState::Ready) << ready.status.message;

        const auto loaded = manager->FindAsset<AnimationClip>(id);
        ASSERT_NE(loaded, nullptr);
        EXPECT_EQ(ready.version.generation, loaded->GetInstanceId());
        EXPECT_EQ(ready.version.revision, loaded->GetRevision());
        ASSERT_NE(ready.resource, nullptr);
        EXPECT_FLOAT_EQ(ready.resource->GetDuration(), 1.f);

        EXPECT_EQ(source->Request({}).Poll().state, AnimationSourceState::Error);
        source.reset();
        request = {};
        EXPECT_TRUE(ready.assetLease);
        EXPECT_FLOAT_EQ(ready.resource->GetDuration(), 1.f);
        ready = {};
        EXPECT_EQ(AnimationSourceRequest<AnimationClip>{}.Poll().state, AnimationSourceState::Error);
        AssetExecutor::Get()->WaitForAll();
    }
    std::filesystem::remove_all(root, error);
    EXPECT_FALSE(error) << error.message();
}
