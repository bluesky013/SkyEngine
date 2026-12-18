#include <animation/acl/AnimationCompressedClip.h>
#include <animation/authoring/AnimationClipCompressor.h>
#include <animation/core/AnimationClip.h>
#include <animation/core/Skeleton.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace sky;
using namespace sky::animation;

namespace {

    SkeletonPtr MakeChainSkeleton(uint32_t numBones)
    {
        SkeletonData data;
        data.boneData.resize(numBones);
        data.refPos.resize(numBones);
        for (uint32_t i = 0; i < numBones; ++i) {
            data.boneData[i].name        = Name(("B" + std::to_string(i)).c_str());
            data.boneData[i].parentIndex = i == 0 ? INVALID_BONE_ID : static_cast<BoneIndex>(i - 1);
            data.refPos[i]               = Transform::GetIdentity();
            if (i > 0) {
                data.refPos[i].translation = Vector3(0.f, 0.4f, 0.f);
            }
        }
        return Skeleton::BuildSkeleton(data);
    }

    AnimClipPtr MakeHierarchicalClip(uint32_t numBones, uint32_t numFrames, float frameRate)
    {
        AnimClipPtr clip = new AnimationClip(Name("AclTestClip"));
        clip->SetFrameRate(frameRate);
        clip->SetSourceFrameCount(numFrames);

        for (uint32_t bone = 0; bone < numBones; ++bone) {
            AnimBoneTrack track;
            track.boneName = Name(("B" + std::to_string(bone)).c_str());
            for (uint32_t f = 0; f < numFrames; ++f) {
                const float t = static_cast<float>(f);
                track.position.times.push_back(static_cast<AnimTimeKey>(f));
                track.position.values.emplace_back(0.f, (bone == 0 ? 0.f : 0.4f) + 0.05f * t, 0.f);

                track.rotation.times.push_back(static_cast<AnimTimeKey>(f));
                const float angle = 0.15f * t * (bone == 0 ? 1.f : 0.5f);
                track.rotation.values.emplace_back(angle, Vector3(0.f, 0.f, 1.f));
            }
            EXPECT_TRUE(clip->AddTrack(std::move(track)));
        }
        return clip;
    }

    void ExpectNearTransform(const Transform &a, const Transform &b)
    {
        EXPECT_NEAR(a.translation.x, b.translation.x, 1.5e-2f);
        EXPECT_NEAR(a.translation.y, b.translation.y, 1.5e-2f);
        EXPECT_NEAR(a.translation.z, b.translation.z, 1.5e-2f);
        EXPECT_GT(std::abs(a.rotation.Dot(b.rotation)), 0.998f);
    }

} // namespace

TEST(AnimationAclTest, HierarchicalCompressAndSampleWithScratchReuse)
{
#if !SKY_ANIMATION_ACL
    GTEST_SKIP() << "ACL2 disabled";
#else
    constexpr uint32_t kBones  = 4;
    constexpr uint32_t kFrames = 12;
    constexpr float    kFps    = 30.f;

    auto rig  = MakeChainSkeleton(kBones);
    auto clip = MakeHierarchicalClip(kBones, kFrames, kFps);
    ASSERT_NE(rig, nullptr);

    AnimationCompressedClip compressed;
    AclCompressionSettings  settings;
    settings.errorThreshold   = 0.002f;
    settings.compressionLevel = 2;

    const auto status = AnimationClipCompressor::Compress(*clip, *rig, settings, compressed);
    ASSERT_TRUE(status) << status.message;
    ASSERT_TRUE(compressed.IsValid());
    EXPECT_EQ(compressed.GetNumBones(), kBones);
    EXPECT_EQ(compressed.GetSkeletonLayout(), rig->GetLayoutSignature());
    EXPECT_GT(compressed.GetBlob().size(), 0u);

    BoundClipLayout layout;
    ASSERT_TRUE(clip->BindToSkeleton(*rig, layout));

    AclDecompressionScratch scratch;
    std::vector<Transform>  rawPose(kBones);
    std::vector<Transform>  aclPose(kBones);

    for (uint32_t f = 0; f < kFrames; ++f) {
        const float time = static_cast<float>(f) / kFps;
        ASSERT_TRUE(clip->SampleBound(*rig, layout, time, rawPose));
        ASSERT_TRUE(compressed.Sample(time, aclPose, nullptr, &scratch));
        for (uint32_t b = 0; b < kBones; ++b) {
            ExpectNearTransform(rawPose[b], aclPose[b]);
        }
    }

    // Masked decompression updates enabled bones while preserving masked-out bone transforms.
    AnimationBoneMask mask(AnimationBoneMask::MaskFull{});
    mask.ResetBit(2);
    aclPose[0].translation = Vector3(99.f, 0.f, 0.f);
    aclPose[2].translation = Vector3(42.f, 0.f, 0.f);
    ASSERT_TRUE(compressed.Sample(0.1f, aclPose, &mask, &scratch));
    EXPECT_NE(aclPose[0].translation.x, 99.f);
    EXPECT_FLOAT_EQ(aclPose[2].translation.x, 42.f);
#endif
}

TEST(AnimationAclTest, CompressionIsDeterministicAndBlobRoundTrips)
{
#if !SKY_ANIMATION_ACL
    GTEST_SKIP() << "ACL2 disabled";
#else
    auto rig  = MakeChainSkeleton(3);
    auto clip = MakeHierarchicalClip(3, 8, 30.f);

    AnimationCompressedClip first;
    AnimationCompressedClip second;
    AclCompressionSettings  settings;
    ASSERT_TRUE(AnimationClipCompressor::Compress(*clip, *rig, settings, first));
    ASSERT_TRUE(AnimationClipCompressor::Compress(*clip, *rig, settings, second));
    const auto b1 = first.GetBlob();
    const auto b2 = second.GetBlob();
    ASSERT_EQ(b1.size(), b2.size());
    EXPECT_TRUE(std::equal(b1.begin(), b1.end(), b2.begin()));

    AnimationCompressedClip restored;
    ASSERT_TRUE(restored.SetBlob(b1, first.GetNumBones(), first.GetNumSamples(), first.GetFrameRate(), first.GetSkeletonLayout()));
    ASSERT_TRUE(restored.IsValid());

    // Truncated / corrupt blobs are rejected without clobbering existing valid data.
    std::vector<uint8_t> corrupt(b1.begin(), b1.end());
    corrupt.resize(corrupt.size() / 2u);
    EXPECT_FALSE(restored.SetBlob(corrupt, first.GetNumBones(), first.GetNumSamples(), first.GetFrameRate(), first.GetSkeletonLayout()));
    ASSERT_TRUE(restored.IsValid());

    AclDecompressionScratch scratch;
    std::vector<Transform>  a(3), b(3);
    ASSERT_TRUE(first.Sample(0.08f, a, nullptr, &scratch));
    ASSERT_TRUE(restored.Sample(0.08f, b, nullptr, &scratch));
    for (uint32_t i = 0; i < 3; ++i) {
        ExpectNearTransform(a[i], b[i]);
    }
#endif
}
