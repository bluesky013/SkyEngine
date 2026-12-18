#include <animation/core/AnimationClip.h>
#include <animation/core/AnimationEvent.h>
#include <animation/core/AnimationMath.h>
#include <animation/core/AnimationPlayer.h>
#include <animation/core/AnimationPose.h>
#include <animation/core/Skeleton.h>

#include <gtest/gtest.h>

#include <cmath>
#include <vector>

using namespace sky;
using namespace sky::animation;

namespace {

    constexpr float kPi = 3.14159265358979323846f;

    SkeletonPtr MakeTwoBoneSkeleton()
    {
        SkeletonData data;
        data.boneData = {{Name("root"), INVALID_BONE_ID}, {Name("child"), 0}};
        data.refPos.resize(2);
        data.refPos[1].translation = Vector3(0.f, 2.f, 0.f);
        SocketData socket;
        socket.name                    = Name("tip_socket");
        socket.boneName                = Name("child");
        socket.localOffset.translation = Vector3(0.f, 0.5f, 0.f);
        data.sockets.push_back(socket);
        data.humanoidMap = {{HumanoidBoneSlot::Hips, Name("root")}};
        return Skeleton::BuildSkeleton(data);
    }

    AnimClipPtr MakeLinearClip(float endX = 3.f, uint32_t frames = 4, float fps = 1.f)
    {
        AnimClipPtr clip = new AnimationClip(Name("LinearClip"));
        clip->SetFrameRate(fps);
        clip->SetSourceFrameCount(frames);

        AnimBoneTrack root;
        root.boneName        = Name("root");
        root.position.times  = {0, 1, 2, 3};
        root.position.values = {
            Vector3(0.f, 0.f, 0.f),
            Vector3(endX / 3.f, 0.f, 0.f),
            Vector3(2.f * endX / 3.f, 0.f, 0.f),
            Vector3(endX, 0.f, 0.f),
        };
        EXPECT_TRUE(clip->AddTrack(std::move(root)));
        return clip;
    }

} // namespace

TEST(AnimationCoreTest, MathSlerpClampsDotAndPreservesShortestArc)
{
    const Quaternion q0(20.f * kPi / 180.f, Vector3(0.f, 0.f, 1.f));
    const Quaternion q1(-20.f * kPi / 180.f, Vector3(0.f, 0.f, 1.f));
    const Quaternion mid = SlerpShortest(q0, q1, 0.5f);
    EXPECT_TRUE(IsFiniteQuat(mid));
    EXPECT_NEAR(mid.Dot(mid), 1.f, 1e-4f);
    EXPECT_GT(std::abs(mid.w), 0.99f);

    // Nearly identical unnormalized quaternions whose dot exceeds 1.0 must never produce NaN.
    const Quaternion slightlyLong(1.0005f, 0.f, 0.f, 0.f);
    const Quaternion clamped = SlerpShortest(slightlyLong, slightlyLong, 0.5f);
    EXPECT_TRUE(IsFiniteQuat(clamped));
    EXPECT_NEAR(clamped.w, 1.f, 1e-4f);

    // Opposite hemisphere aligns shortest arc.
    const Quaternion negated(-q0.w, -q0.x, -q0.y, -q0.z);
    const Quaternion aligned = AlignHemisphere(negated, q0);
    EXPECT_GT(aligned.Dot(q0), 0.99f);

    // NLerpShortest preserves shortest arc, unit length, and exact midpoint agreement.
    const Quaternion nMid = NLerpShortest(q0, q1, 0.5f);
    EXPECT_TRUE(IsFiniteQuat(nMid));
    EXPECT_NEAR(nMid.Dot(nMid), 1.f, 1e-5f);
    EXPECT_NEAR(std::abs(nMid.Dot(mid)), 1.f, 1e-4f);
    const Quaternion nNeg = NLerpShortest(q0, negated, 0.5f);
    EXPECT_NEAR(std::abs(nNeg.Dot(q0)), 1.f, 1e-4f);
}

TEST(AnimationCoreTest, MathQuatFromToAndDecomposeRoundTrip)
{
    const Quaternion rot = QuatFromTo(Vector3(0.f, 1.f, 0.f), Vector3(1.f, 0.f, 0.f));
    const Vector3    v   = rot * Vector3(0.f, 1.f, 0.f);
    EXPECT_NEAR(v.x, 1.f, 1e-4f);
    EXPECT_NEAR(v.y, 0.f, 1e-4f);
    EXPECT_NEAR(v.z, 0.f, 1e-4f);

    // 180-degree opposite vectors.
    const Quaternion flip = QuatFromTo(Vector3(0.f, 0.f, 1.f), Vector3(0.f, 0.f, -1.f));
    const Vector3    vf   = flip * Vector3(0.f, 0.f, 1.f);
    EXPECT_NEAR(vf.z, -1.f, 1e-4f);

    Transform src;
    src.translation = Vector3(1.5f, -2.f, 3.25f);
    src.rotation    = Quaternion(0.6f, Vector3(0.f, 1.f, 0.f));
    src.scale       = Vector3(2.f, 3.f, 4.f);
    Transform dst;
    ASSERT_TRUE(DecomposeModelMatrix(src.ToMatrix(), dst));
    EXPECT_NEAR(dst.translation.x, src.translation.x, 1e-4f);
    EXPECT_NEAR(dst.translation.y, src.translation.y, 1e-4f);
    EXPECT_NEAR(dst.translation.z, src.translation.z, 1e-4f);
    EXPECT_NEAR(dst.scale.x, src.scale.x, 1e-4f);
    EXPECT_NEAR(dst.scale.y, src.scale.y, 1e-4f);
    EXPECT_NEAR(dst.scale.z, src.scale.z, 1e-4f);
    EXPECT_GT(std::abs(dst.rotation.Dot(src.rotation)), 0.999f);
}

TEST(AnimationCoreTest, MathAdditiveDeltaAndCubicHermite)
{
    Transform ref;
    ref.translation = Vector3(1.f, 2.f, 3.f);
    ref.rotation    = Quaternion(0.3f, Vector3(0.f, 1.f, 0.f));
    ref.scale       = Vector3(1.f, 1.f, 1.f);

    Transform posed;
    posed.translation = Vector3(3.f, 2.f, 1.f);
    posed.rotation    = Quaternion(0.8f, Vector3(0.f, 1.f, 0.f));
    posed.scale       = Vector3(2.f, 1.f, 1.f);

    const Transform delta    = MakeAdditiveDeltaLocal(posed, ref);
    const Transform restored = BlendTransformAdditiveLocal(ref, delta, 1.f);
    EXPECT_NEAR(restored.translation.x, posed.translation.x, 1e-4f);
    EXPECT_NEAR(restored.translation.z, posed.translation.z, 1e-4f);
    EXPECT_NEAR(restored.scale.x, posed.scale.x, 1e-4f);
    EXPECT_GT(std::abs(restored.rotation.Dot(posed.rotation)), 0.999f);

    EXPECT_FLOAT_EQ(CubicHermiteFloat(0.f, 0.f, 10.f, 0.f, 0.f, 1.f), 0.f);
    EXPECT_FLOAT_EQ(CubicHermiteFloat(0.f, 0.f, 10.f, 0.f, 0.5f, 1.f), 5.f);
    EXPECT_FLOAT_EQ(CubicHermiteFloat(0.f, 0.f, 10.f, 0.f, 1.f, 1.f), 10.f);
}

TEST(AnimationCoreTest, SkeletonSocketsHumanoidAndScaleRule)
{
    auto rig = MakeTwoBoneSkeleton();
    ASSERT_NE(rig, nullptr);
    EXPECT_TRUE(rig->IsParentFirstOrder());
    EXPECT_EQ(rig->FindHumanoidBone(HumanoidBoneSlot::Hips), 0);
    EXPECT_EQ(rig->FindHumanoidBone(HumanoidBoneSlot::Head), INVALID_BONE_ID);

    const auto *socket = rig->FindSocket(Name("tip_socket"));
    ASSERT_NE(socket, nullptr);
    EXPECT_EQ(socket->boneIndex, 1);

    AnimPose pose = *rig->GetRefPos();
    pose.transforms[0].scale = Vector3(2.f, 2.f, 2.f);
    std::vector<Matrix4> models;
    ASSERT_TRUE(pose.ToModelMatrices(models, Transform::GetIdentity()));
    const Matrix4 inherited = Skeleton::EvaluateSocketMatrix(*socket, models);
    EXPECT_NEAR(inherited[3][1], 5.f, 1e-4f);

    ResolvedSocket ignoreScale = *socket;
    ignoreScale.scaleRule      = SocketScaleRule::IgnoreBoneScale;
    const Matrix4 unscaled     = Skeleton::EvaluateSocketMatrix(ignoreScale, models);
    EXPECT_NEAR(unscaled[3][1], 4.5f, 1e-4f);
}

TEST(AnimationCoreTest, KeyTrackFindSpanPlateauCompressionAndClipSampling)
{
    AnimKeyTrack<float> scalar;
    scalar.times  = {1, 2, 3, 4};
    scalar.values = {3.f, 4.f, 5.f, 6.f};
    EXPECT_EQ(scalar.FindSpan(-1), std::make_pair(size_t{0}, size_t{0}));
    EXPECT_EQ(scalar.FindSpan(1), std::make_pair(size_t{0}, size_t{1}));
    EXPECT_EQ(scalar.FindSpan(3), std::make_pair(size_t{2}, size_t{3}));
    EXPECT_EQ(scalar.FindSpan(9), std::make_pair(size_t{3}, size_t{3}));

    AnimBoneTrack track;
    track.boneName        = Name("root");
    track.position.times  = {0, 1, 2, 3};
    track.position.values = {
        Vector3(0.f, 0.f, 0.f),
        Vector3(0.f, 0.5f, 0.f),
        Vector3(0.f, 1.f, 1.f),
        Vector3(0.f, 1.f, 1.f),
    };
    ASSERT_TRUE(track.CompressPlateau());
    EXPECT_EQ(track.position.Size(), 3u);

    AnimationClip clip(Name("Test"));
    ASSERT_TRUE(clip.AddTrack(std::move(track)));
    clip.SetFrameRate(30.f);
    clip.SetSourceFrameCount(4);

    AnimFloatCurveTrack curve;
    curve.curveName   = Name("blink");
    curve.keys.times  = {0, 2};
    curve.keys.values = {0.f, 1.f};
    ASSERT_TRUE(clip.AddCurve(std::move(curve)));
    EXPECT_NEAR(clip.SampleCurve(Name("blink"), 1.f / 30.f), 0.5f, 1e-4f);

    auto            rig = MakeTwoBoneSkeleton();
    BoundClipLayout layout;
    ASSERT_TRUE(clip.BindToSkeleton(*rig, layout));

    std::vector<Transform> out(rig->GetNumBones());
    ASSERT_TRUE(clip.SampleBound(*rig, layout, 0.05f, out));
    EXPECT_NEAR(out[0].translation.y, 0.75f, 1e-4f);
    EXPECT_NEAR(out[0].translation.z, 0.5f, 1e-4f);
    EXPECT_NEAR(out[1].translation.y, 2.f, 1e-4f); // Unanimated bone refills refPos.

    AnimationBoneMask mask(AnimationBoneMask::MaskFull{});
    mask.ResetBit(0);
    out[0].translation = Vector3(9.f, 0.f, 0.f);
    out[1].translation = Vector3(77.f, 0.f, 0.f);
    ASSERT_TRUE(clip.SampleBound(*rig, layout, 0.05f, out, &mask));
    EXPECT_FLOAT_EQ(out[0].translation.x, 9.f); // Masked-out bone untouched.
    EXPECT_NEAR(out[1].translation.y, 2.f, 1e-4f); // Enabled bone updated to refPos.
}

TEST(AnimationCoreTest, PoseBlendModesOverrideLocalAdditiveAndMeshAdditive)
{
    auto     rig = MakeTwoBoneSkeleton();
    AnimPose dst = *rig->GetRefPos();
    AnimPose src = *rig->GetRefPos();
    src.transforms[0].translation = Vector3(2.f, 4.f, 6.f);
    src.transforms[0].scale       = Vector3(3.f, 3.f, 3.f);

    AnimPose::BlendPose(src, dst, 0.5f, PoseBlendMode::Override);
    EXPECT_FLOAT_EQ(dst.transforms[0].translation.x, 1.f);
    EXPECT_FLOAT_EQ(dst.transforms[0].translation.y, 2.f);
    EXPECT_FLOAT_EQ(dst.transforms[0].scale.x, 2.f);

    AnimPose base  = *rig->GetRefPos();
    base.transforms[0].translation = Vector3(1.f, 0.f, 0.f);
    AnimPose delta = *rig->GetRefPos();
    delta.transforms[0].translation = Vector3(2.f, 0.f, 0.f);
    delta.transforms[0].scale       = Vector3(0.f, 0.f, 0.f);
    delta.transforms[0].rotation    = Quaternion(kPi * 0.5f, Vector3(0.f, 0.f, 1.f));
    AnimPose::BlendPose(delta, base, 0.5f, PoseBlendMode::LocalAdditive);
    EXPECT_FLOAT_EQ(base.transforms[0].translation.x, 2.f);
    EXPECT_NEAR(base.transforms[0].rotation.Dot(base.transforms[0].rotation), 1.f, 1e-4f);

    AnimPose meshBase  = *rig->GetRefPos();
    AnimPose meshDelta = *rig->GetRefPos();
    meshDelta.transforms[0].rotation = Quaternion(kPi * 0.5f, Vector3(0.f, 1.f, 0.f));
    AnimPose::BlendPose(meshDelta, meshBase, 0.5f, PoseBlendMode::MeshSpaceAdditive);
    EXPECT_NEAR(meshBase.transforms[0].rotation.Dot(meshBase.transforms[0].rotation), 1.f, 1e-4f);
}

TEST(AnimationCoreTest, SequencePlayerRateLoopEventsAndRootMotionWrap)
{
    auto clip = MakeLinearClip(3.f, 4, 1.f);
    ASSERT_TRUE(clip->AddEvent({0.5f, Name("StepL"), "{\"foot\":\"L\"}"}));
    ASSERT_TRUE(clip->AddEvent({2.5f, Name("StepR"), "{\"foot\":\"R\"}"}));

    auto rig = MakeTwoBoneSkeleton();

    AnimationSequencePlayer player;
    player.SetClip(clip);
    player.SetLoop(true);
    player.SetPlaying(true);
    ASSERT_TRUE(player.SetPlayRate(1.f));

    AnimEventQueue events;
    player.Advance(1.f, 1.f, {}, &events);
    EXPECT_FLOAT_EQ(player.GetCurrentTime(), 1.f);
    ASSERT_EQ(events.events.size(), 1u);
    EXPECT_EQ(events.events[0].name, Name("StepL"));

    // Advance across loop boundary (1.0 -> 5.0 => wraps duration 4.0 to 1.0, crossing StepR at 2.5 and StepL at 0.5).
    events.Clear();
    player.Advance(4.f, 1.f, {}, &events);
    EXPECT_FLOAT_EQ(player.GetCurrentTime(), 1.f);
    EXPECT_GE(events.events.size(), 2u);

    // Root delta extraction across normal step and wrap.
    const Transform stepDelta = clip->ExtractRootDelta(*rig, 0, 0.f, 1.f, false);
    EXPECT_NEAR(stepDelta.translation.x, 1.f, 1e-4f);
    const Transform wrapDelta = clip->ExtractRootDelta(*rig, 0, 2.f, 1.f, true);
    EXPECT_NEAR(wrapDelta.translation.x, 2.f, 1e-4f); // (3 - 2) + (1 - 0)

    // Non-loop clamps to duration and stops playing.
    AnimationSequencePlayer once;
    once.SetClip(clip);
    once.SetLoop(false);
    once.SetPlaying(true);
    once.Advance(10.f);
    EXPECT_FLOAT_EQ(once.GetCurrentTime(), clip->GetDuration());
    EXPECT_FALSE(once.IsPlaying());
}

TEST(AnimationCoreTest, SkeletonDefaultHumanoidAndSocketUnitScaleRule)
{
    Skeleton empty;
    EXPECT_EQ(empty.FindHumanoidBone(HumanoidBoneSlot::Hips), INVALID_BONE_ID);
    EXPECT_EQ(empty.FindHumanoidBone(HumanoidBoneSlot::Head), INVALID_BONE_ID);

    SkeletonData data;
    data.boneData = {{Name("root"), INVALID_BONE_ID}};
    data.refPos   = {Transform{VEC3_ZERO, Vector3(2.f, 2.f, 2.f), Quaternion()}};
    SocketData ignoreSock;
    ignoreSock.name              = Name("ignore_scale");
    ignoreSock.boneName          = Name("root");
    ignoreSock.localOffset.scale = Vector3(3.f, 3.f, 3.f);
    ignoreSock.scaleRule         = SocketScaleRule::IgnoreBoneScale;
    SocketData unitSock          = ignoreSock;
    unitSock.name                = Name("unit_scale");
    unitSock.scaleRule           = SocketScaleRule::UnitScale;
    data.sockets                 = {ignoreSock, unitSock};

    const auto rig = Skeleton::BuildSkeleton(data);
    ASSERT_NE(rig, nullptr);
    std::vector<Matrix4> models;
    ASSERT_TRUE(AnimPose::ComputeModelMatrices(*rig, rig->GetRefPos()->transforms, Transform::GetIdentity(), models));

    const Matrix4 ignoreM = Skeleton::EvaluateSocketMatrix(rig->GetSockets()[0], models);
    const Matrix4 unitM   = Skeleton::EvaluateSocketMatrix(rig->GetSockets()[1], models);
    const float   ignoreS = Vector3(ignoreM[0].x, ignoreM[0].y, ignoreM[0].z).Length();
    const float   unitS   = Vector3(unitM[0].x, unitM[0].y, unitM[0].z).Length();
    EXPECT_NEAR(ignoreS, 3.f, 1e-4f);
    EXPECT_NEAR(unitS, 1.f, 1e-4f);
}
