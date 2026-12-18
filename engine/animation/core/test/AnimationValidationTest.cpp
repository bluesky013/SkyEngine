#include <animation/core/AnimationClip.h>
#include <animation/core/AnimationMath.h>
#include <animation/core/AnimationPlayer.h>
#include <animation/core/AnimationPose.h>
#include <animation/core/Skeleton.h>

#include <gtest/gtest.h>

#include <limits>
#include <utility>
#include <vector>

using namespace sky;
using namespace sky::animation;

namespace {

    SkeletonData TwoBoneRig()
    {
        SkeletonData data;
        data.boneData = {{Name("root"), INVALID_BONE_ID}, {Name("root/helper"), 0}};
        data.refPos.resize(2);
        data.refPos[1].translation = Vector3(0.f, 2.f, 0.f);
        return data;
    }

    AnimClipPtr TranslationClip()
    {
        AnimBoneTrack track;
        track.boneName        = Name("root");
        track.position.times  = {0, 1};
        track.position.values = {Vector3(0.f), Vector3(1.f, 0.f, 0.f)};
        AnimClipPtr clip      = new AnimationClip(Name("translation"));
        clip->SetFrameRate(1.f);
        EXPECT_TRUE(clip->AddTrack(std::move(track)));
        return clip;
    }

} // namespace

TEST(AnimationValidation, RejectsInvalidSkeletonSocketsAndHumanoidMapWithoutAsserting)
{
    auto            data = TwoBoneRig();
    AnimationStatus status;
    ASSERT_NE(Skeleton::BuildSkeleton(data, &status), nullptr);
    ASSERT_TRUE(status);

    data.boneData[0].parentIndex = 1;
    EXPECT_EQ(Skeleton::BuildSkeleton(data, &status), nullptr);
    EXPECT_EQ(status.error, AnimationError::InvalidSkeleton);

    data                         = TwoBoneRig();
    data.boneData[1].parentIndex = 2;
    EXPECT_FALSE(Skeleton::Validate(data));

    data                  = TwoBoneRig();
    data.boneData[1].name = data.boneData[0].name;
    EXPECT_FALSE(Skeleton::Validate(data));

    data = TwoBoneRig();
    data.refPos.pop_back();
    EXPECT_FALSE(Skeleton::Validate(data));

    data                         = TwoBoneRig();
    data.refPos[0].translation.x = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(Skeleton::Validate(data));

    data                   = TwoBoneRig();
    data.refPos[0].scale.x = 0.f;
    EXPECT_FALSE(Skeleton::Validate(data));

    data                    = TwoBoneRig();
    data.refPos[0].rotation = Quaternion(0.f, 0.f, 0.f, 0.f);
    EXPECT_FALSE(Skeleton::Validate(data));

    // Socket targeting unknown bone or invalid scaleRule must fail validation.
    data = TwoBoneRig();
    data.sockets.push_back({Name("weapon"), Name("nonexistent"), Transform::GetIdentity(), SocketScaleRule::InheritBone});
    EXPECT_FALSE(Skeleton::Validate(data));

    data = TwoBoneRig();
    data.sockets.push_back({Name("weapon"), Name("root"), Transform::GetIdentity(), SocketScaleRule::END});
    EXPECT_FALSE(Skeleton::Validate(data));

    // Duplicate socket names must fail.
    data = TwoBoneRig();
    data.sockets.push_back({Name("weapon"), Name("root"), Transform::GetIdentity(), SocketScaleRule::InheritBone});
    data.sockets.push_back({Name("weapon"), Name("root/helper"), Transform::GetIdentity(), SocketScaleRule::InheritBone});
    EXPECT_FALSE(Skeleton::Validate(data));

    // Invalid humanoid slot sentinel must fail.
    data = TwoBoneRig();
    data.humanoidMap.push_back({HumanoidBoneSlot::END, Name("root")});
    EXPECT_FALSE(Skeleton::Validate(data));

    EXPECT_FALSE(Skeleton::Validate({}));
    data = {};
    data.boneData.resize(ANIM_MAX_BONE + 1);
    data.refPos.resize(ANIM_MAX_BONE + 1);
    EXPECT_FALSE(Skeleton::Validate(data));
}

TEST(AnimationValidation, LayoutSignatureExcludesSocketsWhileSocketRevisionTracksThem)
{
    auto       data     = TwoBoneRig();
    const auto original = Skeleton::BuildSkeleton(data);
    ASSERT_NE(original, nullptr);
    EXPECT_EQ(original->GetLayoutSignature(), Skeleton::BuildSkeleton(data)->GetLayoutSignature());

    // Adding a socket keeps bone layoutSignature intact (Skin/Clip compatibility) while bumping socketRevision.
    data.sockets.push_back({Name("hand_r_weapon"), Name("root/helper"), Transform::GetIdentity(), SocketScaleRule::InheritBone});
    const auto withSocket = Skeleton::BuildSkeleton(data);
    ASSERT_NE(withSocket, nullptr);
    EXPECT_EQ(original->GetLayoutSignature(), withSocket->GetLayoutSignature());
    EXPECT_NE(original->GetSocketRevision(), withSocket->GetSocketRevision());

    // Mutating refPos, hierarchy, or bone name MUST change layoutSignature.
    auto refChanged = TwoBoneRig();
    refChanged.refPos[1].translation.y = 3.f;
    EXPECT_NE(original->GetLayoutSignature(), Skeleton::BuildSkeleton(refChanged)->GetLayoutSignature());

    auto hierarchyChanged = TwoBoneRig();
    hierarchyChanged.boneData[1].parentIndex = INVALID_BONE_ID;
    EXPECT_NE(original->GetLayoutSignature(), Skeleton::BuildSkeleton(hierarchyChanged)->GetLayoutSignature());

    auto nameChanged = TwoBoneRig();
    nameChanged.boneData[1].name = Name("root/other");
    EXPECT_NE(original->GetLayoutSignature(), Skeleton::BuildSkeleton(nameChanged)->GetLayoutSignature());
}

TEST(AnimationValidation, RejectsInvalidTrackShapeTimesValuesAndUnmatchedBones)
{
    AnimBoneTrack track;
    track.boneName        = Name("root");
    track.position.times  = {0, 2};
    track.position.values = {Vector3(0.f)};
    EXPECT_FALSE(track.Validate());

    track.position.values.push_back(Vector3(1.f));
    EXPECT_TRUE(track.Validate());

    track.position.times = {2, 2};
    EXPECT_FALSE(track.Validate());
    track.position.times = {-1, 2};
    EXPECT_FALSE(track.Validate());
    track.position.times = {2, 1};
    EXPECT_FALSE(track.Validate());

    track.position.times       = {0, 2};
    track.position.values[0].x = std::numeric_limits<float>::infinity();
    EXPECT_FALSE(track.Validate());

    const auto clip = TranslationClip();
    EXPECT_FALSE(clip->AddTrack(track)); // Non-finite rejected.

    track.position.values[0].x = 0.f;
    EXPECT_FALSE(clip->AddTrack(track)); // Duplicate boneName rejected.

    track.boneName = Name("unknown");
    EXPECT_TRUE(clip->AddTrack(track));
    const auto rig = Skeleton::BuildSkeleton(TwoBoneRig());
    EXPECT_FALSE(clip->Validate(*rig));
}

TEST(AnimationValidation, ExplicitDurationSurvivesCompressedPlateauTail)
{
    AnimBoneTrack track;
    track.boneName        = Name("root");
    track.position.times  = {0, 5, 60};
    track.position.values = {Vector3(1.f), Vector3(1.f), Vector3(1.f)};

    AnimationClip clip(Name("constant"));
    clip.SetFrameRate(30.f);
    ASSERT_TRUE(clip.AddTrack(std::move(track)));
    EXPECT_EQ(clip.GetFrameCount(), 61u);

    clip.CompressAllPlateaus();
    ASSERT_EQ(clip.GetTracks()[0].position.Size(), 1u);
    EXPECT_EQ(clip.GetFrameCount(), 61u);
    EXPECT_FLOAT_EQ(clip.GetDuration(), 61.f / 30.f);

    const auto sparse = TranslationClip();
    sparse->SetSourceFrameCount(1);
    EXPECT_FALSE(sparse->Validate());
}

TEST(AnimationValidation, PlaybackPauseSeekLoopAndInvalidInputs)
{
    AnimationSequencePlayer player;
    EXPECT_FALSE(player.Seek(0.f));

    player.SetClip(TranslationClip());
    player.SetPlaying(false);
    player.Advance(1.f);
    EXPECT_FLOAT_EQ(player.GetCurrentTime(), 0.f);
    ASSERT_TRUE(player.Seek(2.f));
    EXPECT_FALSE(player.IsPlaying());

    player.SetLoop(true);
    player.SetPlaying(true);
    player.Advance(0.f);
    EXPECT_FLOAT_EQ(player.GetCurrentTime(), 2.f);
    player.Advance(6.5f);
    EXPECT_FLOAT_EQ(player.GetCurrentTime(), 0.5f);

    EXPECT_FALSE(player.SetPlayRate(-1.f));
    EXPECT_FALSE(player.SetPlayRate(std::numeric_limits<float>::infinity()));
    player.Advance(-1.f);
    player.Advance(std::numeric_limits<float>::quiet_NaN());
    EXPECT_FALSE(player.Seek(std::numeric_limits<float>::quiet_NaN()));
    EXPECT_FLOAT_EQ(player.GetCurrentTime(), 0.5f);

    ASSERT_TRUE(player.SetPlayRate(0.f));
    player.Advance(100.f);
    EXPECT_FLOAT_EQ(player.GetCurrentTime(), 0.5f);

    player.Stop();
    EXPECT_FALSE(player.IsPlaying());
    EXPECT_FLOAT_EQ(player.GetCurrentTime(), 0.f);
    ASSERT_TRUE(player.Seek(-20.f));
    EXPECT_FLOAT_EQ(player.GetCurrentTime(), 0.f);

    AnimClipPtr empty = new AnimationClip(Name("empty"));
    player.SetClip(empty);
    player.SetPlaying(true);
    player.Advance(1.f);
    EXPECT_FLOAT_EQ(player.GetCurrentTime(), 0.f);
    EXPECT_FALSE(player.IsPlaying());
}

TEST(AnimationValidation, ModelMatricesPreserveNonuniformScaleAndOutOfOrderBones)
{
    auto data               = TwoBoneRig();
    data.refPos[0].scale    = Vector3(2.f, 3.f, 4.f);
    data.refPos[1].rotation = Quaternion(0.7f, Vector3(0.f, 0.f, 1.f));
    std::swap(data.boneData[0], data.boneData[1]);
    std::swap(data.refPos[0], data.refPos[1]);
    data.boneData[0].parentIndex = 1;

    const auto rig = Skeleton::BuildSkeleton(data);
    ASSERT_NE(rig, nullptr);
    EXPECT_FALSE(rig->IsParentFirstOrder());

    AnimPose  pose = *rig->GetRefPos();
    Transform world;
    world.translation = Vector3(4.f, 5.f, 6.f);

    std::vector<Matrix4> matrices;
    ASSERT_TRUE(pose.ToSkinRenderData(matrices, world));

    const Matrix4 expected = world.ToMatrix() * data.refPos[1].ToMatrix() * data.refPos[0].ToMatrix();
    for (uint32_t column = 0; column < 4; ++column) {
        for (uint32_t row = 0; row < 4; ++row) {
            EXPECT_NEAR(matrices[0][column][row], expected[column][row], 1e-5f);
        }
    }

    pose.transforms.clear();
    EXPECT_FALSE(pose.ToSkinRenderData(matrices, world));
}

TEST(AnimationValidation, FrameConversionClampsEndpointBeyondSignedKeyRange)
{
    const auto frame = ConvertTimeToFrame(2147483648.f, 1.f);
    EXPECT_EQ(frame.frame, std::numeric_limits<AnimTimeKey>::max());
    EXPECT_FLOAT_EQ(frame.subFrame, 0.f);
}

TEST(AnimationValidation, SwitchingClipsRestoresMissingHelperAndScaleTracks)
{
    const auto  rig   = Skeleton::BuildSkeleton(TwoBoneRig());
    AnimClipPtr dense = new AnimationClip(Name("dense"));
    dense->SetFrameRate(1.f);

    AnimBoneTrack root;
    root.boneName     = Name("root");
    root.scale.times  = {0};
    root.scale.values = {Vector3(3.f)};
    ASSERT_TRUE(dense->AddTrack(std::move(root)));

    AnimBoneTrack helper;
    helper.boneName        = Name("root/helper");
    helper.position.times  = {0};
    helper.position.values = {Vector3(9.f)};
    ASSERT_TRUE(dense->AddTrack(std::move(helper)));

    const auto partial = TranslationClip();
    AnimPose   pose    = *rig->GetRefPos();

    ASSERT_TRUE(dense->SamplePose(pose, 0.f));
    EXPECT_FLOAT_EQ(pose.transforms[0].scale.x, 3.f);
    EXPECT_FLOAT_EQ(pose.transforms[1].translation.y, 9.f);

    ASSERT_TRUE(partial->SamplePose(pose, 0.f));
    EXPECT_FLOAT_EQ(pose.transforms[0].scale.x, 1.f);
    EXPECT_FLOAT_EQ(pose.transforms[1].translation.y, 2.f);
}
