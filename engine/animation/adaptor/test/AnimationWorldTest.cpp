#include <animation/IAnimationClipSource.h>
#include <animation/IAnimationSkeletonSource.h>
#include <animation/assets/GraphAsset.h>
#include <animation/core/AnimationClip.h>
#include <animation/world/AnimationComponent.h>
#include <animation/world/AnimationWorldHost.h>
#include <animation/world/SocketAttachmentComponent.h>

#include <atomic>
#include <filesystem>
#include <framework/asset/AssetManager.h>
#include <framework/interface/Interface.h>
#include <framework/world/TransformComponent.h>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <sstream>
#include <vector>

using namespace sky;
using namespace sky::animation;
using namespace sky::aurora;

namespace {

    class PoseContributor final : public IAnimationPoseContributor {
    public:
        PoseContributionStage    stage     = PoseContributionStage::PhysicsSecondary;
        PoseContributorThreading threading = PoseContributorThreading::MainThreadOnly;
        mutable std::atomic<int> evalCalls{0};
        std::function<AnimationPoseContribution(const AnimationPoseBase &)> evaluate;

        PoseContributionStage GetStage() const noexcept override
        {
            return stage;
        }

        PoseContributorThreading GetThreading() const noexcept override
        {
            return threading;
        }

        AnimationPoseContribution Evaluate(const AnimationPoseBase &base) const override
        {
            evalCalls.fetch_add(1, std::memory_order_relaxed);
            if (evaluate) {
                return evaluate(base);
            }
            AnimationPoseContribution result{{}, base.binding, base.revision, 1, base.models, {}};
            result.models[1][3].x += 3.f;
            for (const auto &model : result.models) {
                result.modelNormals.emplace_back(model.InverseTranspose());
            }
            return result;
        }
    };

    template <class T>
    struct Record {
        AnimationSourceResult<T> value;
    };

    template <class T>
    class Operation final : public IAnimationSourceRequest<T> {
    public:
        explicit Operation(std::shared_ptr<Record<T>> value) : record(std::move(value)) {}
        AnimationSourceResult<T> Poll() override { return record->value; }
        std::shared_ptr<Record<T>> record;
    };

    template <class T, class API>
    class Source final : public API {
    public:
        std::unordered_map<Uuid, std::shared_ptr<Record<T>>> records;
        uint64_t                                             serial = 0;

        uint64_t GetChangeSerial() const override { return serial; }

        AnimationSourceRequest<T> Request(const Uuid &id) override
        {
            const auto found = records.find(id);
            if (found == records.end()) {
                return {};
            }
            return AnimationSourceRequest<T>{std::make_shared<Operation<T>>(found->second)};
        }

        std::shared_ptr<Record<T>> Publish(const Uuid &id, CounterPtr<T> resource, uint64_t layout = 0)
        {
            auto next            = std::make_shared<Record<T>>();
            next->value.resource = std::move(resource);
            next->value.state    = AnimationSourceState::Ready;
            next->value.version  = {id, Uuid::Create(), 1, layout};
            records[id]          = next;
            return next;
        }
    };

    AnimClipPtr MakeWalkClip(float distance = 4.f)
    {
        AnimClipPtr clip = new AnimationClip(Name("walk"));
        clip->SetFrameRate(1.f);
        clip->SetSourceFrameCount(4);
        AnimBoneTrack track;
        track.boneName        = Name("root");
        track.position.times  = {0, 3};
        track.position.values = {Vector3(0.f), Vector3(distance, 0.f, 0.f)};
        EXPECT_TRUE(clip->AddTrack(std::move(track)));
        return clip;
    }

    class AnimationWorldTest : public testing::Test {
    protected:
        void SetUp() override
        {
            Interface<IAnimationClipSource>::Get()->Register(clips);
            Interface<IAnimationSkeletonSource>::Get()->Register(rigs);

            SkeletonData data;
            data.boneData = {{Name("root"), INVALID_BONE_ID}, {Name("hand_r"), 0}};
            data.refPos.resize(2);
            data.refPos[1].translation = Vector3(0.f, 2.f, 0.f);
            SocketData sock;
            sock.name                    = Name("hand_r_weapon");
            sock.boneName                = Name("hand_r");
            sock.localOffset.translation = Vector3(0.f, 0.5f, 0.f);
            data.sockets.push_back(sock);

            rig = Skeleton::BuildSkeleton(data);
            rigs.Publish(rigId, rig, rig->GetLayoutSignature());
            clips.Publish(clipId, MakeWalkClip());

            host  = CreateAnimationWorldHost();
            world = World::CreateWorld();
            world->AddSubSystem(Name(ANIMATION_WORLD_SYSTEM), host->CreateSystem().release());
        }

        void TearDown() override
        {
            world.Reset(nullptr);
            host.reset();
            Interface<IAnimationClipSource>::Get()->UnRegister();
            Interface<IAnimationSkeletonSource>::Get()->UnRegister();
        }

        Actor *AddAnimatedActor(bool autoplay = true, Uuid useClip = {})
        {
            auto                  *actor     = world->CreateActor();
            auto                  *component = actor->AddComponent<AnimationComponent>();
            AnimationComponentData config;
            config.skeleton = rigId;
            config.clip     = useClip ? useClip : clipId;
            config.autoplay = autoplay;
            EXPECT_TRUE(component->SetConfig(config));
            return actor;
        }

        Source<AnimationClip, IAnimationClipSource> clips;
        Source<Skeleton, IAnimationSkeletonSource>  rigs;
        Uuid                                        rigId  = Uuid::Create();
        Uuid                                        clipId = Uuid::Create();
        SkeletonPtr                                 rig;
        std::unique_ptr<AnimationWorldHost>         host;
        WorldPtr                                    world;
    };

    class AnimationGraphWorldTest : public AnimationWorldTest {
    protected:
        void SetUp() override
        {
            AnimationWorldTest::SetUp();
            std::error_code error;
            directory = std::filesystem::temp_directory_path(error) / ("sky-graph-world-" + Uuid::Create().ToString());
            ASSERT_FALSE(error);
            products = new NativeFileSystem(FilePath(directory));
            bundle   = graphId.ToString();
            AssetManager::Get()->AddAssetProductBundle(new HashedAssetBundle(products, bundle));

            graph.document   = graphId;
            graph.skeleton   = rigId;
            graph.parameters = {{parameter, "Weight", GraphParameterType::Float, 0.f}};
            const auto idle  = Uuid::Create();
            clips.Publish(idle, MakeWalkClip(0.f));

            GraphNode a, b, blend, output;
            a.id                 = Uuid::Create();
            a.kind               = GraphNodeKind::Clip;
            a.clip               = clipId;
            b.id                 = Uuid::Create();
            b.kind               = GraphNodeKind::Clip;
            b.clip               = idle;
            blend.id             = Uuid::Create();
            blend.kind           = GraphNodeKind::Blend2;
            blend.alphaParameter = parameter;
            output.id            = Uuid::Create();
            output.kind          = GraphNodeKind::Output;
            graph.nodes          = {a, b, blend, output};
            graph.links          = {
                {Uuid::Create(), b.id, GraphPin::Result, blend.id, GraphPin::PoseA},
                {Uuid::Create(), a.id, GraphPin::Result, blend.id, GraphPin::PoseB},
                {Uuid::Create(), blend.id, GraphPin::Result, output.id, GraphPin::Pose},
            };
            graph.output = output.id;
            Publish();
        }

        void TearDown() override
        {
            AnimationWorldTest::TearDown();
            AssetExecutor::Get()->WaitForAll();
            std::error_code error;
            std::filesystem::remove_all(directory, error);
            EXPECT_FALSE(error);
        }

        void Publish()
        {
            auto      *manager = AssetManager::Get();
            const auto asset   = std::static_pointer_cast<Asset<GraphAsset>>(manager->CreateBuildAsset(graphId, Name("AnimationGraph")));
            ASSERT_NE(asset, nullptr);
            ASSERT_TRUE(CompileGraphDefinition(graph, asset->Data().graph));
            ASSERT_TRUE(manager->SaveAsset(asset, bundle));
        }

        Actor *AddGraphActor(float value = 1.f)
        {
            auto *actor     = AddAnimatedActor();
            auto *component = actor->GetComponent<AnimationComponent>();
            auto  config    = component->GetData();
            config.mode     = AnimationMode::Graph;
            config.graph    = graphId;
            config.loop     = false;
            AnimationParameterOverride ov;
            ov.parameter  = parameter;
            ov.kind       = AnimationParamOverrideKind::Float;
            ov.floatValue = value;
            config.parameters = {ov};
            EXPECT_TRUE(component->SetConfig(config));
            return actor;
        }

        void Bind()
        {
            world->Tick(0.f);
            AssetExecutor::Get()->WaitForAll();
            world->Tick(0.f);
        }

        Uuid                  graphId   = Uuid::Create();
        Uuid                  parameter = Uuid::Create();
        GraphDefinition       graph;
        std::filesystem::path directory;
        NativeFileSystemPtr   products;
        std::string           bundle;
    };

} // namespace

TEST_F(AnimationGraphWorldTest, ProductBindingParametersAndControlArePerInstance)
{
    auto *a = AddGraphActor(1.f);
    auto *b = AddGraphActor(0.f);
    Bind();

    const auto first = host->Find(world.Get(), a->GetUuid());
    ASSERT_EQ(first.state, AnimationSourceState::Ready) << first.diagnostic.message;
    ASSERT_EQ(first.parameters.size(), 1u);
    EXPECT_FLOAT_EQ(std::get<float>(first.parameters[0].value), 1.f);

    world->StartSimulation();
    world->Tick(1.f);
    EXPECT_NEAR(host->Describe(world.Get(), a->GetUuid()).models[0][3].x, 4.f / 3.f, 1e-4f);
    EXPECT_NEAR(host->Describe(world.Get(), b->GetUuid()).models[0][3].x, 0.f, 1e-4f);

    // While simulating and playing, SetParameterByName defers evaluation to the next parallel Tick.
    const uint64_t playingRevBefore = host->Find(world.Get(), a->GetUuid()).poseRevision;
    EXPECT_TRUE(host->SetParameterByName(first.handle, "Weight", 0.5f));
    EXPECT_EQ(host->Find(world.Get(), a->GetUuid()).poseRevision, playingRevBefore);
    world->Tick(0.f);
    EXPECT_GT(host->Find(world.Get(), a->GetUuid()).poseRevision, playingRevBefore);
    EXPECT_NEAR(host->Describe(world.Get(), a->GetUuid()).models[0][3].x, 2.f / 3.f, 1e-4f);
    EXPECT_TRUE(host->SetParameterByName(first.handle, "Weight", 1.f));
    world->Tick(0.f);
    EXPECT_NEAR(host->Describe(world.Get(), a->GetUuid()).models[0][3].x, 4.f / 3.f, 1e-4f);

    // Pausing and mutating parameter immediately updates pose on EvaluateNow / SetParameter.
    EXPECT_TRUE(host->Control(first.handle, AnimationControlOp::Pause));
    EXPECT_TRUE(host->SetParameterByName(first.handle, "Weight", 0.5f));
    EXPECT_NEAR(host->Describe(world.Get(), a->GetUuid()).models[0][3].x, 2.f / 3.f, 1e-4f);

    // Paused actor does NOT bump poseRevision when world ticks with no state change.
    const uint64_t revBefore = host->Find(world.Get(), a->GetUuid()).poseRevision;
    world->Tick(1.f);
    const uint64_t revAfter = host->Find(world.Get(), a->GetUuid()).poseRevision;
    EXPECT_EQ(revBefore, revAfter);

    EXPECT_TRUE(host->Control(first.handle, AnimationControlOp::Stop));
    EXPECT_NEAR(host->Describe(world.Get(), a->GetUuid()).models[0][3].x, 0.f, 1e-4f);
}

TEST_F(AnimationWorldTest, ParallelForkJoinMatchesSerialBitExactlyAcrossManyActors)
{
    constexpr uint32_t kActors = 24;

    auto runSimulation = [&](bool forceSerial) {
        auto     localHost  = CreateAnimationWorldHost();
        WorldPtr localWorld = World::CreateWorld();
        localHost->SetForceSerialEval(forceSerial);
        localWorld->AddSubSystem(Name(ANIMATION_WORLD_SYSTEM), localHost->CreateSystem().release());

        std::vector<Uuid> actorIds;
        actorIds.reserve(kActors);
        for (uint32_t i = 0; i < kActors; ++i) {
            auto                  *actor = localWorld->CreateActor();
            auto                  *comp  = actor->AddComponent<AnimationComponent>();
            AnimationComponentData cfg;
            cfg.skeleton = rigId;
            cfg.clip     = clipId;
            cfg.autoplay = true;
            cfg.playRate = 0.5f + 0.1f * static_cast<float>(i % 5);
            EXPECT_TRUE(comp->SetConfig(cfg));
            actorIds.push_back(actor->GetUuid());
        }

        localWorld->StartSimulation();
        for (int f = 0; f < 5; ++f) {
            localWorld->Tick(0.15f);
        }

        std::vector<std::vector<Matrix4>> results;
        results.reserve(kActors);
        for (const auto &id : actorIds) {
            results.push_back(localHost->Describe(localWorld.Get(), id).models);
        }
        const auto telemetry = localHost->CollectTelemetry(localWorld.Get());
        EXPECT_EQ(telemetry.activeInstances, kActors);
        if (!forceSerial) {
            EXPECT_FALSE(telemetry.serialFallback);
            EXPECT_GT(telemetry.parallelChunks, 0u);
        }
        localWorld.Reset(nullptr);
        return results;
    };

    const auto serialPoses   = runSimulation(true);
    const auto parallelPoses = runSimulation(false);
    ASSERT_EQ(serialPoses.size(), parallelPoses.size());
    for (size_t i = 0; i < serialPoses.size(); ++i) {
        ASSERT_EQ(serialPoses[i].size(), parallelPoses[i].size());
        for (size_t b = 0; b < serialPoses[i].size(); ++b) {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    EXPECT_FLOAT_EQ(serialPoses[i][b][c][r], parallelPoses[i][b][c][r]);
                }
            }
        }
    }
}

TEST_F(AnimationWorldTest, ContributorsComposeInStageOrderAndNeverDoubleEvaluateOnDescribeAndQuery)
{
    auto *actor     = AddAnimatedActor();
    auto *component = actor->GetComponent<AnimationComponent>();
    ASSERT_TRUE(component->SetMode(AnimationMode::ReferencePose));
    component->SetClipUuid({});
    world->Tick(0.f);

    const auto status = host->Find(world.Get(), actor->GetUuid());
    ASSERT_EQ(status.state, AnimationSourceState::Ready);

    auto preIk   = std::make_shared<PoseContributor>();
    preIk->stage = PoseContributionStage::PreIK;
    preIk->evaluate = [](const AnimationPoseBase &base) {
        AnimationPoseContribution res{{}, base.binding, base.revision, 1, base.models, {}};
        res.models[1][3].x += 1.f;
        return res;
    };

    auto secondary   = std::make_shared<PoseContributor>();
    secondary->stage = PoseContributionStage::PhysicsSecondary;
    secondary->evaluate = [](const AnimationPoseBase &base) {
        AnimationPoseContribution res{{}, base.binding, base.revision, 1, base.models, {}};
        // Sees PreIK's +1.0 and multiplies it by 2.0 -> 2.0 (proves stage order PreIK -> PhysicsSecondary).
        res.models[1][3].x *= 2.f;
        return res;
    };

    AnimationPoseContributionToken tokPre, tokSec;
    ASSERT_TRUE(host->RegisterPoseContributor({status.handle, status.skeleton}, secondary, tokSec));
    ASSERT_TRUE(host->RegisterPoseContributor({status.handle, status.skeleton}, preIk, tokPre));

    // Duplicate registration in the same stage fails cleanly.
    AnimationPoseContributionToken dup;
    EXPECT_EQ(host->RegisterPoseContributor({status.handle, status.skeleton}, preIk, dup).error, AnimationError::InvalidPlayback);

    world->StartSimulation();
    world->Tick(0.016f);

    const int callsAfterTick = secondary->evalCalls.load();
    EXPECT_EQ(callsAfterTick, 1);

    // Calling Describe + Query reads the Phase C committed snapshot without re-evaluating contributors!
    const auto desc = host->Describe(world.Get(), actor->GetUuid());
    ASSERT_EQ(desc.state, SkeletalPoseState::Ready);
    EXPECT_FLOAT_EQ(desc.models[1][3].x, 2.f);

    const auto queried = host->Query(desc.instance, desc.skeleton);
    ASSERT_EQ(queried.state, SkeletalPoseState::Ready);
    EXPECT_EQ(queried.revision, desc.revision);
    EXPECT_EQ(secondary->evalCalls.load(), callsAfterTick);

    ASSERT_TRUE(host->UnregisterPoseContributor(tokPre));
    ASSERT_TRUE(host->UnregisterPoseContributor(tokSec));
}

TEST_F(AnimationWorldTest, SocketAttachmentCascadeCycleRejectionEditModeAndPoseQuery)
{
    auto *hero = AddAnimatedActor(false);
    hero->GetComponent<TransformComponent>()->SetLocalTransform(Transform{Vector3(10.f, 0.f, 0.f)});

    // Weapon attached to hero's `hand_r_weapon` socket (bone hand_r at y=2.0 + socket y=0.5 => world (10, 2.5, 0)).
    auto *weapon   = world->CreateActor();
    auto *weaponAt = weapon->AddComponent<SocketAttachmentComponent>();
    weaponAt->SetTargetActor(hero->GetUuid());
    weaponAt->SetTargetKind(AttachmentTargetKind::Socket);
    weaponAt->SetTargetName("hand_r_weapon");

    // Second skeleton for weapon so a muzzle actor can cascade onto weapon's socket (2-level topological chain).
    auto *weaponAnim = weapon->AddComponent<AnimationComponent>();
    ASSERT_TRUE(weaponAnim->SetMode(AnimationMode::ReferencePose));
    weaponAnim->SetSkeletonUuid(rigId);

    auto *muzzle   = world->CreateActor();
    auto *muzzleAt = muzzle->AddComponent<SocketAttachmentComponent>();
    muzzleAt->SetTargetActor(weapon->GetUuid());
    muzzleAt->SetTargetKind(AttachmentTargetKind::Socket);
    muzzleAt->SetTargetName("hand_r_weapon");

    // Even in edit mode (before StartSimulation), reference pose resolves attachments!
    world->Tick(0.f);

    const auto weaponPos = weapon->GetComponent<TransformComponent>()->GetWorldTransform().translation;
    EXPECT_NEAR(weaponPos.x, 10.f, 1e-3f);
    EXPECT_NEAR(weaponPos.y, 2.5f, 1e-3f);

    const auto muzzlePos = muzzle->GetComponent<TransformComponent>()->GetWorldTransform().translation;
    EXPECT_NEAR(muzzlePos.x, 10.f, 1e-3f);
    EXPECT_NEAR(muzzlePos.y, 5.0f, 1e-3f);

    // IAnimationPoseQuery works for static and dynamic sockets.
    const auto qStatic = host->QuerySocketTransform(world.Get(), hero->GetUuid(), Name("hand_r_weapon"));
    ASSERT_TRUE(qStatic.status) << qStatic.status.message;
    EXPECT_NEAR(qStatic.worldMatrix[3].x, 10.f, 1e-3f);
    EXPECT_NEAR(qStatic.worldMatrix[3].y, 2.5f, 1e-3f);

    Transform dynOff;
    dynOff.translation = Vector3(0.f, 1.f, 0.f);
    ASSERT_TRUE(host->AddDynamicSocket(world.Get(), hero->GetUuid(), Name("dyn_hat"), Name("hand_r"), dynOff));
    const auto qDyn = host->QuerySocketTransform(world.Get(), hero->GetUuid(), Name("dyn_hat"));
    ASSERT_TRUE(qDyn.status);
    EXPECT_NEAR(qDyn.worldMatrix[3].y, 3.f, 1e-3f);
    ASSERT_TRUE(host->RemoveDynamicSocket(world.Get(), hero->GetUuid(), Name("dyn_hat")));
    EXPECT_FALSE(host->QuerySocketTransform(world.Get(), hero->GetUuid(), Name("dyn_hat")).status);

    // Cycle detection: attaching hero to muzzle reports CycleDetected without crashing.
    auto *heroAt = hero->AddComponent<SocketAttachmentComponent>();
    heroAt->SetTargetActor(muzzle->GetUuid());
    heroAt->SetTargetKind(AttachmentTargetKind::Bone);
    heroAt->SetTargetName("root");
    world->Tick(0.f);
    EXPECT_EQ(heroAt->GetLastDiagnostic().error, AnimationError::CycleDetected);
}

TEST_F(AnimationWorldTest, RawInvalidJsonEnumsNeverNarrowOrOverwriteComponentData)
{
    AnimationComponent component;
    ASSERT_TRUE(component.SetMode(AnimationMode::ReferencePose));
    component.SetSkeletonUuid(rigId);

    std::stringstream serialized;
    StreamArchive     storage(serialized);
    {
        JsonOutputArchive archive(storage);
        component.SaveJson(archive);
    }

    AnimationComponent restored;
    JsonInputArchive   input(storage);
    ASSERT_TRUE(restored.TryLoadJson(input));
    EXPECT_EQ(restored.GetData(), component.GetData());
    EXPECT_FALSE(restored.SetMode(AnimationMode::END));

    const auto before = restored.GetData();
    for (const uint64_t raw : {uint64_t(AnimationMode::END), uint64_t(AnimationMode::END) + 1, uint64_t(258), UINT64_MAX}) {
        rapidjson::Document json;
        json.Parse(serialized.str().c_str());
        json["elements"]["mode"].SetUint64(raw);
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        json.Accept(writer);

        std::stringstream invalid(buffer.GetString());
        StreamArchive     invalidStorage(invalid);
        JsonInputArchive  archive(invalidStorage);
        EXPECT_EQ(restored.TryLoadJson(archive).error, AnimationError::InvalidAsset);
        EXPECT_EQ(restored.GetData(), before);
        std::string error;
        EXPECT_FALSE(restored.TryAttachToWorld(error));
        EXPECT_FALSE(error.empty());
    }

    const auto *mode = GetTypeNode(TypeInfo<AnimationMode>::RegisteredId());
    ASSERT_NE(mode, nullptr);
    EXPECT_EQ(mode->enums.size(), 3u);
    EXPECT_FALSE(mode->enums.contains(static_cast<uint64_t>(AnimationMode::END)));

    // Flat JSON payload without "elements" wrapper must also reject invalid enum values.
    {
        std::stringstream flatInvalid(R"({"mode": 258, "autoplay": true})");
        StreamArchive     flatStorage(flatInvalid);
        JsonInputArchive  flatArchive(flatStorage);
        EXPECT_EQ(restored.TryLoadJson(flatArchive).error, AnimationError::InvalidAsset);
        EXPECT_EQ(restored.GetData(), before);
    }
}

TEST_F(AnimationWorldTest, MixedMainThreadAndWorkerContributorsPreserveStageOrder)
{
    auto *actor = AddAnimatedActor(false);
    world->Tick(0.f);
    const auto status = host->Find(world.Get(), actor->GetUuid());
    ASSERT_EQ(status.state, AnimationSourceState::Ready);

    std::vector<int> executionOrder;
    auto             mtPreIk = std::make_shared<PoseContributor>();
    mtPreIk->stage           = PoseContributionStage::PreIK;
    mtPreIk->threading       = PoseContributorThreading::MainThreadOnly;
    mtPreIk->evaluate        = [&](const AnimationPoseBase &base) {
        executionOrder.push_back(1);
        return AnimationPoseContribution{{}, base.binding, base.revision, 1, base.models, {}};
    };

    auto workerSecondary       = std::make_shared<PoseContributor>();
    workerSecondary->stage     = PoseContributionStage::PhysicsSecondary;
    workerSecondary->threading = PoseContributorThreading::WorkerThreadSafe;
    workerSecondary->evaluate  = [&](const AnimationPoseBase &base) {
        executionOrder.push_back(2);
        return AnimationPoseContribution{{}, base.binding, base.revision, 1, base.models, {}};
    };

    AnimationPoseContributionToken tokPre;
    AnimationPoseContributionToken tokSec;
    ASSERT_TRUE(host->RegisterPoseContributor({status.handle, status.skeleton}, workerSecondary, tokSec));
    ASSERT_TRUE(host->RegisterPoseContributor({status.handle, status.skeleton}, mtPreIk, tokPre));

    world->StartSimulation();
    world->Tick(0.05f);

    ASSERT_EQ(executionOrder.size(), 2u);
    EXPECT_EQ(executionOrder[0], 1);
    EXPECT_EQ(executionOrder[1], 2);

    ASSERT_TRUE(host->UnregisterPoseContributor(tokPre));
    ASSERT_TRUE(host->UnregisterPoseContributor(tokSec));
}
