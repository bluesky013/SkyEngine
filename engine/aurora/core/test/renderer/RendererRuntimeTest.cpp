#include "RendererRuntimeTestSupport.h"

TEST_P(RendererRuntimeTest, WorldBridgeProductionAssetsTransformAndRemovalReachPixels)
{
    struct CompilerScope {
        ShaderCompilerSlang compiler;
        IShaderCompiler    *previous = ShaderCompilerFactory::Get().GetCompiler();
        CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(&compiler);
        }
        ~CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } compiler;
    WorldPtr world = World::CreateWorld();
    auto    *actor = world->CreateActor();
    actor->AddComponent<StaticMeshComponent>()->SetMeshUuid(ScenePrimitiveId(ScenePrimitive::CUBE));
    auto *transform = actor->GetComponent<TransformComponent>();
    transform->SetLocalTranslation({0, 0, .5f});
    auto files = std::make_shared<ShaderFileSystem>();
    ASSERT_TRUE(LoadTestShaderSources(*files));
    auto source = CreateTestSceneAssetSource(std::move(files));
    ASSERT_NE(source, nullptr);
    RenderSceneBridge bridge(renderer->GetInfo(), source);
    bridge.SetWorld(world.Get());
    auto              packet = Scene();
    struct SceneProbe final : IFrameGraphFeature {
        std::atomic<uint32_t> draws{0}, extracted{0};
        Name                  GetName() const override
        {
            return Name("scene.probe");
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &, const FrameExtensionPayload &) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult BuildView(FrameGraphBuildContext &context, const PreparedViewData &view) override
        {
            draws.store(static_cast<uint32_t>(view.draws.size()));
            extracted.store(static_cast<uint32_t>(context.GetInputs().prepared->views.front().draws.size()));
            return FrameOperationComplete{};
        }
    };
    auto probe = std::make_shared<SceneProbe>();
    packet->featureCommands.push_back(RegisterRenderFeature{{62, 1}, probe->GetName(), probe});
    ASSERT_FALSE(bridge.Append(*packet, scene));
    ASSERT_TRUE(bridge.GetIssues().empty()) << bridge.GetIssues().front().message;
    ASSERT_EQ(std::count_if(packet->commands.begin(), packet->commands.end(),
                            [](const auto &command) { return std::holds_alternative<CreateRenderEntity>(command); }),
              1);
    Submit(std::move(packet));
    Complete(1);
    auto visible = Packet();
    visible->readbacks.push_back(viewport);
    ASSERT_FALSE(bridge.Append(*visible, scene));
    Submit(std::move(visible));
    Complete(2);
    EXPECT_EQ(probe->draws.load(), 1u);
    EXPECT_EQ(probe->extracted.load(), 1u);
    for (const auto &event : events) {
        if (const auto *failure = std::get_if<ResourceStateChanged>(&event); failure && failure->state == RenderResourceState::FAILED)
            ADD_FAILURE() << "Scene resource: " << failure->error.message;
        if (const auto *failure = std::get_if<ScenePrepareFailed>(&event))
            ADD_FAILURE() << "Scene prepare: " << failure->error.message;
    }
    Pixel(2, viewport, 4, 4, {166, 184, 209});
    transform->SetLocalTranslation({5, 0, .5f});
    auto moved = Packet();
    moved->readbacks.push_back(viewport);
    ASSERT_FALSE(bridge.Append(*moved, scene));
    Submit(std::move(moved));
    Complete(3);
    Pixel(3, viewport, 4, 4, {0, 0, 0});
    auto detached = world->DetachFromWorld(actor);
    auto removed  = Packet();
    removed->readbacks.push_back(viewport);
    ASSERT_FALSE(bridge.Append(*removed, scene));
    detached.reset();
    world.Reset(nullptr);
    source.reset();
    Submit(std::move(removed));
    Complete(4);
    ASSERT_TRUE(Until([&] { return Find<EntityDestroyed>() != nullptr; }));
    for (const auto &event : events)
        bridge.OnEvent(event);
    Pixel(4, viewport, 4, 4, {0, 0, 0});
}

TEST_P(RendererRuntimeTest, OpaqueQueueMixesUnlitLitAndCustomPrograms)
{
    struct CompilerScope {
        ShaderCompilerSlang compiler;
        IShaderCompiler    *previous = ShaderCompilerFactory::Get().GetCompiler();
        CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(&compiler);
        }
        ~CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } scope;
    auto files  = TestShaderSources();
    auto source = CreateTestSceneAssetSource(files);
    auto unlit  = source->ResolveMesh(ScenePrimitiveId(ScenePrimitive::CUBE), {}, renderer->GetInfo());
    auto lit    = source->ResolveMesh(ScenePrimitiveId(ScenePrimitive::CUBE), SceneLitMaterialId(), renderer->GetInfo());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneMeshResources>>(unlit));
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneMeshResources>>(lit));
    const auto first  = std::get<std::shared_ptr<const SceneMeshResources>>(unlit);
    const auto second = std::get<std::shared_ptr<const SceneMeshResources>>(lit);
    ASSERT_TRUE(first && second);
    ASSERT_TRUE(files->AddVirtualFile("custom/Surface.slang", R"(
        #include <aurora/pipeline/GlobalBlock.slangh>
        #include <aurora/pipeline/OpaquePass.slangh>
        #include <aurora/pipeline/SceneBatch.slangh>
        float4 CustomPosition(float3 p : POSITION) : SV_Position { return mul(gOpaquePass.viewProjection, mul(gSceneBatch.world, float4(p, 1))); }
        [AuroraResource(2,1,"custom/Surface")] [[vk::binding(1,2)]] Texture2D<float4> albedo : register(t1, space2);
        [AuroraResource(2,2,"custom/Surface")] [[vk::binding(2,2)]] SamplerState sampling : register(s2, space2);
        float4 CustomSurface() : SV_Target { return albedo.Sample(sampling, float2(.5, .5)); }
    )"));
    ASSERT_TRUE(files->AddVirtualFile("custom/Surface.slang.json", R"({"entries":["CustomPosition","CustomSurface"],"variants":[]})"));
    auto code = CompileShaderTechnique(*files, info.backend, {{"custom/Surface.slang", "CustomPosition"}, {"custom/Surface.slang", "CustomSurface"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(code));
    RenderResourcePayload custom;
    custom.resource = Key(1260);
    custom.format   = Name("runtime-material");
    {
        RenderMaterialTechnique technique;
        technique.tag            = Name("opaque");
        technique.program        = std::get<RenderTechniqueData>(std::move(code));
        technique.parameters.set = 2;
        technique.parameters.images.push_back({Name("albedo"), Key(1261)});
        technique.parameters.samplers.push_back({Name("sampling"), {}});
        custom.material.emplace().techniques.push_back(std::move(technique));
    }
    auto packet                                               = Scene();
    std::get<CreateViewport>(packet->commands[1]).desc.extent = {24, 8};
    for (const auto &payload : first->payloads)
        packet->commands.push_back(ResourceCpuReady{*payload});
    for (const auto &payload : second->payloads)
        if (payload->material)
            packet->commands.push_back(ResourceCpuReady{*payload});
    const auto            customKey = custom.resource;
    RenderResourcePayload texture;
    texture.resource       = Key(1261);
    texture.format         = Name("pass.rgba8");
    texture.bytes          = {0, 0, 255, 255};
    texture.metadata.image = RenderImageLayout{1, 1};
    packet->commands.push_back(ResourceCpuReady{std::move(texture)});
    packet->commands.push_back(ResourceCpuReady{std::move(custom)});
    const std::array<RenderResourceBinding, 3> materials{first->parts.front().material, second->parts.front().material, {customKey, 1}};
    for (uint32_t i = 0; i < 3; ++i) {
        TestEntity entity;
        entity.mesh       = first->parts.front().mesh;
        entity.material   = materials[i];
        entity.world.v[0] = entity.world.v[5] = entity.world.v[10] = .4f;
        entity.world.v[12]                                         = (static_cast<float>(i) - 1) * (2.f / 3);
        entity.world.v[14]                                         = .5f;
        packet->commands.push_back(entity.Create({scene, {i, 1}}));
    }
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {166, 184, 209});
    Pixel(sequence, viewport, 12, 4, {5, 6, 6});
    Pixel(sequence, viewport, 20, 4, {0, 0, 255});
}

TEST_P(RendererRuntimeTest, RelocatedProductsRenderSceneWithoutSourcesOrCompiler)
{
    const auto root = std::filesystem::path(SHADER_TEST_PACKAGE_ROOT);
    if (!std::filesystem::is_regular_file(root / "requirements.json"))
        GTEST_SKIP() << "Run run_shader_package_tests.py first";
    struct NoCompiler {
        IShaderCompiler *previous = ShaderCompilerFactory::Get().GetCompiler();
        NoCompiler()
        {
            ShaderCompilerFactory::Get().Register(nullptr);
        }
        ~NoCompiler()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } noCompiler;
    FileSystemPtr products(new NativeFileSystem(FilePath(root.string())));
    auto          sources  = std::make_shared<ShaderFileSystem>();
    auto          source   = CreateTestSceneAssetSource(sources, {}, products);
    const auto    resolved = source->ResolveMesh(ScenePrimitiveId(ScenePrimitive::CUBE), {}, renderer->GetInfo());
    if (const auto *error = std::get_if<RendererError>(&resolved))
        ADD_FAILURE() << static_cast<int>(error->code) << ": " << error->message;
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const SceneMeshResources>>(resolved));
    const auto resources = std::get<std::shared_ptr<const SceneMeshResources>>(resolved);
    ASSERT_TRUE(resources);
    auto     packet = Packet({CreateScene{scene, {}}, CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}});
    ViewDesc camera;
    camera.scene  = scene;
    camera.output = viewport;
    packet->commands.push_back(CreateView{view, camera});
    ASSERT_FALSE(RegisterScenePass(*packet, {63, 1}, sources, products));
    TestEntity entity;
    entity.mesh        = resources->parts.front().mesh;
    entity.material    = resources->parts.front().material;
    entity.world.v[14] = .5f;
    packet->commands.push_back(entity.Create({scene, {0, 1}}));
    for (const auto &payload : resources->payloads)
        packet->commands.push_back(ResourceCpuReady{*payload});
    packet->readbacks.push_back(viewport);
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {166, 184, 209});
    EXPECT_EQ(ShaderCompilerFactory::Get().GetCompiler(), nullptr);
}

TEST_P(RendererRuntimeTest, B13OffscreenToUiPixelsAndStaleRevisionSkipsOldContents)
{
    const ViewportId ui{1, 1};
    auto             packet = Scene();
    AddMesh(*packet);
    ViewportDesc target;
    target.extent = {16, 8};
    packet->commands.push_back(CreateViewport{ui, target});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    packet->extensions.push_back(UiSnapshot(ui, {viewport, 0}));
    packet->readbacks.push_back(ui);
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, ui, 8, 4, {255, 0, 0});
    Pixel(sequence, ui, 0, 0, {0, 0, 0});
    auto stale = Packet({ResizeViewport{viewport, {12, 6}, 1}});
    stale->extensions.push_back(UiSnapshot(ui, {viewport, 0}));
    stale->readbacks = {ui};
    Submit(std::move(stale));
    Complete(sequence);
    Pixel(sequence, ui, 8, 4, {0, 0, 0});
    auto fresh = Packet();
    fresh->extensions.push_back(UiSnapshot(ui, {viewport, 1}));
    fresh->readbacks = {ui};
    Submit(std::move(fresh));
    Complete(sequence);
    Pixel(sequence, ui, 8, 4, {255, 0, 0});
}

TEST_P(RendererRuntimeTest, B13TwoCamerasSecondSceneAndUiLoadUseSeparateConstants)
{
    const ViewportId cameraOutput{1, 1}, secondOutput{2, 1};
    const SceneId    secondScene{1, 1};
    auto             packet = Scene();
    AddMesh(*packet);
    ViewportDesc other;
    other.extent = {16, 12};
    packet->commands.push_back(CreateViewport{cameraOutput, other});
    other.extent = {12, 16};
    packet->commands.push_back(CreateViewport{secondOutput, other});
    ViewDesc camera;
    camera.scene      = scene;
    camera.output     = cameraOutput;
    camera.view.v[12] = 1.f;
    packet->commands.push_back(CreateView{{1, 1}, camera});
    packet->commands.push_back(CreateScene{secondScene, {}});
    camera.scene  = secondScene;
    camera.output = secondOutput;
    camera.view   = RenderIdentityMatrix();
    packet->commands.push_back(CreateView{{2, 1}, camera});
    auto green     = Material();
    green.resource = Key(1203);
    const float tint[]{0, 1, 0, 1};
    green.material->techniques.front().parameters.values.front().value = MakeShaderData(Vector4{tint[0], tint[1], tint[2], tint[3]});
    TestEntity entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1203), 1};
    packet->commands.push_back(entity.Create({secondScene, {0, 1}}));
    packet->commands.push_back(ResourceCpuReady{std::move(green)});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    packet->extensions.push_back(UiSnapshot(secondOutput, {viewport, 0}, .5f));
    packet->readbacks = {viewport, cameraOutput, secondOutput};
    Submit(std::move(packet));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {255, 0, 0});
    Pixel(sequence, cameraOutput, 4, 6, {0, 0, 0});
    Pixel(sequence, cameraOutput, 12, 6, {255, 0, 0});
    Pixel(sequence, secondOutput, 6, 8, {128, 127, 0});
    auto next       = Packet({DestroyRenderEntity{{scene, {0, 1}}}});
    next->readbacks = {viewport, secondOutput};
    Submit(std::move(next));
    Complete(sequence);
    Pixel(sequence, viewport, 4, 4, {0, 0, 0});
    Pixel(sequence, secondOutput, 6, 8, {0, 255, 0});
}

TEST_P(RendererRuntimeTest, B13TransparentFragmentsPreserveOrderAndClipAcrossQueuedFrames)
{
    const ViewportId ui{1, 1};
    auto             initial = Scene();
    AddMesh(*initial);
    ViewportDesc desc;
    desc.extent = {16, 8};
    initial->commands.push_back(CreateViewport{ui, desc});
    initial->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    Submit(std::move(initial));
    Complete(sequence);
    ASSERT_TRUE(Until([&] {
        return std::count_if(events.begin(), events.end(), [](const auto &event) {
                   const auto *state = std::get_if<ResourceStateChanged>(&event);
                   return state && state->state == RenderResourceState::RESIDENT;
               }) == 2;
    }));
    RenderUiSnapshot snapshot;
    snapshot.output = ui;
    for (uint32_t i = 0; i < 97; ++i) {
        const auto                 base = static_cast<uint32_t>(snapshot.vertices.size());
        const std::array<float, 4> tint{i % 2 ? 0.f : 1.f, 1, 1, .5f};
        snapshot.vertices.insert(snapshot.vertices.end(), {{0, 0, 0, 0, tint}, {1, 0, 1, 0, tint}, {0, 1, 0, 1, tint}, {1, 1, 1, 1, tint}});
        snapshot.indices.insert(snapshot.indices.end(), {base, base + 1, base + 2, base + 2, base + 1, base + 3});
        snapshot.draws.push_back({{viewport, 0}, i * 6, 6, {0, 0, .5f, 1}});
    }
    for (uint32_t i = 0; i < 3; ++i) {
        auto packet  = Packet();
        auto encoded = EncodeRenderUiSnapshot(Name("ui"), snapshot);
        ASSERT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
        packet->extensions.push_back(std::get<FrameExtensionPayload>(std::move(encoded)));
        packet->readbacks = {ui};
        Submit(std::move(packet));
    }
    Complete(sequence);
    for (uint64_t seq = 2; seq <= sequence; ++seq) {
        Pixel(seq, ui, 4, 4, {170, 0, 0});
        Pixel(seq, ui, 12, 4, {0, 0, 0});
    }
}

TEST_P(RendererRuntimeTest, PublicCreateOwnsOneDeviceAndEpochChangesAfterStop)
{
    const auto epoch     = renderer->GetInfo().deviceEpoch;
    const auto duplicate = provider->Create(info);
    ASSERT_TRUE(std::holds_alternative<RendererError>(duplicate));
    EXPECT_EQ(std::get<RendererError>(duplicate).code, RendererErrorCode::NOT_READY);
    Stop();
    events.clear();
    Create();
    EXPECT_GT(renderer->GetInfo().deviceEpoch, epoch);
}

TEST_P(RendererRuntimeTest, OffscreenSceneClearReadbackAndDestroyAcknowledgements)
{
    Submit(Scene());
    Complete(sequence);
    const auto *pixels = Find<ViewportReadback>();
    ASSERT_TRUE(pixels);
    ASSERT_EQ(pixels->bytes.size(), 8 * 8 * 4);
    for (size_t i = 0; i < pixels->bytes.size(); i += 4) {
        EXPECT_EQ(pixels->bytes[i], 0);
        EXPECT_EQ(pixels->bytes[i + 3], 255);
    }
    Submit(Packet({DestroyView{view}, DestroyViewport{viewport}, DestroyScene{scene}}));
    Complete(sequence);
    ASSERT_TRUE(Until([&] { return Find<ViewportDestroyed>() && Find<SceneDestroyed>() && Find<ViewDestroyed>(); }));
}

TEST_P(RendererRuntimeTest, FirstFrameUploadsExactCandidatesAndDrawsPixels)
{
    auto       packet = Scene();
    TestEntity entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {Key(1202), 1};
    packet->commands.emplace_back(entity.Create({scene, {0, 1}}));
    packet->commands.emplace_back(ResourceCpuReady{Mesh()});
    packet->commands.emplace_back(ResourceCpuReady{Material()});
    Submit(std::move(packet));
    Complete(sequence);
    const auto *pixels = Find<ViewportReadback>();
    ASSERT_TRUE(pixels);
    const auto center = (4 * 8 + 4) * 4;
    ASSERT_GT(pixels->bytes.size(), center + 3);
    EXPECT_EQ(pixels->bytes[center], 255);
    EXPECT_EQ(pixels->bytes[center + 1], 0);
    EXPECT_EQ(pixels->bytes[center + 3], 255);
    EXPECT_TRUE(Until([&] {
        return std::count_if(events.begin(), events.end(), [](const auto &event) {
                   const auto *resource = std::get_if<ResourceStateChanged>(&event);
                   return resource && resource->state == RenderResourceState::RESIDENT;
               }) == 2;
    }));
}

TEST_P(RendererRuntimeTest, ResizeAndHandleReuseRespectRetirement)
{
    Submit(Scene());
    Complete(sequence);
    events.clear();
    auto resize = Packet({ResizeViewport{viewport, {12, 10}, 1}});
    resize->readbacks.push_back(viewport);
    Submit(std::move(resize));
    Complete(sequence);
    const auto *pixels = Find<ViewportReadback>();
    ASSERT_TRUE(pixels);
    EXPECT_EQ(pixels->bytes.size(), 12 * 10 * 4);
    Submit(Packet({DestroyView{view}, DestroyViewport{viewport}}));
    ASSERT_TRUE(Until([&] { return Find<ViewportDestroyed>(); }));
    const ViewportId next{0, 2};
    const ViewId     nextView{0, 2};
    ViewDesc         camera;
    camera.scene  = scene;
    camera.output = next;
    ViewportDesc desc;
    desc.extent    = {4, 4};
    auto recreated = Packet({CreateViewport{next, desc}, CreateView{nextView, camera}, DestroyViewport{viewport}});
    recreated->readbacks.push_back(next);
    events.clear();
    Submit(std::move(recreated));
    Complete(sequence);
    ASSERT_TRUE(Find<ViewportReadback>());
    EXPECT_EQ(Find<ViewportReadback>()->viewport, next);
}

TEST_P(RendererRuntimeTest, NativeWindowAndOffscreenSubmitTogetherAndCloseSeparately)
{
    WNDCLASSW cls{};
    cls.lpfnWndProc   = DefWindowProcW;
    cls.hInstance     = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"AuroraB12Runtime";
    RegisterClassW(&cls);
    const auto window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls.lpszClassName, L"Aurora B12", WS_POPUP, 0, 0, 64, 64, nullptr,
                                        nullptr, cls.hInstance, nullptr);
    ASSERT_TRUE(window);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    const ViewportId native{1, 1};
    auto             packet = Scene();
    ViewportDesc     desc;
    desc.kind         = ViewportKind::NATIVE_WINDOW;
    desc.extent       = {64, 64};
    desc.format       = PixelFormat::BGRA8_UNORM;
    desc.nativeWindow = reinterpret_cast<uintptr_t>(window);
    ViewDesc camera;
    camera.scene  = scene;
    camera.output = native;
    packet->commands.push_back(CreateViewport{native, desc});
    packet->commands.push_back(CreateView{{1, 1}, camera});
    packet->commands.push_back(ResourceCpuReady{Mesh()});
    Submit(std::move(packet));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
    ShowWindow(window, SW_MINIMIZE);
    auto minimized = Packet();
    auto late      = Mesh();
    late.resource  = Key(1203);
    minimized->commands.push_back(ResourceCpuReady{std::move(late)});
    minimized->readbacks.push_back(viewport);
    events.clear();
    Submit(std::move(minimized));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
    ShowWindow(window, SW_SHOWNOACTIVATE);
    auto close = Packet({DestroyViewport{native}});
    Submit(std::move(close));
    const bool closed = Until([&] {
        return std::any_of(events.begin(), events.end(), [&](const auto &event) {
            const auto *destroyed = std::get_if<ViewportDestroyed>(&event);
            return destroyed && destroyed->viewport == native;
        });
    });
    EXPECT_TRUE(closed);
    if (!closed)
        Stop();
    DestroyWindow(window);
    if (!closed)
        return;
    events.clear();
    auto next = Packet();
    next->readbacks.push_back(viewport);
    Submit(std::move(next));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeTest, EncodingFailureDiscardsOnlyTheFrameAndFollowingFrameCanRender)
{
    {
        EncodeFault fault(*Instance::Get()->GetDevice());
        Submit(Scene());
        ASSERT_TRUE(Until([&] { return Find<RendererFailure>(); }));
        EXPECT_TRUE(fault.triggered);
        EXPECT_FALSE(Find<ViewportReadback>());
        EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
    }
    events.clear();
    auto next = Packet();
    next->readbacks.push_back(viewport);
    Submit(std::move(next));
    Complete(sequence);
    EXPECT_TRUE(Find<ViewportReadback>());
}

TEST_P(RendererRuntimeTest, RotatedSurfacePreservesLogicalCameraAndMapsItsOutputOnce)
{
    if (info.backend != API::VULKAN)
        GTEST_SKIP() << "Vulkan surface metadata probe";
    struct WindowGuard {
        HWND handle = nullptr;
        ~WindowGuard()
        {
            if (handle)
                DestroyWindow(handle);
        }
    } window;
    WNDCLASSW cls{};
    cls.lpfnWndProc   = DefWindowProcW;
    cls.hInstance     = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"AuroraRotatedCameraOutput";
    RegisterClassW(&cls);
    window.handle = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls.lpszClassName, L"Rotated camera output", WS_POPUP, 0, 0, 80, 40, nullptr,
                                    nullptr, cls.hInstance, nullptr);
    ASSERT_TRUE(window.handle);
    ShowWindow(window.handle, SW_SHOWNOACTIVATE);
    RotatedSurfaceProbe surface(*static_cast<VulkanDevice *>(Instance::Get()->GetDevice()), [&] { Stop(); });
    struct MappingProbe final : IFrameGraphFeature {
        Name GetName() const override
        {
            return Name("output.mapping.probe");
        }
        FrameOperationResult BuildFrame(FrameGraphBuildContext &, const FrameExtensionPayload &) override
        {
            return FrameOperationComplete{};
        }
        FrameOperationResult BuildView(FrameGraphBuildContext &context, const PreparedViewData &view) override
        {
            const auto target = context.GetOutput(view.view.output);
            if (!target)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing rotated output"};
            projection          = view.view.projection;
            mapping             = target->logicalToClip;
            transform           = target->transform;
            auto sceneToLogical = RenderIdentityMatrix();
            sceneToLogical.v[5] = -1;
            clip                = mapping * sceneToLogical * projection * view.view.view * Vector4{-.4f, .2f, .25f, 1};
            FrameRasterPass pass;
            pass.color          = target->color;
            const auto rendered = context.Raster(std::move(pass));
            if (std::holds_alternative<FrameError>(rendered))
                return rendered;
            return context.Export(target->color);
        }
        Matrix4          projection, mapping;
        Vector4          clip;
        SurfaceTransform transform = SurfaceTransform::IDENTITY;
    };
    auto     probe = std::make_shared<MappingProbe>();
    ViewDesc camera;
    camera.scene           = scene;
    camera.output          = viewport;
    camera.projection.v[0] = .5f;
    camera.projection.v[5] = .75f;
    camera.view.v[12]      = .1f;
    camera.view.v[13]      = .05f;
    ViewportDesc output;
    output.kind         = ViewportKind::NATIVE_WINDOW;
    output.extent       = {80, 40};
    output.nativeWindow = reinterpret_cast<uintptr_t>(window.handle);
    auto packet         = Packet({CreateScene{scene, {}}, CreateViewport{viewport, output}, CreateView{view, camera}});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, probe->GetName(), probe});
    Submit(std::move(packet));
    Complete(sequence);
    EXPECT_EQ(probe->transform, SurfaceTransform::ROTATE_90);
    auto expectedMapping = RenderIdentityMatrix();
    expectedMapping.v[0] = expectedMapping.v[5] = 0;
    expectedMapping.v[1]                        = 1;
    expectedMapping.v[4]                        = -1;
    for (uint32_t i = 0; i < 16; ++i) {
        EXPECT_FLOAT_EQ(probe->projection.v[i], camera.projection.v[i]) << i;
        EXPECT_FLOAT_EQ(probe->mapping.v[i], expectedMapping.v[i]) << i;
    }
    EXPECT_NEAR(probe->clip.x, .1875f, 1e-6f);
    EXPECT_NEAR(probe->clip.y, -.15f, 1e-6f);
    EXPECT_FLOAT_EQ(probe->clip.z, .25f);
    EXPECT_FLOAT_EQ(probe->clip.w, 1);
}

TEST_P(RendererRuntimeTest, QueuedResizeFramesRetainTheirOwnOutputVersions)
{
    Stop();
    events.clear();
    info.inflightFrames    = 1;
    info.maxPendingPackets = 16;
    Create();
    Submit(Scene());
    for (uint32_t size = 9; size <= 16; ++size) {
        auto packet = Packet({ResizeViewport{viewport, {size, size + 1}, size - 8}});
        packet->readbacks.push_back(viewport);
        Submit(std::move(packet));
    }
    renderer->RequestShutdown();
    Complete(sequence);
    ASSERT_TRUE(Until([&] {
        return std::count_if(events.begin(), events.end(), [](const auto &event) { return std::holds_alternative<ViewportReadback>(event); }) == 9;
    }));
    for (const auto &event : events) {
        if (const auto *readback = std::get_if<ViewportReadback>(&event)) {
            const auto width = static_cast<uint32_t>(readback->sequence + 7);
            EXPECT_EQ(readback->extent.width, width);
            EXPECT_EQ(readback->extent.height, width == 8 ? 8u : width + 1);
            EXPECT_EQ(readback->bytes.size(), uint64_t(readback->extent.width) * readback->extent.height * 4);
        }
    }
    EXPECT_TRUE(Until([&] { return Find<RendererStopped>(); }));
}

TEST_P(RendererRuntimeTest, DeviceLossDrainsAcceptedPacketsAndAllowsAReplacementRenderer)
{
    const auto epoch = renderer->GetInfo().deviceEpoch;
    {
        EncodeFault fault(*Instance::Get()->GetDevice(), true);
        Submit(Scene());
        ASSERT_TRUE(Until([&] { return Find<RendererStopped>(); }));
        ASSERT_TRUE(Find<RendererFailure>());
        EXPECT_EQ(Find<RendererFailure>()->error.code, RendererErrorCode::DEVICE_LOST);
        EXPECT_EQ(std::count_if(events.begin(), events.end(),
                                [&](const auto &event) {
                                    const auto *failure = std::get_if<RendererFailure>(&event);
                                    return failure && failure->packetSequence == sequence;
                                }),
                  1);
        EXPECT_FALSE(Find<ViewportReadback>());
        Stop();
    }
    events.clear();
    Create();
    EXPECT_GT(renderer->GetInfo().deviceEpoch, epoch);
    Submit(Scene());
    Complete(sequence);
}

TEST_P(RendererRuntimeTest, PersistentImageAndPoseBorrowersOutliveWriterUntilReaderCompletes)
{
    auto      probe = std::make_shared<PersistentLifetimeFeature>(*Instance::Get()->GetDevice());
    ScopeExit release{[&] { probe->ReleaseGpu(); }};
    ASSERT_TRUE(probe->HoldGpu(1));
    auto writer = Packet();
    writer->featureCommands.push_back(RegisterRenderFeature{{0, 1}, probe->GetName(), probe});
    writer->extensions.push_back({probe->GetName()});
    const auto writerSequence = sequence;
    Submit(std::move(writer));
    ASSERT_TRUE(Until([&] { return probe->submitted == writerSequence; }));
    ASSERT_TRUE(probe->image);
    EXPECT_TRUE(probe->image->HasBorrowers());
    EXPECT_FALSE(probe->retainedPose.expired());
    EXPECT_FALSE(Find<FrameCompleted>());
    EXPECT_EQ(probe->allocations, 1u);

    ASSERT_TRUE(probe->HoldGpu(2));
    probe->readOnly = true;
    auto reader     = Packet();
    reader->extensions.push_back({probe->GetName()});
    const auto readerSequence = sequence;
    Submit(std::move(reader));
    ASSERT_TRUE(Until([&] { return probe->submitted == readerSequence; }));
    probe->ReleaseGpu(1);
    Complete(writerSequence);
    EXPECT_TRUE(probe->image->HasBorrowers());
    EXPECT_FALSE(probe->retainedPose.expired());
    EXPECT_FALSE(std::any_of(events.begin(), events.end(), [&](const auto &event) {
        const auto *completed = std::get_if<FrameCompleted>(&event);
        return completed && completed->sequence == readerSequence;
    }));
    probe->ReleaseGpu(2);
    Complete(readerSequence);
    EXPECT_FALSE(probe->image->HasBorrowers());
    EXPECT_TRUE(probe->retainedPose.expired());

    ASSERT_TRUE(probe->HoldGpu(3));
    probe->readOnly = false;
    auto reuse      = Packet();
    reuse->extensions.push_back({probe->GetName()});
    Submit(std::move(reuse));
    ASSERT_TRUE(Until([&] { return probe->submitted == sequence; }));
    EXPECT_EQ(probe->allocations, 1u);
    renderer->RequestShutdown();
    EXPECT_FALSE(Until([&] { return Find<RendererStopped>() != nullptr; }, 50ms));
    EXPECT_EQ(probe->retired, 0u);
    EXPECT_TRUE(probe->image->HasBorrowers());
    EXPECT_FALSE(probe->retainedPose.expired());
    probe->ReleaseGpu(3);
    Complete(sequence);
    ASSERT_TRUE(Until([&] { return Find<RendererStopped>() != nullptr; }));
    EXPECT_EQ(probe->retired, 1u);
    EXPECT_FALSE(probe->borrowedAtRetirement);
    EXPECT_TRUE(probe->retainedPose.expired());
}

TEST_P(RendererRuntimeTest, TerminalCompletionFailureCancelsEncodingBeforeDiscardAndRetirement)
{
    auto initial = Scene();
    // Provide enough draws to exceed the small-frame inline fast-path threshold and exercise worker encoding.
    AddStaticBatches(*initial, 40);
    Submit(std::move(initial));
    Complete(sequence);
    events.clear();
    auto probe        = std::make_shared<PersistentLifetimeFeature>(*Instance::Get()->GetDevice());
    probe->retainPose = false;
    WorkerEncodingGate gate(*Instance::Get()->GetDevice(), *probe);
    CompletionFault    fault(*Instance::Get()->GetDevice());
    ScopeExit          release{[&] {
        probe->blockEncoding = false;
        probe->ReleaseGpu();
        renderer->RequestShutdown();
        EXPECT_TRUE(Until([&] { return Find<RendererStopped>() != nullptr; }));
    }};
    ASSERT_TRUE(probe->HoldGpu(1));
    auto accepted = Packet();
    accepted->featureCommands.push_back(RegisterRenderFeature{{0, 1}, probe->GetName(), probe});
    accepted->extensions.push_back({probe->GetName()});
    const auto acceptedSequence = sequence;
    Submit(std::move(accepted));
    ASSERT_TRUE(Until([&] { return probe->submitted == acceptedSequence; }));
    probe->entered       = false;
    probe->exited        = false;
    probe->blockEncoding = true;
    auto cancelled       = Packet();
    cancelled->extensions.push_back({probe->GetName()});
    const auto cancelledSequence = sequence;
    Submit(std::move(cancelled));
    ASSERT_TRUE(Until([&] { return probe->entered.load(); }));
    ASSERT_TRUE(probe->image);
    EXPECT_TRUE(probe->image->HasBorrowers());
    fault.armed = true;
    ASSERT_TRUE(Until([&] { return Find<RendererFailure>() != nullptr; }));
    EXPECT_EQ(Find<RendererFailure>()->packetSequence, acceptedSequence);
    EXPECT_EQ(Find<RendererFailure>()->error.code, RendererErrorCode::DEVICE_LOST);
    EXPECT_EQ(probe->submitted, acceptedSequence);
    EXPECT_EQ(probe->discardCount, 0u);
    EXPECT_EQ(probe->retired, 0u);
    EXPECT_TRUE(probe->image->HasBorrowers());
    EXPECT_FALSE(Find<RendererStopped>());
    probe->blockEncoding = false;
    ASSERT_TRUE(Until([&] { return probe->discarded == cancelledSequence; }));
    EXPECT_TRUE(probe->discardedAfterDrain);
    EXPECT_EQ(probe->discardCount, 1u);
    EXPECT_EQ(probe->submitted, acceptedSequence);
    EXPECT_FALSE(probe->image->HasBorrowers());
    EXPECT_EQ(probe->retired, 0u);
    probe->ReleaseGpu();
    ASSERT_TRUE(Until([&] { return Find<RendererStopped>() != nullptr; }));
    EXPECT_EQ(probe->retired, 1u);
    EXPECT_FALSE(probe->borrowedAtRetirement);
    EXPECT_FALSE(Find<FrameCompleted>());
    for (const auto target : {acceptedSequence, cancelledSequence})
        EXPECT_EQ(std::count_if(events.begin(), events.end(),
                                [&](const auto &event) {
                                    const auto *failure = std::get_if<RendererFailure>(&event);
                                    return failure && failure->packetSequence == target;
                                }),
                  1);
}

TEST_P(RendererRuntimeTest, B14OwnedAtlasRevisionsRoundedClippingAndRelease)
{
    editor::UiSnapshotProducer producer(renderer->GetInfo().deviceEpoch);
    ui::UIImageData            red{2, 2, std::vector<uint8_t>(16)};
    for (size_t i = 0; i < 16; i += 4) {
        red.pixels[i]     = 255;
        red.pixels[i + 3] = 255;
    }
    const auto texture = producer.RegisterTexture(red);
    ASSERT_GE(texture, 2u);
    auto packet = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {32, 32}}}});
    packet->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    ui::UIPaintContext paint;
    const auto         snapshot = [&](FramePacket &target) {
        paint.Begin({0, 0, 32, 32});
        paint.AddTexturedQuad({0, 0, 32, 32}, {0, 0, 1, 1}, texture, 0xFFFFFFFF);
        paint.PushClip({0, 0, 16, 32});
        paint.AddRoundedRect({4, 4, 28, 28}, 0xFF00FF00, 8);
        paint.PopClip();
        auto encoded = producer.Snapshot(Name("ui"), viewport, {32, 32}, paint.GetDrawData(), {});
        EXPECT_TRUE(std::holds_alternative<FrameExtensionPayload>(encoded));
        target.extensions.push_back(std::get<FrameExtensionPayload>(std::move(encoded)));
        target.readbacks.push_back(viewport);
        producer.Flush(target);
    };
    snapshot(*packet);
    Submit(std::move(packet));
    Complete(sequence);
    const auto *first = Pixels(sequence, viewport);
    ASSERT_TRUE(first);
    EXPECT_GT(first->bytes[(16 * 32 + 8) * 4 + 1], 240); // Inside the rounded shape.
    EXPECT_GT(first->bytes[(16 * 32 + 24) * 4], 240);    // Outside the clip.
    EXPECT_GT(first->bytes[(4 * 32 + 4) * 4], 240);      // Rounded corner preserves the image.
    auto blue = red;
    for (size_t i = 0; i < 16; i += 4) {
        blue.pixels[i]     = 0;
        blue.pixels[i + 2] = 255;
    }
    producer.UpdateTexture(texture, blue);
    packet = Packet();
    snapshot(*packet);
    ASSERT_EQ(packet->releasedResources.size(), 1u);
    Submit(std::move(packet));
    Complete(sequence);
    const auto *second = Pixels(sequence, viewport);
    ASSERT_TRUE(second);
    EXPECT_GT(second->bytes[(16 * 32 + 24) * 4 + 2], 240);
    EXPECT_LT(second->bytes[(16 * 32 + 24) * 4], 10);
    producer.ReleaseTexture(texture);
    packet = Packet();
    producer.Flush(*packet);
    ASSERT_EQ(packet->releasedResources.size(), 1u);
    Submit(std::move(packet));
    Complete(sequence);
    EXPECT_EQ(producer.CpuBytes(), 4u);
}

TEST_P(RendererRuntimeTest, DepthOnlySelectedSubresourceIsSampledAfterParallelDrawsAndLoad)
{
    auto packet = Packet({CreateViewport{viewport, {ViewportKind::OFFSCREEN, {8, 8}}}});
    packet->featureCommands.push_back(
        RegisterRenderFeature{{0, 1}, Name("depth.sample"), std::make_shared<DepthSamplingFeature>(renderer->GetInfo())});
    FrameExtensionPayload payload;
    payload.feature = Name("depth.sample");
    payload.outputs = {viewport};
    packet->extensions.push_back(std::move(payload));
    packet->readbacks.push_back(viewport);
    Submit(std::move(packet));
    Complete(sequence);
    const auto *pixels = Pixels(sequence, viewport);
    ASSERT_TRUE(pixels);
    EXPECT_NEAR(pixels->bytes[(4 * 8 + 2) * 4], 64, 1);
    EXPECT_EQ(pixels->bytes[(4 * 8 + 6) * 4], 255);
}

TEST_P(RendererRuntimeTest, OffCameraCasterAndLightShadowFlagsChangeReceiverPixels)
{
    struct CompilerScope {
        ShaderCompilerSlang compiler;
        IShaderCompiler    *previous = ShaderCompilerFactory::Get().GetCompiler();
        CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(&compiler);
        }
        ~CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } compiler;
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    ShaderRef reference;
    reference.relativePath = "aurora/materials/Lit.slang";
    const auto compiled    = CompileShaderTechnique(files, info.backend, {{reference.relativePath, "VSMain"}, {reference.relativePath, "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled))
        << (std::get_if<RendererError>(&compiled) ? std::get<RendererError>(compiled).message : "");
    auto mesh = Mesh(), material = Material();
    material.material                                   = TestSceneMaterial(std::get<RenderTechniqueData>(compiled), {1, 1, 1, 1});
    material.material->techniques.front().program.depth = {true, true, CompareOp::LESS_OR_EQUAL};
    auto shadowProgram =
        CompileShaderTechnique(files, info.backend, {{"aurora/materials/Shadow.slang", "VSMain"}, {"aurora/materials/Shadow.slang", "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(shadowProgram));
    auto shadowCode  = std::get<RenderTechniqueData>(std::move(shadowProgram));
    shadowCode.depth = {true, true, CompareOp::LESS_OR_EQUAL};
    {
        RenderMaterialTechnique technique;
        technique.tag     = Name("shadow");
        technique.program = std::move(shadowCode);
        material.material->techniques.push_back(std::move(technique));
    }
    TestEntity receiver;
    receiver.mesh          = {mesh.resource, 1};
    receiver.material      = {material.resource, 1};
    receiver.world.v[14]   = .8f;
    receiver.receiveShadow = true;
    auto caster            = receiver;
    caster.world.v[0] = caster.world.v[5] = .35f;
    caster.world.v[12]                    = 1.6f;
    caster.world.v[14]                    = .2f;
    caster.castShadow                     = true;
    RenderLightDesc light;
    light.kind       = RenderLightKind::DIRECTIONAL;
    light.direction  = {-0.936329f, 0, 0.351123f};
    light.intensity  = 2;
    light.castShadow = true;
    auto  initial    = Scene();
    auto &camera     = std::get<CreateView>(initial->commands[2]).desc;
    camera.cameraPosition = {0, 0, -1};
    initial->commands.emplace_back(receiver.Create({scene, {0, 1}}));
    initial->commands.emplace_back(caster.Create({scene, {1, 1}}));
    initial->commands.emplace_back(CreateRenderEntity{{scene, {2, 1}}, RenderIdentityMatrix(), {}, std::nullopt, nullptr, light});
    initial->commands.emplace_back(ResourceCpuReady{std::move(mesh)});
    initial->commands.emplace_back(ResourceCpuReady{std::move(material)});
    Submit(std::move(initial));
    Complete(sequence);
    const auto sample = [&](std::vector<RenderCommand> commands) {
        auto packet = Packet(std::move(commands));
        packet->readbacks.push_back(viewport);
        Submit(std::move(packet));
        Complete(sequence);
        const auto *pixels = Pixels(sequence, viewport);
        EXPECT_NE(pixels, nullptr);
        return pixels ? pixels->bytes[(4 * 8 + 4) * 4] : uint8_t{0};
    };
    const auto shadowed = sample({});
    EXPECT_NEAR(shadowed, 8, 2);
    light.castShadow = false;
    const auto lit   = sample({SetRenderLight{{scene, {2, 1}}, light, 1}});
    EXPECT_GT(lit, 150);
    light.intensity = 0;
    const auto dark = sample({SetRenderLight{{scene, {2, 1}}, light, 2}});
    EXPECT_NEAR(dark, 8, 2);
    light.intensity        = 2;
    light.castShadow       = true;
    receiver.receiveShadow = false;
    EXPECT_NEAR(sample({SetRenderLight{{scene, {2, 1}}, light, 3}, SetRenderMesh{{scene, {0, 1}}, receiver.MeshDesc(), 1}}), lit, 2);
    receiver.receiveShadow = true;
    EXPECT_NEAR(sample({SetRenderMesh{{scene, {0, 1}}, receiver.MeshDesc(), 2}, DestroyRenderEntity{{scene, {1, 1}}}}), lit, 2);
    EXPECT_TRUE(Until([&] { return Find<EntityDestroyed>() != nullptr; }));
    // A sloped receiver must remain lit when it also writes the shadow map.
    uint64_t shadowRevision = 4;
    for (const float slope : {2.5f, 8.f}) {
        light.direction = {-slope, .3f, 1};
        for (const float offset : {.013f, .027f, .041f}) {
            receiver.world.v[12]  = offset;
            receiver.castShadow   = false;
            const auto unshadowed = sample({SetRenderLight{{scene, {2, 1}}, light, ++shadowRevision},
                                            SetRenderTransform{{scene, {0, 1}}, receiver.world, ++shadowRevision},
                                            SetRenderMesh{{scene, {0, 1}}, receiver.MeshDesc(), ++shadowRevision}});
            receiver.castShadow   = true;
            EXPECT_NEAR(sample({SetRenderMesh{{scene, {0, 1}}, receiver.MeshDesc(), ++shadowRevision}}), unshadowed, 2)
                << "slope=" << slope << " offset=" << offset;
        }
    }
    receiver.castShadow  = false;
    receiver.world.v[12] = 0;
    light.direction      = {-0.936329f, 0, 0.351123f};
    sample({SetRenderLight{{scene, {2, 1}}, light, ++shadowRevision},
            SetRenderTransform{{scene, {0, 1}}, receiver.world, ++shadowRevision},
            SetRenderMesh{{scene, {0, 1}}, receiver.MeshDesc(), ++shadowRevision}});
    ASSERT_TRUE(files.AddVirtualFile("custom/Shadow.slang", R"(
        #include <aurora/pipeline/GlobalBlock.slangh>
        #include <aurora/pipeline/ShadowPass.slangh>
        #include <aurora/pipeline/SceneBatch.slangh>
        float4 ProjectCaster(float3 p : POSITION) : SV_Position { return mul(gShadowPass.lightViewProjection, mul(gSceneBatch.world, float4(p, 1))); }
        void DiscardCaster() { if (gGlobal.frameTime.y >= 0) discard; }
    )"));
    ASSERT_TRUE(files.AddVirtualFile("custom/Shadow.slang.json", R"({"entries":["ProjectCaster","DiscardCaster"],"variants":[]})"));
    const auto custom =
        CompileShaderTechnique(files, info.backend, {{"custom/Shadow.slang", "ProjectCaster"}, {"custom/Shadow.slang", "DiscardCaster"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(custom));
    auto transparent     = Material();
    transparent.resource = Key(1490);
    transparent.material = TestSceneMaterial(std::get<RenderTechniqueData>(compiled), {1, 1, 1, 1});
    auto alphaShadow     = std::get<RenderTechniqueData>(custom);
    alphaShadow.depth    = {true, true, CompareOp::LESS_OR_EQUAL};
    {
        RenderMaterialTechnique technique;
        technique.tag     = Name("shadow");
        technique.program = std::move(alphaShadow);
        transparent.material->techniques.push_back(std::move(technique));
    }
    caster.material = {transparent.resource, 1};
    EXPECT_NEAR(sample({ResourceCpuReady{std::move(transparent)}, caster.Create({scene, {3, 1}})}), lit, 2);
    Stop();
}

TEST_P(RendererRuntimeTest, ScenePositiveYStaysAboveCenterWithAndWithoutHdr)
{
    struct CompilerScope {
        ShaderCompilerSlang compiler;
        IShaderCompiler    *previous = ShaderCompilerFactory::Get().GetCompiler();
        CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(&compiler);
        }
        ~CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } compiler;
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    const auto compiled =
        CompileShaderTechnique(files, info.backend, {{"aurora/materials/Unlit.slang", "VSMain"}, {"aurora/materials/Unlit.slang", "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled));
    auto material            = Material();
    material.material        = TestSceneMaterial(std::get<RenderTechniqueData>(compiled), {1, 0, 0, 1});
    auto       initial = Scene();
    TestEntity entity;
    entity.mesh       = {Key(1201), 1};
    entity.material   = {material.resource, 1};
    entity.world.v[0] = entity.world.v[5] = .25f;
    entity.world.v[13]                    = .5f;
    initial->commands.emplace_back(entity.Create({scene, {0, 1}}));
    initial->commands.emplace_back(ResourceCpuReady{Mesh()});
    initial->commands.emplace_back(ResourceCpuReady{std::move(material)});
    Submit(std::move(initial));
    Complete(sequence);
    for (uint32_t hdr : {0u, 1u}) {
        auto packet = Packet();
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {hdr, 0}));
        packet->readbacks.push_back(viewport);
        Submit(std::move(packet));
        Complete(sequence);
        ASSERT_TRUE(Until([&] { return Pixels(sequence, viewport) != nullptr; }));
        Pixel(sequence, viewport, 4, 1, {hdr ? 188 : 255, 0, 0});
        Pixel(sequence, viewport, 4, 6, {0, 0, 0});
    }
    Stop();
}

TEST_P(RendererRuntimeTest, HdrExposureAndResizeKeepQueuedSceneValuesIndependent)
{
    struct CompilerScope {
        ShaderCompilerSlang compiler;
        IShaderCompiler    *previous = ShaderCompilerFactory::Get().GetCompiler();
        CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(&compiler);
        }
        ~CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } compiler;
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    const auto compiled =
        CompileShaderTechnique(files, info.backend, {{"aurora/materials/Unlit.slang", "VSMain"}, {"aurora/materials/Unlit.slang", "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled));
    auto material            = Material();
    material.material        = TestSceneMaterial(std::get<RenderTechniqueData>(compiled), {4, 1, .25f, 1});
    auto       initial = Scene();
    TestEntity entity;
    entity.mesh     = {Key(1201), 1};
    entity.material = {material.resource, 1};
    initial->commands.emplace_back(entity.Create({scene, {0, 1}}));
    initial->commands.emplace_back(ResourceCpuReady{Mesh()});
    initial->commands.emplace_back(ResourceCpuReady{std::move(material)});
    Submit(std::move(initial));
    Complete(sequence);
    auto first = Packet();
    first->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {1, 0}));
    first->readbacks.push_back(viewport);
    const auto baseline = first->sequence;
    Submit(std::move(first));
    auto next = Packet({ResizeViewport{viewport, {12, 6}, 1}});
    next->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, {1, -2}));
    next->readbacks.push_back(viewport);
    Submit(std::move(next));
    Complete(sequence);
    ASSERT_TRUE(Until([&] { return Pixels(baseline, viewport) && Pixels(sequence, viewport); }));
    const auto *before = Pixels(baseline, viewport);
    const auto *after  = Pixels(sequence, viewport);
    ASSERT_EQ(before->bytes.size(), 8u * 8u * 4u);
    ASSERT_EQ(after->bytes.size(), 12u * 6u * 4u);
    const auto *a = before->bytes.data() + (4 * 8 + 4) * 4;
    const auto *b = after->bytes.data() + (3 * 12 + 6) * 4;
    EXPECT_NEAR(a[0], 231, 2);
    EXPECT_NEAR(a[1], 188, 2);
    EXPECT_NEAR(a[2], 124, 2);
    EXPECT_NEAR(b[0], 188, 2);
    EXPECT_NEAR(b[1], 124, 2);
    EXPECT_NEAR(b[2], 69, 2);
    Stop();
}

TEST_P(RendererRuntimeTest, TsaaAcceptedHistoryCutResizeAndMissingMotion)
{
    Stop();
    events.clear();
    info.inflightFrames    = 8;
    info.gpuProfiling      = true;
    info.maxPendingPackets = 16;
    Create();
    ASSERT_EQ(renderer->GetInfo().inflightFrames, 8u);
    struct CompilerScope {
        ShaderCompilerSlang compiler;
        IShaderCompiler    *previous = ShaderCompilerFactory::Get().GetCompiler();
        CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(&compiler);
        }
        ~CompilerScope()
        {
            ShaderCompilerFactory::Get().Register(previous);
        }
    } compiler;
    ShaderFileSystem files;
    ASSERT_TRUE(LoadTestShaderSources(files));
    auto opaque =
        CompileShaderTechnique(files, info.backend, {{"aurora/materials/Unlit.slang", "VSMain"}, {"aurora/materials/Unlit.slang", "FSMain"}});
    auto motion =
        CompileShaderTechnique(files, info.backend, {{"aurora/materials/Motion.slang", "VSMain"}, {"aurora/materials/Motion.slang", "FSMain"}});
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(opaque));
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(motion));
    auto opaqueProgram                       = std::get<RenderTechniqueData>(opaque);
    opaqueProgram.depth                      = {true, true, CompareOp::LESS_OR_EQUAL};
    auto material                            = Material();
    material.material                        = TestSceneMaterial(opaqueProgram, {1, 1, 1, 1});
    auto motionTechnique                     = material.material->techniques.front();
    motionTechnique.tag                      = Name("motion");
    motionTechnique.program                  = std::get<RenderTechniqueData>(motion);
    motionTechnique.program.parameterAliases = material.material->techniques.front().program.parameterAliases;
    motionTechnique.program.depth            = {true, false, CompareOp::EQUAL};
    material.material->techniques.push_back(std::move(motionTechnique));
    auto initial   = Scene();
    auto lifecycle = std::make_shared<LifecycleFaultFeature>();
    initial->featureCommands.push_back(RegisterRenderFeature{{62, 1}, lifecycle->GetName(), lifecycle});
    TestEntity object;
    object.mesh        = {Key(1201), 1};
    object.material    = {material.resource, 1};
    object.world.v[14] = .5f;
    initial->commands.emplace_back(object.Create({scene, {0, 1}}));
    initial->commands.emplace_back(ResourceCpuReady{Mesh()});
    initial->commands.emplace_back(ResourceCpuReady{material});
    Submit(std::move(initial));
    Complete(sequence, 60s);
    SceneViewSettings settings;
    settings.hdr             = 1;
    settings.tsaa.mode       = SceneTsaaMode::TSAA;
    settings.tsaa.debug      = SceneTsaaDebug::HISTORY_WEIGHT;
    settings.tsaa.statistics = true;
    const auto sample        = [&](std::vector<RenderCommand> commands = {}) {
        auto frame = Packet(std::move(commands));
        frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        frame->readbacks.push_back(viewport);
        Submit(std::move(frame));
        Complete(sequence, 60s);
        if (Find<RendererFailure>() || !Until([&] { return Pixels(sequence, viewport) != nullptr; })) {
            ADD_FAILURE() << "Missing TSAA readback";
            return -1;
        }
        const auto *read = Pixels(sequence, viewport);
        return int(read->bytes[(read->extent.height / 2 * read->extent.width + read->extent.width / 2) * 4]);
    };
    ASSERT_EQ(sample(), 0);
    ASSERT_GT(sample(), 120);
    ASSERT_GT(sample(), 120);
    events.clear();
    auto disabled      = settings;
    disabled.tsaa.mode = SceneTsaaMode::NONE;
    auto failed        = Packet();
    failed->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, disabled));
    const auto expectFailure = [&] {
        ASSERT_TRUE(Until([&] { return Find<RendererFailure>() != nullptr; }, 60s));
        EXPECT_FALSE(Pixels(sequence, viewport));
        EXPECT_FALSE(std::ranges::any_of(events, [&](const auto &event) {
            const auto *completed = std::get_if<FrameCompleted>(&event);
            return completed && completed->sequence == sequence;
        }));
        EXPECT_EQ(renderer->GetState(), RendererState::RUNNING);
        EXPECT_EQ(lifecycle->discarded, sequence);
        EXPECT_NE(lifecycle->submitted, sequence);
    };
    if (info.backend == API::VULKAN) {
        SubmitFault fault(*static_cast<VulkanDevice *>(Instance::Get()->GetDevice()));
        Submit(std::move(failed));
        expectFailure();
        EXPECT_TRUE(fault.triggered);
    } else {
        EncodeFault fault(*Instance::Get()->GetDevice());
        Submit(std::move(failed));
        expectFailure();
        EXPECT_TRUE(fault.triggered);
    }
    events.clear();
    ASSERT_GT(sample(), 120);
    for (const auto fault : {LifecycleFault::BUILD, LifecycleFault::COMPILE, LifecycleFault::ENCODE}) {
        events.clear();
        lifecycle->fault = fault;
        auto rejected    = Packet();
        rejected->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, disabled));
        rejected->extensions.push_back({lifecycle->GetName()});
        Submit(std::move(rejected));
        expectFailure();
        if (fault == LifecycleFault::COMPILE)
            EXPECT_NE(Find<RendererFailure>()->error.message.find("frame=" + std::to_string(uint32_t(FrameErrorCode::COMPILE_FAILED))),
                      std::string::npos);
        lifecycle->fault = LifecycleFault::NONE;
        events.clear();
        ASSERT_GT(sample(), 120);
    }
    settings.exposure = 1;
    ASSERT_GT(sample(), 120);
    settings.exposure = 0;
    for (uint32_t queued = 0; queued < 16; ++queued) {
        auto frame = Packet();
        frame->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        frame->readbacks.push_back(viewport);
        Submit(std::move(frame));
    }
    Complete(sequence, 60s);
    ASSERT_FALSE(Find<RendererFailure>());
    ASSERT_GT(sample(), 120);
    ViewDesc camera;
    camera.scene         = scene;
    camera.output        = viewport;
    camera.temporalReset = 1;
    ASSERT_EQ(sample({UpdateView{view, camera, 1}}), 0);
    ASSERT_GT(sample(), 120);
    ASSERT_EQ(sample({ResizeViewport{viewport, {12, 10}, 1}}), 0);
    ASSERT_GT(sample(), 120);
    const ViewportId otherOutput{1, 1};
    const ViewId     otherView{1, 1};
    auto             otherCamera = camera;
    otherCamera.output           = otherOutput;
    auto twoViews                = Packet({CreateViewport{otherOutput, {ViewportKind::OFFSCREEN, {12, 10}}}, CreateView{otherView, otherCamera}});
    twoViews->extensions = {SceneViewInput(Name("aurora.scene"), viewport, settings), SceneViewInput(Name("aurora.scene"), otherOutput, settings)};
    twoViews->readbacks  = {viewport, otherOutput};
    Submit(std::move(twoViews));
    Complete(sequence, 60s);
    ASSERT_TRUE(Pixels(sequence, otherOutput));
    Pixel(sequence, otherOutput, 4, 4, {0, 0, 0});
    const auto pair = [&](SceneTsaaDebug debugMode, SceneTsaaMode mode, bool readback) {
        auto first          = settings;
        first.tsaa.mode     = mode;
        first.tsaa.debug    = debugMode;
        auto second         = first;
        second.tsaa.sharpen = 1;
        auto frame          = Packet();
        frame->extensions   = {SceneViewInput(Name("aurora.scene"), viewport, first), SceneViewInput(Name("aurora.scene"), otherOutput, second)};
        if (readback)
            frame->readbacks = {viewport, otherOutput};
        Submit(std::move(frame));
        Complete(sequence, 60s);
    };
    pair(SceneTsaaDebug::COMPOSITE, SceneTsaaMode::NONE, false);
    for (uint32_t frame = 0; frame < 16; ++frame)
        pair(SceneTsaaDebug::COMPOSITE, SceneTsaaMode::TSAA, frame == 15);
    ASSERT_TRUE(Pixels(sequence, viewport));
    ASSERT_TRUE(Pixels(sequence, otherOutput));
    EXPECT_NE(Pixels(sequence, viewport)->bytes, Pixels(sequence, otherOutput)->bytes);
    pair(SceneTsaaDebug::HISTORY_WEIGHT, SceneTsaaMode::TSAA, true);
    ASSERT_TRUE(Pixels(sequence, viewport));
    ASSERT_TRUE(Pixels(sequence, otherOutput));
    EXPECT_EQ(Pixels(sequence, viewport)->bytes, Pixels(sequence, otherOutput)->bytes);

    ASSERT_GT(sample(), 120);
    auto remove = Packet({DestroyView{otherView}, DestroyViewport{otherOutput}});
    remove->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(remove));
    Complete(sequence, 60s);
    ASSERT_GT(sample(), 120);
    settings.tsaa.debug  = SceneTsaaDebug::MOTION;
    const int stationary = sample();
    for (uint32_t phase = 0; phase < 8; ++phase)
        EXPECT_NEAR(sample(), stationary, 1);
    object.world.v[12] = .125f;
    EXPECT_LT(sample({SetRenderTransform{{scene, {0, 1}}, object.world, 1}}), stationary - 20);
    EXPECT_NEAR(sample(), stationary, 1);
    object.world.v[12] = 0;
    EXPECT_GT(sample({SetRenderTransform{{scene, {0, 1}}, object.world, 2}}), stationary + 10);
    object.world.v[13] = .125f;
    sample({SetRenderTransform{{scene, {0, 1}}, object.world, 3}});
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_GT(Pixels(sequence, viewport)->bytes[(5 * 12 + 6) * 4 + 1], stationary + 10);
    object.world.v[13] = 0;
    sample({SetRenderTransform{{scene, {0, 1}}, object.world, 4}});
    ASSERT_TRUE(Pixels(sequence, viewport));
    EXPECT_LT(Pixels(sequence, viewport)->bytes[(5 * 12 + 6) * 4 + 1], stationary - 20);
    settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_GT(sample(), 120);
    camera.view.v[12] = .125f;
    ASSERT_GT(sample({UpdateView{view, camera, 2}}), 120);
    camera.view.v[12]       = 0;
    camera.depthMode        = RenderDepthMode::REVERSE;
    camera.projection.v[10] = -1;
    camera.projection.v[14] = 1;
    ASSERT_EQ(sample({UpdateView{view, camera, 3}}), 0);
    ASSERT_GT(sample(), 120);
    settings.tsaa.debug = SceneTsaaDebug::MOTION;
    for (uint32_t phase = 0; phase < 8; ++phase)
        EXPECT_NEAR(sample(), stationary, 1);
    settings.tsaa.debug     = SceneTsaaDebug::HISTORY_WEIGHT;
    camera.depthMode        = RenderDepthMode::FORWARD;
    camera.projection       = RenderIdentityMatrix();
    camera.projection.v[10] = 1.f / .9f;
    camera.projection.v[14] = -.1f / .9f;
    camera.projection.v[11] = 1;
    camera.projection.v[15] = 0;
    ASSERT_EQ(sample({UpdateView{view, camera, 4}}), 0);
    ASSERT_GT(sample(), 120);
    settings.tsaa.debug = SceneTsaaDebug::COMPOSITE;
    EXPECT_GT(sample(), 150) << "forward perspective color";
    settings.tsaa.debug     = SceneTsaaDebug::HISTORY_WEIGHT;
    camera.depthMode        = RenderDepthMode::REVERSE;
    camera.projection.v[10] = -.1f / .9f;
    camera.projection.v[14] = .1f / .9f;
    ASSERT_EQ(sample({UpdateView{view, camera, 5}}), 0);
    ASSERT_GT(sample(), 120);
    settings.tsaa.debug = SceneTsaaDebug::RESET;
    EXPECT_EQ(sample(), 0);
    camera.temporalReset++;
    sample({UpdateView{view, camera, 6}});
    const auto &resetBytes = Pixels(sequence, viewport)->bytes;
    EXPECT_EQ(resetBytes[(5 * 12 + 6) * 4], 0);
    EXPECT_GT(resetBytes[(5 * 12 + 6) * 4 + 1], 150);
    EXPECT_EQ(resetBytes[(5 * 12 + 6) * 4 + 2], 0);
    EXPECT_EQ(sample(), 0);
    settings.tsaa.debug = SceneTsaaDebug::JITTER_PHASE;
    camera.temporalReset++;
    EXPECT_EQ(sample({UpdateView{view, camera, 7}}), 0);
    const int phaseOne = sample();
    EXPECT_GT(phaseOne, 0);
    auto minimized = Packet({ResizeViewport{viewport, {0, 0}, 2}});
    minimized->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(minimized));
    Complete(sequence, 60s);
    EXPECT_FALSE(Pixels(sequence, viewport));
    events.clear();
    auto duplicate = Packet({ResizeViewport{viewport, {12, 10}, 3}});
    duplicate->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    duplicate->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    Submit(std::move(duplicate));
    expectFailure();
    EXPECT_NE(Find<RendererFailure>()->error.message.find("Duplicate scene view settings"), std::string::npos);
    events.clear();
    for (const auto fault : {LifecycleFault::BUILD, LifecycleFault::COMPILE, LifecycleFault::ENCODE}) {
        lifecycle->fault = fault;
        auto rejected    = Packet();
        rejected->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        rejected->extensions.push_back({lifecycle->GetName()});
        Submit(std::move(rejected));
        expectFailure();
        lifecycle->fault = LifecycleFault::NONE;
        events.clear();
    }
    events.clear();
    auto failedPhase = Packet();
    failedPhase->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    if (info.backend == API::VULKAN) {
        SubmitFault fault(*static_cast<VulkanDevice *>(Instance::Get()->GetDevice()));
        Submit(std::move(failedPhase));
        expectFailure();
        EXPECT_TRUE(fault.triggered);
    } else {
        EncodeFault fault(*Instance::Get()->GetDevice());
        Submit(std::move(failedPhase));
        expectFailure();
        EXPECT_TRUE(fault.triggered);
    }
    events.clear();
    for (uint32_t phase = 2; phase < 8; ++phase)
        EXPECT_GT(sample(), phaseOne);
    EXPECT_EQ(sample(), 0);
    settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    settings.tsaa.debug = SceneTsaaDebug::COMPOSITE;
    EXPECT_GT(sample(), 150);
    settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    for (uint64_t reset = 1; reset <= 8; ++reset) {
        SCOPED_TRACE(reset);
        object.visibility.temporalReset = reset;
        EXPECT_EQ(sample({SetRenderVisibility{{scene, {0, 1}}, object.visibility, reset + 4}}), 0);
        EXPECT_GT(sample(), 120);
        EXPECT_GT(sample(), 120);
    }
    auto missing     = material;
    missing.resource = Key(1202, 2);
    missing.material->techniques.resize(1);
    object.material = {missing.resource, 2};
    ASSERT_EQ(sample({ResourceCpuReady{missing}, SetRenderMesh{{scene, {0, 1}}, object.MeshDesc(), 13}}), 0);
    ASSERT_EQ(sample(), 0);
    settings.tsaa.mode  = SceneTsaaMode::NONE;
    settings.tsaa.debug = SceneTsaaDebug::COMPOSITE;
    ASSERT_GT(sample(), 150);
    const auto completed = std::ranges::find_if(events, [&](const auto &event) {
        const auto *frame = std::get_if<FrameCompleted>(&event);
        return frame && frame->sequence == sequence;
    });
    ASSERT_NE(completed, events.end());
    const auto *profile = std::get_if<FrameGpuProfile>(&std::get<FrameCompleted>(*completed).gpuProfile);
    ASSERT_TRUE(profile);
    for (const auto &interval : profile->intervals)
        EXPECT_FALSE(interval.label.starts_with("scene.tsaa."));
    events.clear();
    settings.tsaa.mode = SceneTsaaMode::TSAA;
    auto uncertain     = Packet();
    uncertain->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
    const auto discardedBefore = lifecycle->discardCount.load();
    {
        IndeterminateFault fault(*Instance::Get()->GetDevice());
        Submit(std::move(uncertain));
        ASSERT_TRUE(Until([&] { return Find<RendererStopped>() != nullptr; }, 60s));
        EXPECT_TRUE(fault.triggered);
        EXPECT_EQ(lifecycle->discarded, sequence);
        EXPECT_EQ(lifecycle->discardCount, discardedBefore + 1);
        EXPECT_NE(lifecycle->submitted, sequence);
        EXPECT_EQ(lifecycle->retired, 1u);
        EXPECT_FALSE(Find<FrameCompleted>());
        EXPECT_FALSE(Find<ViewportReadback>());
    }
    Stop();
}

TEST_P(RendererRuntimeTest, TsaaOccludedOutlineAndUiRemainOutsideAcceptedHistory)
{
    ShaderCompilerSlang compiler;
    auto               *previousCompiler = ShaderCompilerFactory::Get().GetCompiler();
    ShaderCompilerFactory::Get().Register(&compiler);
    ScopeExit        restoreCompiler{[&] { ShaderCompilerFactory::Get().Register(previousCompiler); }};
    auto             mesh     = Mesh();
    auto             material = TsaaMotionMaterial(renderer->GetInfo(), *mesh.mesh, false, {.1f, .1f, .1f, 1});
    TestEntity selected;
    selected.mesh       = {mesh.resource, 1};
    selected.material   = {material.resource, 1};
    selected.world.v[0] = selected.world.v[5] = .625f;
    selected.world.v[14]                      = .6f;
    auto blocker                              = selected;
    blocker.world.v[12]                       = -.5f;
    blocker.world.v[14]                       = .3f;
    const ViewportId reference{1, 1}, ui{2, 1};
    ViewDesc         camera;
    camera.scene  = scene;
    camera.output = reference;
    auto initial  = Scene();
    initial->commands.push_back(ResizeViewport{viewport, {64, 48}, 1});
    initial->commands.push_back(CreateViewport{reference, {ViewportKind::OFFSCREEN, {64, 48}}});
    initial->commands.push_back(CreateViewport{ui, {ViewportKind::OFFSCREEN, {16, 8}}});
    initial->commands.push_back(CreateView{{1, 1}, camera});
    initial->commands.push_back(selected.Create({scene, {0, 1}}));
    initial->commands.push_back(blocker.Create({scene, {1, 1}}));
    initial->commands.push_back(ResourceCpuReady{mesh});
    initial->commands.push_back(ResourceCpuReady{material});
    initial->featureCommands.push_back(RegisterRenderFeature{{0, 1}, Name("ui"), Ui()});
    Submit(std::move(initial));
    Complete(sequence, 60s);
    SceneViewSettings settings;
    settings.hdr       = 1;
    settings.tsaa.mode = SceneTsaaMode::TSAA;
    const RenderEntityRef entity{scene, {0, 1}};
    const auto            render = [&](bool highlight, float uiAlpha) {
        auto packet = Packet();
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), viewport, settings));
        packet->extensions.push_back(SceneViewInput(Name("aurora.scene"), reference, settings));
        if (highlight)
            packet->extensions.push_back(SceneHighlightInput(Name("aurora.scene"), viewport, std::span{&entity, 1}));
        packet->extensions.push_back(UiSnapshot(ui, {viewport, 1}, uiAlpha));
        packet->readbacks = {viewport, reference, ui};
        Submit(std::move(packet));
        Complete(sequence, 60s);
        return Until([&] { return Pixels(sequence, viewport) && Pixels(sequence, reference) && Pixels(sequence, ui); });
    };
    for (uint32_t frame = 0; frame < 4; ++frame)
        ASSERT_TRUE(render(false, 1));
    ASSERT_EQ(Pixels(sequence, viewport)->bytes, Pixels(sequence, reference)->bytes);
    std::vector<uint8_t> firstUi;
    for (uint32_t phase = 0; phase < 8; ++phase) {
        ASSERT_TRUE(render(true, phase % 2 ? .25f : .75f));
        const auto &display = Pixels(sequence, viewport)->bytes;
        const auto &clean   = Pixels(sequence, reference)->bytes;
        uint32_t    visible = 0, occluded = 0, interiorChanges = 0;
        for (uint32_t y = 0; y < 48; ++y)
            for (uint32_t x = 0; x < 64; ++x) {
                const auto at         = (y * 64 + x) * 4;
                const int  difference = int(display[at]) - int(clean[at]);
                visible += x > 34 && difference > 100;
                occluded += x < 30 && difference > 20 && difference < 100;
                interiorChanges += x > 36 && x < 44 && y > 18 && y < 30 && difference != 0;
            }
        EXPECT_GT(visible, 40u);
        EXPECT_GT(occluded, 20u);
        EXPECT_EQ(interiorChanges, 0u);
        if (!phase)
            firstUi = Pixels(sequence, ui)->bytes;
        if (phase == 1)
            EXPECT_NE(firstUi, Pixels(sequence, ui)->bytes);
    }
    ASSERT_TRUE(render(false, 1));
    EXPECT_EQ(Pixels(sequence, viewport)->bytes, Pixels(sequence, reference)->bytes);
    settings.tsaa.debug = SceneTsaaDebug::HISTORY_WEIGHT;
    ASSERT_TRUE(render(false, .5f));
    EXPECT_EQ(Pixels(sequence, viewport)->bytes, Pixels(sequence, reference)->bytes);
    EXPECT_GT(Pixels(sequence, viewport)->bytes[(24 * 64 + 40) * 4], 120);
    Stop();
}

TEST_P(RendererRuntimeTest, MultiWorkerTelemetryAdaptivePrepareAndDynamicToggles)
{
    const auto rendererInfo = renderer->GetInfo();
    EXPECT_EQ(rendererInfo.prepareWorkers, 3u);
    EXPECT_EQ(rendererInfo.encodeWorkers, 3u);
    EXPECT_EQ(rendererInfo.transientAliasingMode, TransientAliasingMode::HEAP);
    EXPECT_FALSE(renderer->IsGpuProfilingEnabled());

    // Submit scene + 200 light entities so adaptive rowsPerChunk (clamp(200/6, 64, 512) = 64) splits PrepareLights into > 1 parallel chunks!
    auto setup = Scene();
    for (uint32_t i = 0; i < 200; ++i) {
        RenderEntityId eid{i + 1, 1};
        setup->commands.push_back(CreateRenderEntity{{scene, eid}, RenderIdentityMatrix(), {}, std::nullopt, nullptr, RenderLightDesc{}});
    }
    const uint64_t seq1 = setup->sequence;
    Submit(std::move(setup));
    ASSERT_TRUE(Until([&] {
        return std::ranges::any_of(events, [&](const auto &e) {
            const auto *c = std::get_if<FrameCompleted>(&e);
            return c && c->sequence == seq1;
        });
    }));

    const auto findCompleted = [&](uint64_t targetSeq) -> const FrameCompleted * {
        for (const auto &e : events) {
            if (const auto *c = std::get_if<FrameCompleted>(&e); c && c->sequence == targetSeq)
                return c;
        }
        return nullptr;
    };

    const auto *c1 = findCompleted(seq1);
    ASSERT_NE(c1, nullptr);
    EXPECT_NE(c1->submissionSerial, 0u);
    EXPECT_TRUE(std::holds_alternative<std::monostate>(c1->gpuProfile));
    EXPECT_EQ(c1->telemetry.prepareWorkers, 3u);
    EXPECT_EQ(c1->telemetry.encodeWorkers, 3u);
    EXPECT_GT(c1->telemetry.prepareChunks, 1u);
    EXPECT_FALSE(c1->telemetry.prepareSerialFallback);
    EXPECT_EQ(c1->telemetry.aliasingMode, TransientAliasingMode::HEAP);
    EXPECT_GT(c1->telemetry.livePasses, 0u);
    EXPECT_GE(c1->telemetry.totalCpuMs, 0.0);

    // Dynamically enable GPU profiling and switch transient aliasing to OBJECT without restarting the renderer.
    ASSERT_TRUE(renderer->SetGpuProfilingEnabled(true));
    EXPECT_TRUE(renderer->IsGpuProfilingEnabled());
    ASSERT_TRUE(renderer->SetTransientAliasingMode(TransientAliasingMode::OBJECT));
    EXPECT_EQ(renderer->GetTransientAliasingMode(), TransientAliasingMode::OBJECT);
    EXPECT_FALSE(renderer->SetTransientAliasingMode(TransientAliasingMode::END));

    auto           frame2 = Packet();
    const uint64_t seq2   = frame2->sequence;
    Submit(std::move(frame2));
    ASSERT_TRUE(Until([&] { return findCompleted(seq2) != nullptr; }));

    const auto *c2 = findCompleted(seq2);
    ASSERT_NE(c2, nullptr);
    EXPECT_EQ(c2->telemetry.aliasingMode, TransientAliasingMode::OBJECT);
    EXPECT_EQ(renderer->GetInfo().transientAliasingMode, TransientAliasingMode::OBJECT);
    const auto *profile2 = std::get_if<FrameGpuProfile>(&c2->gpuProfile);
    ASSERT_NE(profile2, nullptr);
    EXPECT_TRUE(std::isfinite(profile2->totalMilliseconds));
    EXPECT_GE(profile2->totalMilliseconds, 0.0);
    EXPECT_FALSE(profile2->intervals.empty());

    // Dynamically disable GPU profiling and switch back to HEAP mode.
    ASSERT_TRUE(renderer->SetGpuProfilingEnabled(false));
    ASSERT_TRUE(renderer->SetTransientAliasingMode(TransientAliasingMode::HEAP));
    auto           frame3 = Packet();
    const uint64_t seq3   = frame3->sequence;
    Submit(std::move(frame3));
    ASSERT_TRUE(Until([&] { return findCompleted(seq3) != nullptr; }));

    const auto *c3 = findCompleted(seq3);
    ASSERT_NE(c3, nullptr);
    EXPECT_TRUE(std::holds_alternative<std::monostate>(c3->gpuProfile));
    EXPECT_EQ(c3->telemetry.aliasingMode, TransientAliasingMode::HEAP);
    EXPECT_EQ(renderer->GetInfo().transientAliasingMode, TransientAliasingMode::HEAP);
    Stop();
}

INSTANTIATE_TEST_SUITE_P(Windows, RendererRuntimeTest, testing::Values(0u, 1u, 2u));
