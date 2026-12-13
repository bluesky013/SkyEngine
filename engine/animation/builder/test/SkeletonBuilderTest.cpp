#include <animation/assets/SkeletonAsset.h>
#include <animation/builder/SkeletonBuilder.h>
#include <core/file/FileSystem.h>
#include <framework/asset/AssetManager.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <string>

using namespace sky;
using namespace sky::aurora;

namespace {
    class SkeletonProductFiles final : public NativeFileSystem {
    public:
        using NativeFileSystem::NativeFileSystem;
        bool                fail = false;
        FileOperationStatus ReplaceFileAtomic(const FilePath &from, const FilePath &to) const override
        {
            return fail && to.FileName().ends_with(".bin") ? FileOperationStatus{FileOperationError::IOError, "injected skeleton commit failure"}
                                                           : NativeFileSystem::ReplaceFileAtomic(from, to);
        }
    };
} // namespace

TEST(SkeletonBuilder, StandaloneRecookPreservesPublishedIdentityAndSnapshots)
{
    std::error_code error;
    const auto      root = std::filesystem::temp_directory_path(error) / ("sky-rig-builder-" + Uuid::Create().ToString());
    ASSERT_FALSE(error);
    {
        CounterPtr<SkeletonProductFiles> fs      = new SkeletonProductFiles(FilePath(root));
        auto                            *manager = AssetManager::Get();
        manager->AddAssetProductBundle(new HashedAssetBundle(fs, "rig-snapshot-test"));
        AssetBuildRequest request;
        request.assetInfo       = new AssetSourceInfo;
        request.assetInfo->uuid = Uuid::Create();
        request.assetInfo->path = "test.skeleton";
        request.assetInfo->ext  = ".skeleton";
        request.bundle = request.target = "rig-snapshot-test";
        const auto write                = [&](int translation, int parent) {
            const auto json = "{\"bones\":[{\"name\":\"root\",\"parent\":" + std::to_string(parent) + ",\"translation\":[" +
                              std::to_string(translation) + ",0,0]}]}";
            request.file      = fs->CreateOrOpenFile("test.skeleton");
            const auto output = request.file->WriteAsArchive();
            EXPECT_TRUE(output->SaveRaw(json.data(), json.size()));
        };
        AuroraSkeletonBuilder builder;
        AssetBuildResult      result{};
        EXPECT_EQ(builder.QueryType(".skeleton"), "AuroraSkeleton");
        write(1, -1);
        builder.Request(request, result);
        ASSERT_EQ(result.retCode, AssetBuildRetCode::SUCCESS) << result.error;
        const auto first = manager->LoadAsset<Skeleton>(request.assetInfo->uuid);
        ASSERT_NE(first, nullptr);
        first->BlockUntilLoaded();
        ASSERT_TRUE(first->IsLoaded());
        EXPECT_EQ(first->GetUuid(), request.assetInfo->uuid);
        EXPECT_EQ(first->GetType(), Name("AuroraSkeleton"));
        EXPECT_EQ(first->Data().version, 1U);
        const auto firstRig = FetchOrCreateSkeletonByAsset(first);
        ASSERT_NE(firstRig, nullptr);
        write(2, -1);
        builder.Request(request, result);
        ASSERT_EQ(result.retCode, AssetBuildRetCode::SUCCESS) << result.error;
        const auto second = manager->LoadAsset<Skeleton>(request.assetInfo->uuid);
        ASSERT_NE(second, nullptr);
        second->BlockUntilLoaded();
        ASSERT_TRUE(second->IsLoaded());
        EXPECT_NE(first.get(), second.get());
        EXPECT_EQ(second->GetUuid(), request.assetInfo->uuid);
        const auto secondRig = FetchOrCreateSkeletonByAsset(second);
        ASSERT_NE(secondRig, nullptr);
        EXPECT_FLOAT_EQ(firstRig->GetRefPos()->transforms[0].translation.x, 1.f);
        EXPECT_FLOAT_EQ(secondRig->GetRefPos()->transforms[0].translation.x, 2.f);
        write(3, 0);
        builder.Request(request, result);
        EXPECT_EQ(result.retCode, AssetBuildRetCode::FAILED);
        EXPECT_EQ(manager->LoadAsset<Skeleton>(request.assetInfo->uuid).get(), second.get());
        fs->fail = true;
        write(4, -1);
        builder.Request(request, result);
        EXPECT_EQ(result.retCode, AssetBuildRetCode::FAILED);
        EXPECT_EQ(manager->LoadAsset<Skeleton>(request.assetInfo->uuid).get(), second.get());
        AssetExecutor::Get()->WaitForAll();
    }
    std::filesystem::remove_all(root, error);
    EXPECT_FALSE(error) << error.message();
}

TEST(SkeletonBuilder, RejectsMissingSourceBeforeCreatingProduct)
{
    AuroraSkeletonBuilder builder;
    AssetBuildRequest     request;
    AssetBuildResult      result{};
    builder.Request(request, result);
    EXPECT_EQ(result.retCode, AssetBuildRetCode::FAILED);
    EXPECT_FALSE(result.error.empty());

    request.assetInfo       = new AssetSourceInfo;
    request.assetInfo->uuid = Uuid::Create();
    builder.Request(request, result);
    EXPECT_EQ(result.retCode, AssetBuildRetCode::FAILED);
    EXPECT_EQ(AssetManager::Get()->FindAsset<Skeleton>(request.assetInfo->uuid), nullptr);
}
