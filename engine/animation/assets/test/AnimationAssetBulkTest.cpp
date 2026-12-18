#include <animation/assets/AnimationAsset.h>
#include <animation/assets/SkinRigRecipe.h>

#include <core/archive/MemoryStreamArchive.h>
#include <core/math/Vector3.h>
#include <framework/asset/AssetManager.h>
#include <framework/asset/AssetProductBundle.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using namespace sky;
using namespace sky::animation;

TEST(AnimationAssetBulkTest, ClipBulkRoundTripAndCaching)
{
    const auto bundleRoot = std::filesystem::temp_directory_path() / ("sky_anim_clip_bulk_" + Uuid::Create().ToString());
    std::filesystem::remove_all(bundleRoot);
    {
        NativeFileSystemPtr bundleFs = new NativeFileSystem(FilePath((bundleRoot / "b").string()));
        AssetManager::Get()->AddAssetProductBundle(new HashedAssetBundle(bundleFs, "clipbulk"));

        const Uuid id    = Uuid::Create();
        const Uuid rigId = Uuid::Create();

        {
            auto asset = std::static_pointer_cast<Asset<AnimationClip>>(
                AssetManager::Get()->CreateBuildAsset(id, Name(AssetTraits<AnimationClip>::ASSET_TYPE.data())));
            ASSERT_NE(asset, nullptr);

            AnimationClip clip(Name("walk"));
            clip.SetFrameRate(30.f);
            clip.SetSourceFrameCount(11);

            AnimBoneTrack root;
            root.boneName        = Name("root");
            root.position.times  = {0, 10};
            root.position.values = {Vector3(0.f, 0.f, 0.f), Vector3(1.f, 2.f, 3.f)};
            ASSERT_TRUE(clip.AddTrack(std::move(root)));

            AnimFloatCurveTrack curve;
            curve.curveName   = Name("speed_curve");
            curve.keys.times  = {0, 10};
            curve.keys.values = {0.f, 1.f};
            ASSERT_TRUE(clip.AddCurve(std::move(curve)));
            ASSERT_TRUE(clip.AddEvent({0.1f, Name("Footstep"), "{\"foot\":\"L\"}"}));

            auto &data = asset->Data();
            ASSERT_TRUE(data.PopulateFromClip(clip, rigId));
            std::vector<uint8_t> bulk;
            ASSERT_TRUE(data.BuildBulk(bulk));
            ASSERT_EQ(data.channels.size(), 1u);
            ASSERT_EQ(data.curves.size(), 1u);
            ASSERT_EQ(data.events.size(), 1u);

            asset->AddBulk(bulk.data(), bulk.size());
            ASSERT_TRUE(AssetManager::Get()->SaveAsset(asset, "clipbulk"));
        }

        auto loaded = AssetManager::Get()->LoadAsset<AnimationClip>(id);
        ASSERT_NE(loaded, nullptr);
        loaded->BlockUntilLoaded();
        ASSERT_TRUE(loaded->IsLoaded());

        AnimationStatus status;
        auto            first  = FetchOrCreateAnimationClipByAsset(loaded, &status);
        auto            second = FetchOrCreateAnimationClipByAsset(loaded, &status);
        ASSERT_TRUE(status) << status.message;
        ASSERT_NE(first, nullptr);
        EXPECT_EQ(first.Get(), second.Get()); // Cached immutable instance reused!
        EXPECT_FLOAT_EQ(first->GetFrameRate(), 30.f);
        EXPECT_EQ(first->GetFrameCount(), 11u);
        EXPECT_EQ(first->GetCurves().size(), 1u);
        EXPECT_EQ(first->GetEvents().size(), 1u);
        EXPECT_NEAR(first->SampleCurve(Name("speed_curve"), 5.f / 30.f), 0.5f, 1e-4f);

        loaded.reset();
        AssetExecutor::Get()->WaitForAll();
    }
    std::error_code ec;
    std::filesystem::remove_all(bundleRoot, ec);
}

TEST(AnimationAssetBulkTest, AnimJsonAndSkinRigRoundTrip)
{
    AnimationClip clip(Name("Wave"));
    clip.SetFrameRate(30.f);
    clip.SetSourceFrameCount(16);
    AnimBoneTrack arm;
    arm.boneName        = Name("arm_r");
    arm.position.times  = {0, 15};
    arm.position.values = {Vector3(0.f), Vector3(0.f, 0.5f, 0.f)};
    arm.rotation.times  = {0, 15};
    arm.rotation.values = {Quaternion{}, Quaternion(0.5f, Vector3(0.f, 0.f, 1.f))};
    ASSERT_TRUE(clip.AddTrack(std::move(arm)));
    ASSERT_TRUE(clip.AddEvent({0.25f, Name("WavePeak"), "{}"}));

    const Uuid       skelId = Uuid::Create();
    AnimAclBuildHint hint;
    hint.enabled          = true;
    hint.errorThreshold   = 0.004f;
    hint.compressionLevel = 3;

    std::string json;
    ASSERT_TRUE(WriteAnimJsonSource(clip, skelId, hint, json));

    AnimationClip    parsed;
    Uuid             parsedSkel;
    AnimAclBuildHint parsedHint;
    const auto       parseStatus = ParseAnimJsonSource(json, parsed, parsedSkel, parsedHint);
    ASSERT_TRUE(parseStatus) << parseStatus.message;
    EXPECT_EQ(parsedSkel, skelId);
    EXPECT_EQ(parsed.GetFrameCount(), 16u);
    EXPECT_FLOAT_EQ(parsed.GetFrameRate(), 30.f);
    EXPECT_EQ(parsed.GetTracks().size(), 1u);
    EXPECT_EQ(parsed.GetEvents().size(), 1u);
    EXPECT_NEAR(parsedHint.errorThreshold, 0.004f, 1e-5f);
    EXPECT_EQ(parsedHint.compressionLevel, 3u);

    // .skinrig JSON round-trip.
    SkinRigRecipeData recipe;
    recipe.sourceMesh          = Uuid::Create();
    recipe.skeleton            = skelId;
    recipe.solverMode          = "geodesic_voxel";
    recipe.defaultRadius       = 0.12f;
    recipe.smoothingIterations = 3;
    recipe.mirrorX             = true;
    recipe.partBindings.push_back({"torso", "spine"});
    recipe.envelopes.push_back({"spine", 0.2f, 2.5f, Vector3(0.f, 0.3f, 0.f)});
    recipe.overrides.push_back({"sphere", "hand_r", 1.f, Vector3(0.5f, 1.f, 0.f), 0.1f, {}});

    std::string rigJson;
    ASSERT_TRUE(WriteSkinRigRecipe(recipe, rigJson));
    SkinRigRecipeData decoded;
    ASSERT_TRUE(ParseSkinRigRecipe(rigJson, decoded));
    EXPECT_EQ(decoded.sourceMesh, recipe.sourceMesh);
    EXPECT_EQ(decoded.skeleton, recipe.skeleton);
    EXPECT_EQ(decoded.solverMode, "geodesic_voxel");
    EXPECT_EQ(decoded.smoothingIterations, 3u);
    EXPECT_TRUE(decoded.mirrorX);
    ASSERT_EQ(decoded.partBindings.size(), 1u);
    ASSERT_EQ(decoded.envelopes.size(), 1u);
    ASSERT_EQ(decoded.overrides.size(), 1u);
}
