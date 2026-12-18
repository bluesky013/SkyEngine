#include <animation/authoring/AutoSkinning.h>
#include <animation/authoring/ClipAuthoring.h>
#include <animation/core/AnimationPose.h>
#include <animation/rig/IkSolvers.h>
#include <core/async/ThreadPool.h>

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <numeric>
#include <vector>

using namespace sky;
using namespace sky::animation;

namespace {

    SkeletonPtr MakeArmSkeleton()
    {
        SkeletonData data;
        data.boneData = {
            {Name("upper"), INVALID_BONE_ID},
            {Name("lower"), 0},
            {Name("hand"), 1},
        };
        data.refPos.resize(3);
        data.refPos[0].translation = Vector3(0.f, 0.f, 0.f);
        data.refPos[1].translation = Vector3(0.f, 1.f, 0.f);
        data.refPos[2].translation = Vector3(0.f, 1.f, 0.f);
        return Skeleton::BuildSkeleton(data);
    }

    // Builds two disconnected leg cylinders (left at x=-0.12, right at x=+0.12) sharing a narrow air gap.
    AutoSkinningInput MakeTwoLegMesh()
    {
        AutoSkinningInput mesh;
        mesh.partNames = {"left_leg", "right_leg"};

        auto addBox = [&](float cx, float y0, float y1, uint32_t partId) {
            const uint32_t base = static_cast<uint32_t>(mesh.positions.size());
            const float    r    = 0.05f;
            for (int iy = 0; iy <= 4; ++iy) {
                const float y = y0 + (y1 - y0) * (static_cast<float>(iy) / 4.f);
                mesh.positions.emplace_back(cx - r, y, -r);
                mesh.positions.emplace_back(cx + r, y, -r);
                mesh.positions.emplace_back(cx + r, y, r);
                mesh.positions.emplace_back(cx - r, y, r);
                for (int k = 0; k < 4; ++k) {
                    mesh.vertexPartIds.push_back(partId);
                }
            }
            for (int iy = 0; iy < 4; ++iy) {
                const uint32_t r0 = base + iy * 4;
                const uint32_t r1 = base + (iy + 1) * 4;
                for (uint32_t s = 0; s < 4; ++s) {
                    const uint32_t sn = (s + 1) % 4;
                    mesh.indices.push_back(r0 + s);
                    mesh.indices.push_back(r0 + sn);
                    mesh.indices.push_back(r1 + sn);
                    mesh.indices.push_back(r0 + s);
                    mesh.indices.push_back(r1 + sn);
                    mesh.indices.push_back(r1 + s);
                }
            }
        };

        addBox(-0.12f, 0.0f, 0.85f, 0);
        addBox(0.12f, 0.0f, 0.85f, 1);
        return mesh;
    }

} // namespace

TEST(AnimationIkTest, TwoBoneIkLookAtFabrikAndFootPlantConverge)
{
    auto rig = MakeArmSkeleton();
    ASSERT_NE(rig, nullptr);

    std::vector<Transform> locals = rig->GetRefPos()->transforms;
    std::vector<Matrix4>   models;

    TwoBoneIkRequest ik;
    ik.rootBone       = 0;
    ik.midBone        = 1;
    ik.tipBone        = 2;
    ik.targetModelPos = Vector3(1.f, 1.f, 0.f);
    ik.poleModelPos   = Vector3(0.f, 1.f, 1.f);
    ik.weight         = 1.f;
    ASSERT_TRUE(SolveTwoBoneIK(*rig, ik, locals, models));
    ASSERT_TRUE(AnimPose::ComputeModelMatrices(*rig, locals, Transform::GetIdentity(), models));
    const Vector3 reached(models[2][3].x, models[2][3].y, models[2][3].z);
    EXPECT_NEAR(reached.x, 1.f, 2e-2f);
    EXPECT_NEAR(reached.y, 1.f, 2e-2f);
    EXPECT_NEAR(reached.z, 0.f, 2e-2f);

    // LookAt aligns +Z forward axis toward +X target.
    locals = rig->GetRefPos()->transforms;
    LookAtRequest look;
    look.bone           = 0;
    look.targetModelPos = Vector3(5.f, 0.f, 0.f);
    look.forwardLocal   = Vector3(0.f, 0.f, 1.f);
    look.maxAngleRad    = 1.5707963f;
    ASSERT_TRUE(SolveLookAt(*rig, look, locals, models));
    const Vector3 aimed = locals[0].rotation * Vector3(0.f, 0.f, 1.f);
    EXPECT_NEAR(aimed.x, 1.f, 1e-3f);

    // FABRIK reaches target along 3-bone chain.
    locals = rig->GetRefPos()->transforms;
    const std::array<BoneIndex, 3> fabChain = {0, 1, 2};
    FabrikRequest fab;
    fab.chain          = fabChain;
    fab.targetModelPos = Vector3(0.f, 1.2f, 1.0f);
    fab.maxIterations  = 16;
    ASSERT_TRUE(SolveFABRIK(*rig, fab, locals, models));
    ASSERT_TRUE(AnimPose::ComputeModelMatrices(*rig, locals, Transform::GetIdentity(), models));
    const Vector3 fabEnd(models[2][3].x, models[2][3].y, models[2][3].z);
    EXPECT_NEAR((fabEnd - fab.targetModelPos).Length(), 0.f, 5e-2f);

    // FootPlant clamps tip above groundY.
    locals = rig->GetRefPos()->transforms;
    FootPlantRequest fp;
    fp.upperLegBone = 0;
    fp.lowerLegBone = 1;
    fp.footBone     = 2;
    fp.lockTarget   = Vector3(0.2f, -0.5f, 0.3f);
    fp.groundY      = 0.25f;
    ASSERT_TRUE(ApplyFootPlantLock(*rig, fp, locals, models));
    ASSERT_TRUE(AnimPose::ComputeModelMatrices(*rig, locals, Transform::GetIdentity(), models));
    EXPECT_GE(models[2][3].y, 0.23f);

    // FootPlant with zero lockWeight above ground is a no-op.
    locals = rig->GetRefPos()->transforms;
    const auto beforeLocals = locals;
    FootPlantRequest unlockedFp = fp;
    unlockedFp.lockWeight       = 0.f;
    unlockedFp.groundY          = -10.f;
    ASSERT_TRUE(ApplyFootPlantLock(*rig, unlockedFp, locals, models));
    for (size_t i = 0; i < locals.size(); ++i) {
        EXPECT_FLOAT_EQ(locals[i].translation.x, beforeLocals[i].translation.x);
        EXPECT_FLOAT_EQ(locals[i].translation.y, beforeLocals[i].translation.y);
        EXPECT_FLOAT_EQ(locals[i].translation.z, beforeLocals[i].translation.z);
    }
}

TEST(AnimationAuthoringTest, AutoSkinningModesLegSeparationOverridesAndParallelEquivalence)
{
    const SkeletonData skelData = BuildHumanoidSkeletonPreset(1.75f, true);
    const auto         rig      = Skeleton::BuildSkeleton(skelData);
    ASSERT_NE(rig, nullptr);
    EXPECT_GT(rig->GetSockets().size(), 0u);
    EXPECT_NE(rig->FindHumanoidBone(HumanoidBoneSlot::LeftUpperLeg), INVALID_BONE_ID);
    EXPECT_NE(rig->FindHumanoidBone(HumanoidBoneSlot::RightUpperLeg), INVALID_BONE_ID);

    const auto mesh = MakeTwoLegMesh();

    // 1. RigidPart binding maps left_leg -> LeftUpperLeg, right_leg -> RightUpperLeg cleanly.
    AutoSkinningSettings rigidCfg;
    rigidCfg.mode         = SkinSolverMode::RigidPart;
    rigidCfg.partBindings = {{"left_leg", "LeftUpperLeg"}, {"right_leg", "RightUpperLeg"}};
    AutoSkinningResult rigidOut;
    ASSERT_TRUE(ComputeAutoSkinning(mesh, *rig, rigidCfg, rigidOut));
    ASSERT_EQ(rigidOut.influences.size(), mesh.positions.size());
    EXPECT_LT(rigidOut.diagnostics.maxWeightSumError, 1e-4f);
    const BoneIndex leftLegBone  = rig->FindBoneIndex(Name("LeftUpperLeg"));
    const BoneIndex rightLegBone = rig->FindBoneIndex(Name("RightUpperLeg"));
    for (size_t i = 0; i < mesh.positions.size(); ++i) {
        const BoneIndex expected = mesh.vertexPartIds[i] == 0 ? leftLegBone : rightLegBone;
        EXPECT_EQ(rigidOut.influences[i].joints[0], expected);
        EXPECT_FLOAT_EQ(rigidOut.influences[i].weights[0], 1.f);
    }

    // 2. GeodesicVoxel keeps disconnected legs separated & matches parallel ThreadPool bit-for-bit.
    AutoSkinningSettings geoCfg;
    geoCfg.mode                = SkinSolverMode::GeodesicVoxel;
    geoCfg.defaultRadius       = 0.14f;
    geoCfg.smoothingIterations = 2;
    geoCfg.mirrorX             = true;

    // Add an explicit vertex override on vertex 0.
    SkinWeightOverride vtxOv;
    vtxOv.kind     = SkinOverrideKind::VertexIndices;
    vtxOv.boneName = "LeftFoot";
    vtxOv.weight   = 1.f;
    vtxOv.vertices = {0};
    geoCfg.overrides.push_back(vtxOv);

    AutoSkinningResult serialRes;
    ASSERT_TRUE(ComputeAutoSkinning(mesh, *rig, geoCfg, serialRes, nullptr));
    EXPECT_LT(serialRes.diagnostics.maxWeightSumError, 1e-4f);
    EXPECT_EQ(serialRes.inverseBindMatrices.size(), rig->GetNumBones());

    // Vertex 0 override honored.
    const BoneIndex leftFootBone = rig->FindBoneIndex(Name("LeftFoot"));
    EXPECT_EQ(serialRes.influences[0].joints[0], leftFootBone);
    EXPECT_GT(serialRes.influences[0].weights[0], 0.99f);

    // Every vertex sum == 1.0 and left-leg vertices are never dominated by right-leg bones.
    for (size_t v = 0; v < mesh.positions.size(); ++v) {
        const auto &inf = serialRes.influences[v];
        const float sum = inf.weights[0] + inf.weights[1] + inf.weights[2] + inf.weights[3];
        EXPECT_NEAR(sum, 1.f, 1e-4f);
        if (mesh.vertexPartIds[v] == 0) {
            EXPECT_NE(inf.joints[0], rightLegBone);
        }
    }

    // Parallel ThreadPool equivalence.
    ThreadPool pool(2);
    AutoSkinningResult parallelRes;
    ASSERT_TRUE(ComputeAutoSkinning(mesh, *rig, geoCfg, parallelRes, &pool));
    ASSERT_EQ(parallelRes.influences.size(), serialRes.influences.size());
    for (size_t v = 0; v < serialRes.influences.size(); ++v) {
        EXPECT_EQ(parallelRes.influences[v].joints, serialRes.influences[v].joints);
        for (int k = 0; k < 4; ++k) {
            EXPECT_FLOAT_EQ(parallelRes.influences[v].weights[k], serialRes.influences[v].weights[k]);
        }
    }
}

TEST(AnimationAuthoringTest, ClipAuthoringPresetsSemanticIkBakeAndPostProcess)
{
    const auto rig = Skeleton::BuildSkeleton(BuildHumanoidSkeletonPreset(1.75f, true));
    ASSERT_NE(rig, nullptr);

    // All 6 procedural presets generate valid clips with matching frame counts.
    for (uint8_t p = 0; p < static_cast<uint8_t>(ProceduralClipPreset::END); ++p) {
        ProceduralPresetParams params;
        params.preset     = static_cast<ProceduralClipPreset>(p);
        params.frameRate  = 30.f;
        params.frameCount = 24;
        AnimationClip clip(Name("preset"));
        const auto    st = GenerateProceduralClipPreset(*rig, params, clip);
        ASSERT_TRUE(st) << st.message;
        EXPECT_TRUE(clip.Validate(*rig));
        EXPECT_EQ(clip.GetFrameCount(), 24u);
        EXPECT_GT(clip.GetTracks().size(), 0u);
    }

    // Semantic pose bake with FK + 2-Bone IK + FootLock.
    SemanticPoseKeyframe k0;
    k0.frame = 0;
    k0.ikGoals.push_back({"RightUpperArm", "RightLowerArm", "RightHand", Vector3(0.35f, 1.25f, 0.35f), Vector3(0.4f, 0.8f, -0.3f), true, 1.f});
    SemanticPoseKeyframe k1;
    k1.frame = 15;
    k1.ikGoals.push_back({"RightUpperArm", "RightLowerArm", "RightHand", Vector3(0.25f, 1.50f, 0.45f), Vector3(0.4f, 0.8f, -0.3f), true, 1.f});

    AnimationClip baked(Name("BakedIk"));
    ASSERT_TRUE(BakeSemanticPoseKeyframes(*rig, 30.f, 16, {k0, k1}, baked, true));
    EXPECT_TRUE(baked.Validate(*rig));
    EXPECT_EQ(baked.GetFrameCount(), 16u);

    // Post-processing pipeline: Trim -> Mirror -> MakeLoopable -> BakeAdditive -> Resample.
    AnimationClip trimmed(Name("Trimmed"));
    ASSERT_TRUE(TrimClip(baked, 0, 10, trimmed));
    EXPECT_EQ(trimmed.GetFrameCount(), 11u);

    AnimationClip mirrored(Name("Mirrored"));
    ASSERT_TRUE(MirrorClip(trimmed, *rig, mirrored));
    EXPECT_TRUE(mirrored.Validate(*rig));

    ASSERT_TRUE(MakeClipLoopable(mirrored, *rig, 2));
    EXPECT_TRUE(mirrored.Validate(*rig));

    AnimationClip additive(Name("Additive"));
    ASSERT_TRUE(BakeAdditiveClip(mirrored, *rig, additive));
    EXPECT_TRUE(additive.Validate(*rig));

    AnimationClip resampled(Name("Resampled"));
    ASSERT_TRUE(ResampleClip(mirrored, *rig, 60.f, resampled));
    EXPECT_FLOAT_EQ(resampled.GetFrameRate(), 60.f);
    EXPECT_TRUE(resampled.Validate(*rig));
}
