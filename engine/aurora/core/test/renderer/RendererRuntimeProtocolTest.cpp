#include "RendererRuntimeTestSupport.h"

TEST_P(RendererRuntimeProtocolTest, ExplicitComputeRejectsMissingActiveBatch)
{
    auto       packet  = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}});
    const auto feature = ExplicitPasses(info.backend, true);
    ASSERT_TRUE(feature);
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, feature->GetName(), feature});
    packet->extensions.push_back({feature->GetName(), {}, {viewport}});
    packet->readbacks.push_back(viewport);
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_FALSE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeProtocolTest, ExplicitFullscreenRejectsMissingActiveBatch)
{
    auto       packet  = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}});
    const auto feature = ExplicitPasses(info.backend, false, true);
    ASSERT_TRUE(feature);
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, feature->GetName(), feature});
    packet->extensions.push_back({feature->GetName(), {}, {viewport}});
    packet->readbacks.push_back(viewport);
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_FALSE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeProtocolTest, DuplicateTechniqueTagsFailBeforeRendering)
{
    auto packet = Scene();
    AddMesh(*packet);
    auto      &techniques = std::get<ResourceCpuReady>(packet->commands.back()).payload.material->techniques;
    const auto duplicate  = techniques.front();
    techniques.push_back(duplicate);
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_EQ(Find<RendererFailure>()->error.code, RendererErrorCode::INVALID_PACKET);
    EXPECT_FALSE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeProtocolTest, FeaturePreparationFailureNeverRecordsAndStillRetires)
{
    auto counters             = std::make_shared<FeatureCounters>();
    counters->failPreparation = true;
    auto packet               = Scene();
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("count"), std::make_shared<CountingFeature>(counters)});
    packet->extensions.push_back({Name("count"), {}, {viewport}});
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_FALSE(Find<FrameCompleted>());
    EXPECT_EQ(counters->preparations, 1u);
    EXPECT_EQ(counters->builds, 0u);
    events.clear();
    auto next = Packet();
    next->featureCommands.push_back(RetireRenderFeature{{0, 1}});
    next->readbacks = {viewport};
    Submit(std::move(next));
    Complete(sequence);
    EXPECT_TRUE(Until([&] { return Find<RenderFeatureRetired>(); }));
    EXPECT_EQ(counters->retired, 1u);
}

TEST_P(RendererRuntimeProtocolTest, B13FeatureBuildFailureDiscardsTheFrameThenRetires)
{
    auto counters  = std::make_shared<FeatureCounters>();
    counters->fail = true;
    auto packet    = Scene();
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("count"), std::make_shared<CountingFeature>(counters)});
    packet->extensions.push_back({Name("count"), {}, {viewport}});
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_FALSE(Find<FrameCompleted>());
    events.clear();
    auto next = Packet();
    next->featureCommands.push_back(RetireRenderFeature{{0, 1}});
    next->readbacks = {viewport};
    Submit(std::move(next));
    Complete(sequence);
    EXPECT_TRUE(Until([&] { return Find<RenderFeatureRetired>(); }));
    EXPECT_EQ(counters->retired, 1u);
    EXPECT_EQ(counters->builds, 1u);
}

TEST_P(RendererRuntimeProtocolTest, B13MalformedUiPayloadRejectsAtomicallyThenValidFrameContinues)
{
    auto packet = Scene();
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    auto payload = UiSnapshot({1, 1}, {viewport, 0});
    payload.bytes.pop_back();
    packet->extensions.push_back(std::move(payload));
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_EQ(Find<RendererFailure>()->error.code, RendererErrorCode::INVALID_PACKET);
    EXPECT_FALSE(Find<PacketApplied>());
    events.clear();
    auto valid = Scene();
    Submit(std::move(valid));
    Complete(sequence);
    EXPECT_TRUE(Pixels(sequence, viewport));
}

TEST_P(RendererRuntimeProtocolTest, EmptyFrameCompletesWithoutSubmissionAndQueueBackpressureRetainsOwnership)
{
    std::vector<uint64_t> accepted;
    for (uint32_t i = 0; i < info.maxPendingPackets + 1; ++i) {
        auto       packet   = Packet();
        const auto value    = packet->sequence;
        auto       result   = renderer->TrySubmit(packet);
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (result.status == PacketSubmitStatus::BUSY && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
            result = renderer->TrySubmit(packet);
        }
        ASSERT_EQ(result.status, PacketSubmitStatus::ACCEPTED);
        accepted.push_back(value);
    }
    auto blocked = Packet();
    EXPECT_EQ(renderer->PollEvents({}), 0u);
    EXPECT_EQ(renderer->TrySubmit(blocked).status, PacketSubmitStatus::BUSY);
    for (const auto value : accepted)
        Complete(value);
    Submit(std::move(blocked));
    Complete(sequence);
    for (const auto &event : events)
        if (const auto *complete = std::get_if<FrameCompleted>(&event))
            EXPECT_EQ(complete->submissionSerial, 0u);
}

TEST_P(RendererRuntimeProtocolTest, StaleEpochRejectsWholePacketAndLaterPacketsContinue)
{
    auto bad     = Scene();
    auto payload = Mesh();
    ++payload.resource.deviceEpoch;
    bad->commands.push_back(ResourceCpuReady{std::move(payload)});
    Submit(std::move(bad));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_FALSE(Find<PacketApplied>());
    EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
    events.clear();
    Submit(Scene());
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeProtocolTest, EveryMaterialVariantIsValidatedBeforeApplyingThePacket)
{
    for (int invalid = 0; invalid < 3; ++invalid) {
        SCOPED_TRACE(invalid);
        auto  packet    = Scene();
        auto  material  = Material();
        auto &technique = material.material->techniques.front();
        technique.variants.push_back({.program = technique.program});
        if (invalid == 0)
            technique.variants.front().program.backend = API::DEFAULT;
        else if (invalid == 1)
            technique.variants.front().program.vertex.reset();
        else
            technique.variants.push_back(technique.variants.front());
        packet->commands.push_back(ResourceCpuReady{std::move(material)});
        Submit(std::move(packet));
        ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
        EXPECT_FALSE(Find<PacketApplied>());
        EXPECT_EQ(Find<RendererFailure>()->error.code, RendererErrorCode::INVALID_PACKET);
        EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
        events.clear();
    }
    Submit(Scene());
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeProtocolTest, SceneProjectionFailureIsIsolatedAndViewUpdateResumesIt)
{
    auto packet = Scene();
    packet->readbacks.clear();
    auto &camera           = std::get<CreateView>(packet->commands.back()).desc;
    camera.view.v[0]       = std::numeric_limits<float>::max();
    camera.projection.v[0] = std::numeric_limits<float>::max();
    Submit(std::move(packet));
    Complete(sequence);
    EXPECT_TRUE(Find<ScenePrepareFailed>());
    EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
    ViewDesc fixed;
    fixed.scene  = scene;
    fixed.output = viewport;
    auto resume  = Packet({UpdateView{view, fixed, 1}});
    resume->readbacks.push_back(viewport);
    events.clear();
    Submit(std::move(resume));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
    EXPECT_FALSE(Find<ScenePrepareFailed>());
}

TEST_P(RendererRuntimeProtocolTest, InvalidWorkerConfigurationAndWrongThreadSubmissionAreRejected)
{
    auto invalid          = info;
    invalid.encodeWorkers = UINT32_MAX;
    auto creation         = provider->Create(invalid);
    ASSERT_TRUE(std::holds_alternative<RendererError>(creation));
    EXPECT_EQ(std::get<RendererError>(creation).code, RendererErrorCode::INVALID_ARGUMENT);
    auto               packet = Packet();
    PacketSubmitResult result;
    std::thread        other([&] { result = renderer->TrySubmit(packet); });
    other.join();
    EXPECT_EQ(result.status, PacketSubmitStatus::REJECTED);
    EXPECT_TRUE(packet);
    EXPECT_EQ(renderer->PollEvents({}), 0u);
    Submit(std::move(packet));
    Complete(sequence);
}

TEST_P(RendererRuntimeProtocolTest, PrepareKernelFailurePausesOnlyItsSceneAndCanResume)
{
    auto packet = Scene();
    packet->readbacks.clear();
    Matrix4 invalidWorld = RenderIdentityMatrix();
    invalidWorld.v[12]   = std::numeric_limits<float>::max();
    RenderLightDesc invalidLight{{1, 1, 1}, 1, std::numeric_limits<float>::max()};
    packet->commands.push_back(CreateRenderEntity{{scene, {0, 1}}, invalidWorld, {}, std::nullopt, nullptr, invalidLight});
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<ScenePrepareFailed>() && Find<RendererFailure>(); }));
    EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
    events.clear();
    const SceneId other{1, 1};
    ViewDesc      camera;
    camera.scene  = other;
    camera.output = viewport;
    auto next     = Packet({CreateScene{other, {}}, CreateView{{1, 1}, camera}});
    next->readbacks.push_back(viewport);
    Submit(std::move(next));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
    EXPECT_FALSE(Find<ScenePrepareFailed>());
    events.clear();
    auto resume = Packet({SetRenderTransform{{scene, {0, 1}}, RenderIdentityMatrix(), 1}, RemoveRenderLight{{scene, {0, 1}}, 2}, DestroyView{{1, 1}}});
    resume->readbacks.push_back(viewport);
    Submit(std::move(resume));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeProtocolTest, ScenePassRejectsWrongSharedLayoutAndDiscardsItsFrame)
{
    auto packet = Scene();
    AddMesh(*packet);
    auto &material = std::get<ResourceCpuReady>(packet->commands.back()).payload.material->techniques.front().program;
    ASSERT_FALSE(material.reflection.blocks.empty());
    ASSERT_FALSE(material.reflection.blocks.front().members.empty());
    material.reflection.resources.front().type = ShaderResourceType::STORAGE_IMAGE;
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_FALSE(Find<ViewportReadback>());
    events.clear();
    auto recover = Scene();
    recover->commands.push_back(DestroyRenderEntity{{scene, {0, 1}}});
    recover->readbacks = {viewport};
    Submit(std::move(recover));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {0, 0, 0});
}

TEST_P(RendererRuntimeProtocolTest, PassUniformRangeMismatchFailsBeforeGpuExecution)
{
    auto packet = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("header.color"), HeaderColor(renderer->GetInfo(), true)});
    packet->extensions.push_back(HeaderColorPayload(viewport, {1, 0, 0, 1}));
    packet->readbacks = {viewport};
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
    EXPECT_FALSE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeProtocolTest, MissingScenePassHasNoImplicitRasterFallback)
{
    auto packet = Scene();
    packet->featureCommands.clear();
    AddMesh(*packet);
    Submit(std::move(packet));
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
    EXPECT_NE(Find<RendererFailure>()->error.message.find("rendered RGBA8"), std::string::npos);
    EXPECT_FALSE(Find<ViewportReadback>());
    ASSERT_TRUE(std::any_of(events.begin(), events.end(), [&](const auto &event) {
        const auto *resource = std::get_if<ResourceStateChanged>(&event);
        return resource && resource->resource == Key(1202) && resource->state == RenderResourceState::RESIDENT;
    }));
    events.clear();
    auto next = Packet();
    ASSERT_FALSE(RegisterScenePass(*next, {63, 1}, TestShaderSources()));
    next->readbacks = {viewport};
    Submit(std::move(next));
    Complete(sequence);
    ASSERT_TRUE(Until([&] {
        return std::count_if(events.begin(), events.end(), [&](const auto &event) {
                   const auto *resource = std::get_if<ResourceStateChanged>(&event);
                   return resource && resource->state == RenderResourceState::RESIDENT && resource->resource == Key(1201);
               }) == 1;
    }));
    auto resident       = Packet();
    resident->readbacks = {viewport};
    Submit(std::move(resident));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {255, 0, 0});
}

INSTANTIATE_TEST_SUITE_P(WindowsProtocol, RendererRuntimeProtocolTest, testing::Values(0u, 1u, 2u));
