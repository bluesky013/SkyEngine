#include <animation/assets/SkeletonAsset.h>
#include <core/archive/MemoryStreamArchive.h>
#include <gtest/gtest.h>

using namespace sky;
using namespace sky::animation;

TEST(SkeletonAsset, V2BinaryAndJsonRoundTripPreserveSocketsAndHumanoidMap)
{
    SkeletonAssetData data;
    data.boneData = {{Name("root"), INVALID_BONE_ID}, {Name("hand_r"), 0}};
    data.refPos.resize(2);
    data.refPos[1].translation = Vector3(0.4f, 1.1f, 0.f);
    data.sockets.push_back({Name("weapon_r"), Name("hand_r"), Transform::GetIdentity(), SocketScaleRule::IgnoreBoneScale});
    data.humanoidMap.push_back({HumanoidBoneSlot::Hips, Name("root")});
    data.humanoidMap.push_back({HumanoidBoneSlot::RightHand, Name("hand_r")});

    OMemoryArchive      bytes;
    BinaryOutputArchive writer(bytes);
    data.Save(writer);

    IMemoryArchive     stream(bytes.Data(), bytes.Size());
    BinaryInputArchive reader(stream);
    auto               asset = std::make_shared<Asset<Skeleton>>();
    asset->Data().Load(reader);
    ASSERT_TRUE(asset->Data().IsLoadValid()) << asset->Data().validation.message;
    EXPECT_EQ(asset->Data().version, SkeletonAssetData::CURRENT_VERSION);
    ASSERT_EQ(asset->Data().sockets.size(), 1u);
    EXPECT_EQ(asset->Data().sockets[0].scaleRule, SocketScaleRule::IgnoreBoneScale);
    ASSERT_EQ(asset->Data().humanoidMap.size(), 2u);

    AnimationStatus status;
    const auto      skeleton = FetchOrCreateSkeletonByAsset(asset, &status);
    ASSERT_TRUE(status) << status.message;
    ASSERT_NE(skeleton, nullptr);
    EXPECT_NE(skeleton->FindSocket(Name("weapon_r")), nullptr);
    EXPECT_EQ(skeleton->FindHumanoidBone(HumanoidBoneSlot::RightHand), 1);

    // JSON `.skeleton` round-trip.
    std::string json;
    ASSERT_TRUE(WriteSkeletonSource(data, json));
    SkeletonData parsed;
    ASSERT_TRUE(ParseSkeletonSource(json, parsed));
    EXPECT_EQ(parsed.boneData.size(), 2u);
    ASSERT_EQ(parsed.sockets.size(), 1u);
    EXPECT_EQ(parsed.sockets[0].name, Name("weapon_r"));
    ASSERT_EQ(parsed.humanoidMap.size(), 2u);
}

TEST(SkeletonAsset, RejectsCyclesOversizedCountAndTruncatedStreams)
{
    SkeletonAssetData bad;
    bad.boneData = {{Name("a"), 1}, {Name("b"), 0}};
    bad.refPos.resize(2);
    OMemoryArchive      badBytes;
    BinaryOutputArchive badWriter(badBytes);
    bad.Save(badWriter);
    IMemoryArchive     badStream(badBytes.Data(), badBytes.Size());
    BinaryInputArchive badReader(badStream);
    auto               asset = std::make_shared<Asset<Skeleton>>();
    asset->Data().Load(badReader);
    EXPECT_FALSE(asset->Data().IsLoadValid());
    AnimationStatus status;
    EXPECT_EQ(FetchOrCreateSkeletonByAsset(asset, &status), nullptr);
    EXPECT_EQ(status.error, AnimationError::InvalidSkeleton);

    OMemoryArchive      oversized;
    BinaryOutputArchive writer(oversized);
    writer.SaveValue(SkeletonAssetData::CURRENT_VERSION);
    writer.SaveValue(UINT32_MAX);
    IMemoryArchive     stream(oversized.Data(), oversized.Size());
    BinaryInputArchive reader(stream);
    SkeletonAssetData  loaded;
    loaded.Load(reader);
    EXPECT_FALSE(loaded.IsLoadValid());
    EXPECT_TRUE(loaded.boneData.empty());
}
