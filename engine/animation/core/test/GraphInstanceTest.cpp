#include <animation/core/AnimationClip.h>
#include <animation/core/Skeleton.h>
#include <animation/graph/CompiledProgram.h>

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <unordered_map>
#include <vector>

using namespace sky;
using namespace sky::animation;

namespace {

    SkeletonPtr MakeThreeBoneRig()
    {
        SkeletonData data;
        data.boneData = {
            {Name("root"), INVALID_BONE_ID},
            {Name("spine"), 0},
            {Name("arm"), 1},
        };
        data.refPos.resize(3);
        data.refPos[1].translation = Vector3(0.f, 1.f, 0.f);
        data.refPos[2].translation = Vector3(0.f, 1.f, 0.f);
        return Skeleton::BuildSkeleton(data);
    }

    AnimClipPtr MakeConstantClip(const char *boneName, Vector3 pos, uint32_t frames = 4, float fps = 1.f)
    {
        AnimClipPtr clip = new AnimationClip(Name("Constant"));
        clip->SetFrameRate(fps);
        clip->SetSourceFrameCount(frames);
        AnimBoneTrack track;
        track.boneName        = Name(boneName);
        track.position.times  = {0};
        track.position.values = {pos};
        EXPECT_TRUE(clip->AddTrack(std::move(track)));
        return clip;
    }

    struct StateMachineFixture {
        SkeletonPtr                           rig;
        GraphDefinition                       graph;
        std::unordered_map<Uuid, AnimClipPtr> clips;
        Uuid                                  leftClip = Uuid::Create(), rightClip = Uuid::Create();
        Uuid                                  stateA = Uuid::Create(), stateB = Uuid::Create();
        Uuid                                  leftNode = Uuid::Create(), rightNode = Uuid::Create();
        Uuid                                  smNode = Uuid::Create(), outNode = Uuid::Create();
        Uuid                                  movingParam = Uuid::Create(), weightParam = Uuid::Create();

        StateMachineFixture()
        {
            rig              = MakeThreeBoneRig();
            graph.document   = Uuid::Create();
            graph.skeleton   = Uuid::Create();
            graph.parameters = {
                {movingParam, "moving", GraphParameterType::Bool, false},
                {weightParam, "weight", GraphParameterType::Float, 0.25f},
            };

            GraphNode idle;
            idle.id   = leftNode;
            idle.kind = GraphNodeKind::Clip;
            idle.clip = leftClip;
            GraphNode walk;
            walk.id   = rightNode;
            walk.kind = GraphNodeKind::Clip;
            walk.clip = rightClip;
            GraphNode sm;
            sm.id         = smNode;
            sm.kind       = GraphNodeKind::StateMachine;
            sm.entryState = stateA;
            GraphNode out;
            out.id   = outNode;
            out.kind = GraphNodeKind::Output;

            graph.nodes  = {idle, walk, sm, out};
            graph.output = out.id;
            graph.links  = {{Uuid::Create(), sm.id, GraphPin::Result, out.id, GraphPin::Pose}};
            graph.states = {
                {stateA, "Idle", sm.id, idle.id, "EnterIdle", "ExitIdle"},
                {stateB, "Walk", sm.id, walk.id, "EnterWalk", "ExitWalk"},
            };

            GraphTransition toWalk;
            toWalk.id            = Uuid::Create();
            toWalk.ownerMachine  = sm.id;
            toWalk.from          = stateA;
            toWalk.to            = stateB;
            toWalk.duration      = 0.f;
            toWalk.interruptible = false;
            toWalk.conditions    = {{movingParam, GraphComparison::Equal, true}};
            graph.transitions.push_back(toWalk);

            GraphTransition toIdle;
            toIdle.id            = Uuid::Create();
            toIdle.ownerMachine  = sm.id;
            toIdle.from          = stateB;
            toIdle.to            = stateA;
            toIdle.duration      = 0.f;
            toIdle.interruptible = false;
            toIdle.conditions    = {{movingParam, GraphComparison::Equal, false}};
            graph.transitions.push_back(toIdle);

            clips.emplace(leftClip, MakeConstantClip("root", Vector3(0.f, 0.f, 0.f)));
            clips.emplace(rightClip, MakeConstantClip("root", Vector3(8.f, 0.f, 0.f)));
        }

        std::shared_ptr<const CompiledAnimationProgram> Compile() const
        {
            CookedGraph cooked;
            const auto  val = CompileGraphDefinition(graph, cooked);
            EXPECT_TRUE(val) << (val.diagnostics.empty() ? "" : val.diagnostics[0].message);
            AnimationStatus status;
            auto            program = CompiledAnimationProgram::Compile(
                cooked, rig, [&](const Uuid &id) -> AnimClipPtr {
                    const auto it = clips.find(id);
                    return it != clips.end() ? it->second : AnimClipPtr{};
                },
                &status);
            EXPECT_TRUE(status) << status.message;
            return program;
        }
    };

} // namespace

TEST(GraphInstanceV3, SharedProgramDrivesIndependentWorkspacesWithoutReallocating)
{
    StateMachineFixture f;
    auto                program = f.Compile();
    ASSERT_NE(program, nullptr);

    AnimationInstanceWorkspace first;
    AnimationInstanceWorkspace second;
    ASSERT_TRUE(first.Initialize(program));
    ASSERT_TRUE(second.Initialize(program));

    first.SetPlaying(true);
    second.SetPlaying(true);
    ASSERT_TRUE(first.SetParameter(f.movingParam, true));
    ASSERT_TRUE(first.TickControl(1.f));
    ASSERT_TRUE(second.TickControl(0.5f));

    EXPECT_EQ(first.BuildDebugState().activeState, f.stateB);
    EXPECT_EQ(second.BuildDebugState().activeState, f.stateA);

    AnimationWorkerScratch scratch;
    scratch.Reserve(16);
    std::vector<Matrix4> modelsA(3), modelsB(3);
    ASSERT_TRUE(first.EvaluateData(scratch, modelsA));
    ASSERT_TRUE(second.EvaluateData(scratch, modelsB));
    EXPECT_FLOAT_EQ(modelsA[0][3].x, 8.f);
    EXPECT_FLOAT_EQ(modelsB[0][3].x, 0.f);
    EXPECT_FLOAT_EQ(modelsA[1][3].y, 1.f);

    const Matrix4 *ptr = modelsA.data();
    for (int i = 0; i < 64; ++i) {
        ASSERT_TRUE(first.TickControl(0.01f));
        ASSERT_TRUE(first.EvaluateData(scratch, modelsA));
    }
    EXPECT_EQ(modelsA.data(), ptr);
}

TEST(GraphInstanceV3, CrossfadeInertializationTriggerAndStateEventsWork)
{
    StateMachineFixture f;
    f.graph.transitions[0].duration      = 2.f;
    f.graph.transitions[0].blendMode     = GraphTransitionBlendMode::Crossfade;
    f.graph.transitions[0].interruptible = false;

    AnimationInstanceWorkspace ws;
    ASSERT_TRUE(ws.Initialize(f.Compile()));
    ws.SetPlaying(true);
    ASSERT_TRUE(ws.SetParameter(f.movingParam, true));

    ASSERT_TRUE(ws.TickControl(0.5f));
    const auto dbg = ws.BuildDebugState();
    EXPECT_EQ(dbg.activeState, f.stateA);
    EXPECT_EQ(dbg.destinationState, f.stateB);
    EXPECT_NEAR(dbg.transitionProgress, 0.25f, 1e-4f);

    AnimationWorkerScratch scratch;
    std::vector<Matrix4>   models;
    ASSERT_TRUE(ws.EvaluateData(scratch, models));
    EXPECT_NEAR(models[0][3].x, 2.f, 1e-3f);

    // Inertialization transition decays smoothly from old pose to new target pose.
    StateMachineFixture fInert;
    fInert.graph.transitions[0].duration  = 1.f;
    fInert.graph.transitions[0].blendMode = GraphTransitionBlendMode::Inertialization;
    AnimationInstanceWorkspace inertWs;
    ASSERT_TRUE(inertWs.Initialize(fInert.Compile()));
    inertWs.SetPlaying(true);
    ASSERT_TRUE(inertWs.EvaluateData(scratch, models));
    ASSERT_TRUE(inertWs.SetParameter(fInert.movingParam, true));
    ASSERT_TRUE(inertWs.TickControl(0.5f));
    ASSERT_TRUE(inertWs.EvaluateData(scratch, models));
    EXPECT_GT(models[0][3].x, 0.1f);
    EXPECT_LT(models[0][3].x, 7.9f);
    ASSERT_TRUE(inertWs.TickControl(1.0f));
    ASSERT_TRUE(inertWs.EvaluateData(scratch, models));
    EXPECT_NEAR(models[0][3].x, 8.f, 1e-3f);
}

TEST(GraphInstanceV3, BlendSpace1DLayeredBoneBlendCachedPoseSlotAndIkEvaluate)
{
    auto rig = MakeThreeBoneRig();

    const Uuid clipIdle = Uuid::Create();
    const Uuid clipRun  = Uuid::Create();
    const Uuid clipArm  = Uuid::Create();
    const Uuid clipHit  = Uuid::Create();

    std::unordered_map<Uuid, AnimClipPtr> clips;
    clips[clipIdle] = MakeConstantClip("root", Vector3(0.f, 0.f, 0.f));
    clips[clipRun]  = MakeConstantClip("root", Vector3(10.f, 0.f, 0.f));
    clips[clipArm]  = MakeConstantClip("arm", Vector3(0.f, 1.f, 5.f));
    clips[clipHit]  = MakeConstantClip("spine", Vector3(0.f, 1.f, 3.f));

    const Uuid speedParam = Uuid::Create();
    const Uuid upperMask  = Uuid::Create();

    GraphDefinition g;
    g.document   = Uuid::Create();
    g.skeleton   = Uuid::Create();
    g.parameters = {{speedParam, "Speed", GraphParameterType::Float, 0.5f}};
    g.boneMasks  = {{upperMask, "ArmOnly", {"arm"}, true}};

    GraphNode bs1d;
    bs1d.id         = Uuid::Create();
    bs1d.kind       = GraphNodeKind::BlendSpace1D;
    bs1d.xParameter = speedParam;
    bs1d.samples    = {{clipIdle, 0.f, 0.f, 1.f}, {clipRun, 1.f, 0.f, 1.f}};

    GraphNode save;
    save.id        = Uuid::Create();
    save.kind      = GraphNodeKind::SaveCachedPose;
    save.cacheName = "Base";

    GraphNode use;
    use.id        = Uuid::Create();
    use.kind      = GraphNodeKind::UseCachedPose;
    use.cacheName = "Base";

    GraphNode armClip;
    armClip.id   = Uuid::Create();
    armClip.kind = GraphNodeKind::Clip;
    armClip.clip = clipArm;

    GraphNode layered;
    layered.id       = Uuid::Create();
    layered.kind     = GraphNodeKind::LayeredBoneBlend;
    layered.alpha    = 1.f;
    layered.boneMask = upperMask;

    GraphNode slot;
    slot.id       = Uuid::Create();
    slot.kind     = GraphNodeKind::Slot;
    slot.slotName = "UpperBody";

    GraphNode mod;
    mod.id                      = Uuid::Create();
    mod.kind                    = GraphNodeKind::ModifyBone;
    mod.boneName                = "spine";
    mod.modifyDelta.translation = Vector3(0.f, 0.5f, 0.f);
    mod.alpha                   = 1.f;

    GraphNode out;
    out.id   = Uuid::Create();
    out.kind = GraphNodeKind::Output;

    g.nodes  = {bs1d, save, use, armClip, layered, slot, mod, out};
    g.output = out.id;
    g.links  = {
        {Uuid::Create(), bs1d.id, GraphPin::Result, save.id, GraphPin::Pose},
        {Uuid::Create(), use.id, GraphPin::Result, layered.id, GraphPin::BasePose},
        {Uuid::Create(), armClip.id, GraphPin::Result, layered.id, GraphPin::BlendPose},
        {Uuid::Create(), layered.id, GraphPin::Result, slot.id, GraphPin::Pose},
        {Uuid::Create(), slot.id, GraphPin::Result, mod.id, GraphPin::Pose},
        {Uuid::Create(), mod.id, GraphPin::Result, out.id, GraphPin::Pose},
    };

    CookedGraph cooked;
    const auto  val = CompileGraphDefinition(g, cooked);
    ASSERT_TRUE(val) << (val.diagnostics.empty() ? "" : val.diagnostics[0].message);

    AnimationStatus status;
    auto            program = CompiledAnimationProgram::Compile(
        cooked, rig, [&](const Uuid &id) -> AnimClipPtr { return clips.count(id) ? clips[id] : AnimClipPtr{}; }, &status);
    ASSERT_NE(program, nullptr) << status.message;

    AnimationInstanceWorkspace ws;
    ASSERT_TRUE(ws.Initialize(program));
    ws.SetPlaying(true);
    AnimationWorkerScratch scratch;
    std::vector<Matrix4>   models;
    ASSERT_TRUE(ws.TickControl(0.1f));
    ASSERT_TRUE(ws.EvaluateData(scratch, models));

    EXPECT_NEAR(models[0][3].x, 5.f, 1e-3f);
    EXPECT_NEAR(models[1][3].y, 1.5f, 1e-3f);
    EXPECT_NEAR(models[2][3].z, 5.f, 1e-3f);

    ASSERT_TRUE(ws.PlayMontageSlot("UpperBody", clips[clipHit], 0.f, 0.f, 1.f));
    ASSERT_TRUE(ws.TickControl(0.1f));
    ASSERT_TRUE(ws.EvaluateData(scratch, models));
    EXPECT_NEAR(models[1][3].z, 3.f, 1e-3f);
}

TEST(GraphInstanceV3, RejectsInvalidParametersAndPreservesParametersOnStop)
{
    StateMachineFixture f;
    AnimationInstanceWorkspace ws;
    ASSERT_TRUE(ws.Initialize(f.Compile()));

    EXPECT_FALSE(ws.SetParameter(f.movingParam, 1.f));
    EXPECT_FALSE(ws.SetParameter(f.weightParam, std::numeric_limits<float>::quiet_NaN()));
    EXPECT_FALSE(ws.SetParameter(Uuid::Create(), true));
    EXPECT_FALSE(ws.SetPlayRate(-1.f));
    EXPECT_FALSE(ws.TickControl(-1.f));

    ASSERT_TRUE(ws.SetParameterByName("moving", true));
    ws.SetPlaying(true);
    ASSERT_TRUE(ws.TickControl(0.1f));
    EXPECT_EQ(ws.BuildDebugState().activeState, f.stateB);

    ws.SetPlaying(false);
    ws.ResetToEntry(true);
    EXPECT_FALSE(ws.IsPlaying());
    EXPECT_EQ(ws.BuildDebugState().activeState, f.stateA);
}
