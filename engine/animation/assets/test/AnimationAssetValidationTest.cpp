#include <animation/assets/AnimationAsset.h>
#include <animation/assets/GraphAsset.h>

#include <core/archive/MemoryStreamArchive.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

using namespace sky;
using namespace sky::animation;

namespace {

    class MemoryClipAsset : public Asset<AnimationClip> {
    public:
        void Bind(std::vector<uint8_t> value)
        {
            bulk.clear();
            if (!value.empty()) {
                AddBulk(value.data(), value.size());
            }
        }
    };

    AnimBoneTrack ConstantTrack()
    {
        AnimBoneTrack track;
        track.boneName        = Name("root");
        track.position.times  = {0, 10, 60};
        track.position.values = {Vector3(2.f), Vector3(2.f), Vector3(2.f)};
        return track;
    }

} // namespace

TEST(AnimationAssetValidation, AnimJsonAndV4ProductRoundTripPreserveExplicitFrameCount)
{
    AnimationClip srcClip(Name("constant"));
    srcClip.SetFrameRate(30.f);
    srcClip.SetSourceFrameCount(90u);
    ASSERT_TRUE(srcClip.AddTrack(ConstantTrack()));

    std::string animJson;
    ASSERT_TRUE(WriteAnimJsonSource(srcClip, Uuid{}, AnimAclBuildHint{}, animJson));

    AnimationClip    parsed;
    Uuid             skelId;
    AnimAclBuildHint hint;
    ASSERT_TRUE(ParseAnimJsonSource(animJson, parsed, skelId, hint));
    EXPECT_EQ(parsed.GetFrameCount(), 90u);
    parsed.CompressAllPlateaus();

    AnimationClipAssetData data;
    ASSERT_TRUE(data.PopulateFromClip(parsed, skelId, hint));
    std::vector<uint8_t> bulk;
    ASSERT_TRUE(data.BuildBulk(bulk));
    EXPECT_EQ(data.channels[0].posTimes.size, sizeof(AnimTimeKey));

    OMemoryArchive      header;
    BinaryOutputArchive writer(header);
    data.Save(writer);

    IMemoryArchive     headerInput(header.Data(), header.Size());
    BinaryInputArchive headerReader(headerInput);
    auto               asset = std::make_shared<MemoryClipAsset>();
    asset->Data().Load(headerReader);
    ASSERT_TRUE(asset->Data().IsLoadValid()) << asset->Data().validation.message;
    asset->Bind(std::move(bulk));

    AnimationStatus status;
    const auto      clip = FetchOrCreateAnimationClipByAsset(asset, &status);
    ASSERT_TRUE(status) << status.message;
    ASSERT_NE(clip, nullptr);
    EXPECT_EQ(clip->GetFrameCount(), 90u);
    EXPECT_FLOAT_EQ(clip->GetDuration(), 90.f / 30.f);
}

TEST(AnimationAssetValidation, ObsoleteProductFailsWithRecookDiagnostic)
{
    OMemoryArchive      bytes;
    BinaryOutputArchive writer(bytes);
    writer.SaveValue(2U);
    IMemoryArchive              stream(bytes.Data(), bytes.Size());
    auto                        asset = std::make_shared<Asset<AnimationClip>>();
    AssetHandler<AnimationClip> handler;
    EXPECT_FALSE(handler.Load(stream, asset));
    EXPECT_EQ(asset->Data().validation.error, AnimationError::UnsupportedVersion);
    EXPECT_NE(asset->Data().validation.message.find("recook"), std::string::npos);

    AnimationStatus status;
    EXPECT_EQ(FetchOrCreateAnimationClipByAsset(asset, &status), nullptr);
    EXPECT_EQ(status.error, AnimationError::UnsupportedVersion);
}

TEST(AnimationAssetValidation, InvalidBulkSlicesFailSafely)
{
    auto  asset = std::make_shared<MemoryClipAsset>();
    auto &data  = asset->Data();
    data.frameRate        = 30.f;
    data.sourceFrameCount = 61;
    data.sourceTracks.push_back(ConstantTrack());
    std::vector<uint8_t> bulk;
    ASSERT_TRUE(data.BuildBulk(bulk));
    asset->Bind(bulk);

    data.channels[0].posValues.size -= 1;
    AnimationStatus status;
    EXPECT_EQ(FetchOrCreateAnimationClipByAsset(asset, &status), nullptr);
    EXPECT_FALSE(status);

    ASSERT_TRUE(data.BuildBulk(bulk));
    data.channels[0].posTimes.offset = UINT32_MAX;
    EXPECT_EQ(FetchOrCreateAnimationClipByAsset(asset, &status), nullptr);

    ASSERT_TRUE(data.BuildBulk(bulk));
    bulk.pop_back();
    asset->Bind(bulk);
    EXPECT_EQ(FetchOrCreateAnimationClipByAsset(asset, &status), nullptr);
}

TEST(AnimationAssetValidation, GraphSourceStrictEnumAndModifyBoneDefaults)
{
    // Unknown blendMode string must be rejected instead of silently defaulting.
    const std::string badBlendJson = R"json({
        "version": 3,
        "nodes": [
            {"id": "11111111-1111-4111-8111-111111111111", "kind": "Blend2", "blendMode": "InvalidMode"}
        ]
    })json";
    GraphSource parsed;
    EXPECT_FALSE(ParseGraphSource(badBlendJson, parsed));

    // ModifyBone without explicit modifyScale defaults scale to (1,1,1), not (0,0,0).
    const std::string modifyBoneJson = R"json({
        "version": 3,
        "nodes": [
            {"id": "22222222-2222-4222-8222-222222222222", "kind": "ModifyBone", "boneName": "Head"}
        ]
    })json";
    GraphSource modifyParsed;
    const auto  st = ParseGraphSource(modifyBoneJson, modifyParsed);
    ASSERT_TRUE(st) << (st.diagnostics.empty() ? "" : st.diagnostics.front().message);
    ASSERT_EQ(modifyParsed.definition.nodes.size(), 1u);
    EXPECT_FLOAT_EQ(modifyParsed.definition.nodes[0].modifyDelta.scale.x, 1.f);
    EXPECT_FLOAT_EQ(modifyParsed.definition.nodes[0].modifyDelta.scale.y, 1.f);
    EXPECT_FLOAT_EQ(modifyParsed.definition.nodes[0].modifyDelta.scale.z, 1.f);

    // Zero-length modifyRotation quaternion must be rejected.
    const std::string badQuatJson = R"json({
        "version": 3,
        "nodes": [
            {"id": "33333333-3333-4333-8333-333333333333", "kind": "ModifyBone", "boneName": "Head", "modifyRotation": [0, 0, 0, 0]}
        ]
    })json";
    GraphSource badQuatParsed;
    EXPECT_FALSE(ParseGraphSource(badQuatJson, badQuatParsed));
}
