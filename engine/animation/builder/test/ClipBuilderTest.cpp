#include <animation/assets/AnimationAsset.h>
#include <animation/assets/SkeletonAsset.h>
#include <animation/builder/ClipBuilder.h>
#include <animation/builder/SkeletonBuilder.h>

#include <core/archive/MemoryStreamArchive.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <gtest/gtest.h>

#include <filesystem>

using namespace sky;
using namespace sky::animation;

namespace {

    class ClipProductFileSystem : public NativeFileSystem {
    public:
        using NativeFileSystem::NativeFileSystem;
        bool                failCommit = false;
        FileOperationStatus ReplaceFileAtomic(const FilePath &from, const FilePath &to) const override
        {
            if (failCommit && to.FileName().ends_with(".bin")) {
                return {FileOperationError::IOError, "injected clip publish failure"};
            }
            return NativeFileSystem::ReplaceFileAtomic(from, to);
        }
    };

} // namespace

TEST(AnimationBuilderTest, AnimJsonAndLegacyClipCookWithAclAndTransactionalRecook)
{
    std::error_code error;
    const auto      root = std::filesystem::temp_directory_path(error) / ("sky-clip-builder-" + Uuid::Create().ToString());
    ASSERT_FALSE(error);
    {
        CounterPtr<ClipProductFileSystem> filesystem = new ClipProductFileSystem(FilePath(root));
        auto                             *manager    = AssetManager::Get();
        manager->AddAssetProductBundle(new HashedAssetBundle(filesystem, "transactional-clip"));

        // Cook a skeleton product so ClipBuilder can run hierarchical ACL2 compression on `.anim`.
        const Uuid skelId = Uuid::Create();
        {
            AssetBuildRequest skelReq;
            skelReq.bundle = skelReq.target = "transactional-clip";
            skelReq.assetInfo               = new AssetSourceInfo;
            skelReq.assetInfo->uuid         = skelId;
            skelReq.assetInfo->path         = "hero.skeleton";
            skelReq.assetInfo->ext          = ".skeleton";
            const std::string skelJson      = R"({"bones":[{"name":"root","parent":-1},{"name":"arm","parent":0,"translation":[0,1,0]}]})";
            skelReq.file                    = filesystem->CreateOrOpenFile("hero.skeleton");
            auto out                        = skelReq.file->WriteAsArchive();
            ASSERT_TRUE(out->SaveRaw(skelJson.data(), skelJson.size()));
            out->Flush();

            SkeletonBuilder  sb;
            AssetBuildResult sres{};
            sb.Request(skelReq, sres);
            ASSERT_EQ(sres.retCode, AssetBuildRetCode::SUCCESS) << sres.error;
        }

        const auto        id = Uuid::Create();
        AssetBuildRequest request;
        request.bundle          = "transactional-clip";
        request.target          = request.bundle;
        request.assetInfo       = new AssetSourceInfo;
        request.assetInfo->uuid = id;
        request.assetInfo->path = "walk.anim";
        request.assetInfo->ext  = ".anim";

        const auto writeAnim = [&](float translation) {
            AnimationClip clip(Name("walk"));
            clip.SetFrameRate(30.f);
            clip.SetSourceFrameCount(31);
            AnimBoneTrack track;
            track.boneName        = Name("root");
            track.position.times  = {0, 30};
            track.position.values = {Vector3(translation, 0.f, 0.f), Vector3(translation, 0.f, 0.f)};
            ASSERT_TRUE(clip.AddTrack(std::move(track)));
            std::string      json;
            AnimAclBuildHint hint;
            hint.enabled = true;
            ASSERT_TRUE(WriteAnimJsonSource(clip, skelId, hint, json));
            request.file = filesystem->CreateOrOpenFile("walk.anim");
            auto output  = request.file->WriteAsArchive();
            ASSERT_TRUE(output->SaveRaw(json.data(), json.size()));
            output->Flush();
        };

        ClipBuilder      builder;
        AssetBuildResult result{};
        EXPECT_EQ(builder.QueryType(".anim"), "AnimationClip");
        EXPECT_TRUE(builder.QueryType(".clip").empty());

        writeAnim(1.f);
        builder.Request(request, result);
        ASSERT_EQ(result.retCode, AssetBuildRetCode::SUCCESS) << result.error;

        const auto first = manager->LoadAsset<AnimationClip>(id);
        ASSERT_NE(first, nullptr);
        first->BlockUntilLoaded();
        ASSERT_TRUE(first->IsLoaded());

        AnimationStatus status;
        const auto      firstClip = FetchOrCreateAnimationClipByAsset(first, &status);
        ASSERT_TRUE(status) << status.message;
        ASSERT_NE(firstClip, nullptr);
        EXPECT_EQ(firstClip->GetFrameCount(), 31u);
#if SKY_ANIMATION_ACL
        EXPECT_EQ(first->Data().encoding, ClipTrackEncoding::Acl);
        EXPECT_TRUE(firstClip->HasCompressedPayload());
#endif

        writeAnim(2.f);
        builder.Request(request, result);
        ASSERT_EQ(result.retCode, AssetBuildRetCode::SUCCESS) << result.error;
        const auto second = manager->LoadAsset<AnimationClip>(id);
        ASSERT_NE(second, nullptr);
        second->BlockUntilLoaded();
        EXPECT_NE(first.get(), second.get());

        // Publish failure preserves previous snapshot.
        filesystem->failCommit = true;
        writeAnim(3.f);
        builder.Request(request, result);
        EXPECT_EQ(result.retCode, AssetBuildRetCode::FAILED);
        EXPECT_EQ(manager->LoadAsset<AnimationClip>(id).get(), second.get());
        filesystem->failCommit = false;

        AssetExecutor::Get()->WaitForAll();
    }
    std::filesystem::remove_all(root, error);
    EXPECT_FALSE(error) << error.message();
}
