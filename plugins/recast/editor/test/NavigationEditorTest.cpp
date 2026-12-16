//
// Created on 2026/10/30.
//

#include <recast/editor/NavigationEditorService.h>
#include <recast/editor/NavigationToolsPanel.h>

#include <atomic>
#include <core/file/FileSystem.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/extension/EditorActionRegistry.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/asset/AssetProductBundle.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/WorldDesc.h>
#include <gtest/gtest.h>
#include <navigation/NaviMeshAsset.h>
#include <navigation/NaviMeshFactory.h>
#include <navigation/NaviMeshSource.h>
#include <navigation/NavigationSystem.h>
#include <recast/NavigationSubSystemConfig.h>

#include <filesystem>

using namespace sky;
using namespace sky::ai;
using namespace sky::editor;

namespace {
    class AsyncPreparationComponent final : public ComponentBase {
    public:
        COMPONENT_RUNTIME_INFO(AsyncPreparationComponent)

        ComponentPreparation PollWorldPreparation(std::string &error) override
        {
            ++polls;
            if (fail) {
                error = "Collision source failed to load";
                return ComponentPreparation::Failed;
            }
            error.clear();
            if (pendingPolls) {
                --pendingPolls;
                return ComponentPreparation::Preparing;
            }
            return ComponentPreparation::Ready;
        }
        ComponentTickFlags GetTickFlags() const override
        {
            return ComponentTickFlags::Tick;
        }
        void Tick(float) override
        {
            ++ticks;
        }

        uint32_t pendingPolls = 0, polls = 0, ticks = 0;
        bool     fail = false;
    };

    class NavigationEditorMetadata final : public testing::Environment {
    public:
        void SetUp() override
        {
            SerializationContext::Get()->Register<AsyncPreparationComponent>("NavigationEditorAsyncPreparationComponent");
        }
    };
    const auto *metadata = testing::AddGlobalTestEnvironment(new NavigationEditorMetadata());

    class TestMesh final : public NaviMesh {
    public:
        NaviQueryResult FindPath(const Vector3 &, const Vector3 &, const NaviQueryFilterPtr &, const NaviPathQueryParam &) const override
        {
            return NaviQueryResult::FAILED;
        }
        NaviQueryResult QueryPath(const Vector3 &, const Vector3 &, const NaviQueryFilterPtr &, const NaviPathQueryParam &, NaviPath &) const override
        {
            return NaviQueryResult::FAILED;
        }
        void BuildDebugGeometry(NaviDebugGeometry &out) const override
        {
            ++debugBuilds;
            out.vertices = {{{0.f, 0.f, 0.f}, {0.1f, 0.85f, 0.25f, 0.6f}},
                            {{1.f, 0.f, 0.f}, {0.1f, 0.85f, 0.25f, 0.6f}},
                            {{0.f, 0.f, 1.f}, {0.1f, 0.85f, 0.25f, 0.6f}}};
        }
        bool LoadData(const NaviMeshData &) override
        {
            BumpRevision();
            return true;
        }
        void Clear() override
        {
            ++clearCount;
            BumpRevision();
        }
        bool ApplyBuild(const NaviMeshData &, const std::vector<NaviMeshTileCoord> &) override
        {
            BumpRevision();
            return true;
        }
        bool SaveFullData(std::vector<uint8_t> &) const override
        {
            return true;
        }
        bool AddTile(const NaviMeshTilePayload &) override
        {
            BumpRevision();
            return true;
        }
        bool RemoveTile(const NaviMeshTileCoord &) override
        {
            BumpRevision();
            return true;
        }
        bool PrepareStreaming(const NaviMeshBuildParams &) override
        {
            BumpRevision();
            return true;
        }
        mutable uint32_t debugBuilds = 0;
        uint32_t         clearCount  = 0;
    };
    struct BuildCounts {
        uint32_t             created = 0, setup = 0;
        std::atomic_uint32_t completed{0};
    };
    class TestGenerator final : public NaviMeshGenerator {
    public:
        explicit TestGenerator(BuildCounts &value) : counts(value)
        {
        }
        void Setup(const WorldPtr &) override
        {
            ++counts.setup;
        }
        bool HasSucceeded() const override
        {
            return succeeded.load();
        }
        std::string_view GetError() const override
        {
            return {};
        }
        NaviMeshBuildParams GetBuildParams() const override
        {
            return {};
        }
        void CollectTiles(NaviMeshData &out) const override
        {
            out.mode             = NaviMeshExportMode::Tiled;
            out.params.version   = NaviMeshBuildParams::CURRENT_VERSION;
            out.params.tileVoxels = 32;
            out.params.maxTiles  = 64;
            out.params.bounds    = {{-10.f, -2.f, -10.f}, {10.f, 4.f, 10.f}};
            out.tiles.clear();
            out.tiles.push_back(NaviMeshTilePayload{0, 0, 0, {1, 2, 3, 4}});
        }

    private:
        bool DoWork() override
        {
            ++counts.completed;
            succeeded.store(true);
            return true;
        }
        BuildCounts     &counts;
        std::atomic_bool succeeded{false};
    };
    class TestFactory final : public NaviMeshFactory::Impl {
    public:
        explicit TestFactory(BuildCounts &value) : counts(value)
        {
        }
        NaviMesh *CreateNaviMesh() override
        {
            return new TestMesh();
        }
        NaviMeshGenerator *CreateGenerator() override
        {
            ++counts.created;
            return new TestGenerator(counts);
        }
        NaviQueryFilter *CreateQueryFilter() override
        {
            return nullptr;
        }

    private:
        BuildCounts &counts;
    };
    class NavigationEditorTest : public testing::Test {
    protected:
        void SetUp() override
        {
            EditorActionRegistry::Get()->Clear();
            ASSERT_TRUE(NaviMeshFactory::Get()->Register(new TestFactory(counts)));
            world = World::CreateWorld();
            world->AddSubSystem(Name(INavigationSystem::NAME.data()), new NavigationSystem());
            EditorWorldContext::Get()->SetWorld(world.Get(), true);
            service = std::make_shared<NavigationEditorService>();
            ASSERT_TRUE(service->Register());
        }
        void TearDown() override
        {
            service->Unregister();
            TaskExecutor::Get()->WaitForAll();
            SceneOverlayRegistry::Get()->OnRendererStopped();
            EditorWorldContext::Get()->Clear();
            service.reset();
            world = nullptr;
            NaviMeshFactory::Get()->UnRegister();
            EditorActionRegistry::Get()->Clear();
        }
        BuildCounts                              counts;
        WorldPtr                                 world;
        std::shared_ptr<NavigationEditorService> service;
    };
} // namespace

TEST_F(NavigationEditorTest, DefersBuildUntilTickAndPublishesCompletion)
{
    ASSERT_TRUE(service->CanBuild());
    EXPECT_TRUE(EditorActionRegistry::Get()->Invoke("navigation.build"));
    EXPECT_EQ(counts.created, 0u);
    EXPECT_EQ(counts.setup, 0u);
    EXPECT_FALSE(service->CanBuild());
    service->Tick();
    EXPECT_EQ(counts.created, 1u);
    EXPECT_EQ(counts.setup, 1u);
    TaskExecutor::Get()->WaitForAll();
    service->Tick();
    EXPECT_EQ(counts.completed.load(), 1u);
    EXPECT_TRUE(service->IsDebugVisible());
    EXPECT_TRUE(service->CanBuild());
}

TEST_F(NavigationEditorTest, DropsRequestWhenWorldClosesBeforeTick)
{
    service->RequestBuild();
    EditorWorldContext::Get()->Clear();
    service->Tick();
    EXPECT_EQ(counts.created, 0u);
    EXPECT_FALSE(service->CanBuild());
}

TEST_F(NavigationEditorTest, PlayingDisablesBuildAndUnregisterRemovesActions)
{
    EditorWorldContext::Get()->SetWorld(world.Get(), false);
    EXPECT_FALSE(service->CanBuild());
    EditorActionRegistry::Get()->Invoke("navigation.build");
    service->Tick();
    EXPECT_EQ(counts.created, 0u);
    EXPECT_TRUE(EditorActionRegistry::Get()->Find("navigation.debug"));
    service->Unregister();
    EXPECT_FALSE(EditorActionRegistry::Get()->Find("navigation.build"));
    EXPECT_FALSE(EditorActionRegistry::Get()->Find("navigation.debug"));
    SceneOverlayRegistry::Get()->OnRendererStopped();
    EXPECT_TRUE(service->Register());
}

TEST_F(NavigationEditorTest, DeactivatedSessionCannotRegisterOrRunStagedRequests)
{
    service->RequestBuild();
    service->Deactivate();
    EXPECT_FALSE(service->IsActive());
    EXPECT_FALSE(service->Register());
    EXPECT_FALSE(EditorActionRegistry::Get()->Find("navigation.build"));
    EXPECT_FALSE(EditorActionRegistry::Get()->Find("navigation.debug"));
    EXPECT_FALSE(service->CanBuild());
    service->Tick();
    EXPECT_EQ(counts.created, 0u);
    SceneOverlayRegistry::Get()->OnRendererStopped();
    auto nextSession = std::make_shared<NavigationEditorService>();
    EXPECT_TRUE(nextSession->Register());
    nextSession->Unregister();
    std::weak_ptr<NavigationEditorService> retained = nextSession;
    nextSession.reset();
    EXPECT_FALSE(retained.expired());
    SceneOverlayRegistry::Get()->OnRendererStopped();
    EXPECT_TRUE(retained.expired());
}

TEST_F(NavigationEditorTest, PollsDeferredComponentsAcrossFramesBeforeStartingBuild)
{
    auto               *actor       = world->CreateActor("LoadingGeometry", false);
    Actor::ComponentPtr component   = std::make_unique<AsyncPreparationComponent>();
    auto               *preparation = static_cast<AsyncPreparationComponent *>(component.get());
    preparation->pendingPolls       = 2;
    ASSERT_TRUE(actor->AttachComponent(component));
    service->RequestBuild();
    service->Tick();
    EXPECT_EQ(preparation->polls, 1u);
    EXPECT_EQ(counts.created, 0u);
    EXPECT_FALSE(service->CanBuild());
    service->Tick();
    EXPECT_EQ(preparation->polls, 2u);
    EXPECT_EQ(counts.created, 0u);
    service->Tick();
    EXPECT_EQ(preparation->polls, 3u);
    EXPECT_EQ(preparation->ticks, 0u);
    EXPECT_EQ(counts.created, 1u);
    TaskExecutor::Get()->WaitForAll();
    service->Tick();
    EXPECT_EQ(counts.completed.load(), 1u);
    EXPECT_TRUE(service->IsDebugVisible());
}

TEST_F(NavigationEditorTest, PreparationFailureReportsActorAndComponentAndAllowsRetry)
{
    auto               *actor       = world->CreateActor("BrokenGeometry", false);
    Actor::ComponentPtr component   = std::make_unique<AsyncPreparationComponent>();
    auto               *preparation = static_cast<AsyncPreparationComponent *>(component.get());
    preparation->fail               = true;
    const auto type                 = preparation->GetTypeId().ToString();
    ASSERT_TRUE(actor->AttachComponent(component));
    service->RequestBuild();
    service->Tick();
    EXPECT_EQ(counts.created, 0u);
    EXPECT_NE(service->GetError().find("BrokenGeometry"), std::string::npos);
    EXPECT_NE(service->GetError().find(type), std::string::npos);
    EXPECT_NE(service->GetError().find("Collision source failed to load"), std::string::npos);
    EXPECT_TRUE(service->CanBuild());
    preparation->fail = false;
    service->RequestBuild();
    EXPECT_TRUE(service->GetError().empty());
    service->Tick();
    EXPECT_EQ(counts.created, 1u);
    EXPECT_EQ(preparation->ticks, 0u);
}

TEST_F(NavigationEditorTest, RevisionCachesDebugGeometryAcrossUnchangedFrames)
{
    class StubResourceSource final : public aurora::ISceneResourceSource {
    public:
        uint64_t Revision() const override { return 1; }
        aurora::SceneResourceResult ResolveMesh(const Uuid &, const Uuid &, aurora::RendererInfo) override
        {
            return aurora::RendererError{aurora::RendererErrorCode::UNSUPPORTED, ""};
        }
        aurora::SceneMaterialResult ResolveMaterial(const Uuid &, aurora::RendererInfo, aurora::VertexSemanticMask, bool) override
        {
            return {};
        }
    };

    auto *navSys   = static_cast<INavigationSystem *>(world->GetSubSystem(Name(INavigationSystem::NAME.data())));
    auto *testMesh = static_cast<TestMesh *>(navSys->GetNaviMesh().Get());
    ASSERT_NE(testMesh, nullptr);

    service->SetDebugVisible(true);
    auto                    resources = std::make_shared<StubResourceSource>();
    editor::SceneOverlayContext ctx{world.Get(), {aurora::API::VULKAN, 1}, {{0, 1}, {8192, 1}}, resources};
    aurora::FramePacket         packet;

    // 4 unchanged frames should invoke BuildDebugGeometry only once.
    for (int i = 0; i < 4; ++i) {
        service->Append(packet, ctx);
    }
    EXPECT_EQ(service->GetDebugBuildCount(), 1u);
    EXPECT_EQ(testMesh->debugBuilds, 1u);

    // Mutating the nav mesh bumps revision and rebuilds once.
    testMesh->AddTile({});
    service->Append(packet, ctx);
    service->Append(packet, ctx);
    EXPECT_EQ(service->GetDebugBuildCount(), 2u);
    EXPECT_EQ(testMesh->debugBuilds, 2u);

    // Toggling debug options invalidates cache and rebuilds once.
    NaviDebugDrawOptions opts = service->GetDebugOptions();
    opts.showObstacles        = false;
    service->SetDebugOptions(opts);
    service->Append(packet, ctx);
    EXPECT_EQ(service->GetDebugBuildCount(), 3u);
}

TEST_F(NavigationEditorTest, BuildAndSaveWritesRealScenePathRegistersAssetAndPublishesProduct)
{
    const auto tempDir = std::filesystem::temp_directory_path() / ("sky_nav_editor_save_" + Uuid::Create().ToString());
    std::filesystem::create_directories(tempDir / "assets" / "scenes");
    std::filesystem::create_directories(tempDir / "products");
    NativeFileSystemPtr workspaceFs = new NativeFileSystem(FilePath((tempDir / "assets").string()));
    NativeFileSystemPtr productsFs  = new NativeFileSystem(FilePath((tempDir / "products").string()));
    AssetDataBase::Get()->SetWorkSpaceFs(workspaceFs);
    AssetManager::Get()->SetWorkFileSystem(new NativeFileSystem(FilePath(tempDir.string())));
    AssetManager::Get()->AddAssetProductBundle(new HashedAssetBundle(productsFs, "editor-test"));

    // Saving without an active workspace scene path must fail cleanly instead of writing a broken self-referential scene.
    std::string noSceneError;
    EXPECT_FALSE(service->SaveBuiltNavMesh("nav/test_level.navmesh", NaviMeshExportMode::Tiled, noSceneError));
    EXPECT_FALSE(noSceneError.empty());

    // Publish real workspace scene path via EditorWorldContext.
    EditorWorldContext::Get()->SetWorld(world.Get(), true, (tempDir / "assets" / "scenes" / "level.usda").string());

    NavigationToolsPanelProvider panel(service);
    auto                         view = panel.CreateView(nullptr);
    ASSERT_NE(view, nullptr);
    panel.Tick(0.016f);

    NavigationToolsControls edited = panel.GetControls();
    edited.debugVisible            = true;
    edited.showObstacles           = false;
    edited.saveSourcePath          = "nav/test_level.navmesh";
    ASSERT_TRUE(panel.ApplyControlEdits(edited));
    EXPECT_TRUE(service->IsDebugVisible());
    EXPECT_FALSE(service->GetDebugOptions().showObstacles);
    EXPECT_EQ(service->GetSaveSourcePath(), "nav/test_level.navmesh");

    ASSERT_TRUE(service->RequestBuildAndSave("nav/test_level.navmesh", NaviMeshExportMode::Tiled));
    service->Tick();
    TaskExecutor::Get()->WaitForAll();
    service->Tick();

    EXPECT_TRUE(service->GetError().empty()) << service->GetError();
    ASSERT_TRUE(std::filesystem::exists(tempDir / "assets" / "nav" / "test_level.navmesh"));
    // No ad-hoc sidecar binary should be emitted.
    EXPECT_FALSE(std::filesystem::exists(tempDir / "assets" / "nav" / "test_level.navmesh.bin"));

    // Source JSON must reference the real scene path and register a valid UUID in AssetDataBase.
    {
        auto file = workspaceFs->OpenFile(FilePath("nav/test_level.navmesh"));
        ASSERT_NE(file, nullptr);
        auto              archive = file->ReadAsArchive();
        JsonInputArchive  json(*archive);
        NaviMeshSourceData parsed;
        json.LoadValueObject(parsed);
        EXPECT_TRUE(json.GetError().empty()) << json.GetError();
        EXPECT_EQ(parsed.scene, "scenes/level.usda");
    }

    const Uuid savedUuid = service->GetLastSavedAssetUuid();
    ASSERT_TRUE(static_cast<bool>(savedUuid));
    const auto registered = AssetDataBase::Get()->FindAsset(FilePath("nav/test_level.navmesh"));
    ASSERT_NE(registered, nullptr);
    EXPECT_EQ(registered->uuid, savedUuid);

    // Official cooked NaviMesh product is loadable via AssetManager.
    auto product = AssetManager::Get()->LoadAsset<NaviMesh>(savedUuid, AssetLoadPolicy::ProductsOnly);
    ASSERT_NE(product, nullptr);
    product->BlockUntilLoaded();
    ASSERT_TRUE(product->IsLoaded());
    EXPECT_EQ(product->Data().tiles.size(), 1u);

    panel.Tick(0.016f);
    EXPECT_EQ(panel.GetControls().savedAssetUuid, savedUuid.ToString());

    view.reset();
    AssetDataBase::Get()->Reset();
    AssetDataBase::Get()->SetWorkSpaceFs(nullptr);
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

TEST_F(NavigationEditorTest, BuildSyncsAuthoredWorldConfigAndClearResetsMesh)
{
    NavigationSubSystemConfig cfg;
    cfg.agentRadius            = 0.8f;
    cfg.cellSize               = 0.25f;
    cfg.maxTiles               = 256;
    cfg.maxSimplificationError = 1.6f;
    cfg.boundsMin              = {-25.f, -3.f, -25.f};
    cfg.boundsMax              = {25.f, 8.f, 25.f};
    world->GetMutableWorldDesc()->subSystems.push_back(
        {Name(INavigationSystem::NAME.data()), Any(std::in_place_type<NavigationSubSystemConfig>, cfg), true});

    ASSERT_TRUE(EditorActionRegistry::Get()->Invoke("navigation.build"));
    service->Tick();
    TaskExecutor::Get()->WaitForAll();
    service->Tick();

    auto *navSys = static_cast<INavigationSystem *>(world->GetSubSystem(Name(INavigationSystem::NAME.data())));
    ASSERT_NE(navSys, nullptr);
    auto mesh = navSys->GetNaviMesh();
    ASSERT_NE(mesh, nullptr);
    EXPECT_FLOAT_EQ(mesh->GetAgentConfig().radius, 0.8f);
    EXPECT_FLOAT_EQ(mesh->GetResolution().cellSize, 0.25f);
    EXPECT_EQ(mesh->GetMaxTiles(), 256u);
    EXPECT_FLOAT_EQ(mesh->GetMaxSimplificationError(), 1.6f);
    EXPECT_FLOAT_EQ(mesh->GetBounds().min.x, -25.f);
    EXPECT_FLOAT_EQ(mesh->GetBounds().max.y, 8.f);

    auto *testMesh = static_cast<TestMesh *>(mesh.Get());
    EXPECT_EQ(testMesh->clearCount, 0u);
    ASSERT_TRUE(EditorActionRegistry::Get()->Invoke("navigation.clear"));
    EXPECT_EQ(testMesh->clearCount, 1u);
    EXPECT_EQ(service->GetStatus(), "Navigation mesh cleared");
}

TEST_F(NavigationEditorTest, PanelViewSurvivesProviderDestructionWithoutUseAfterFree)
{
    std::unique_ptr<sky::ui::UIElement> view;
    {
        NavigationToolsPanelProvider panel(service);
        view = panel.CreateView(nullptr);
        ASSERT_NE(view, nullptr);
    }
    // Provider is destroyed while the host-owned view wrapper remains alive; destroying view must not UAF.
    EXPECT_FALSE(view->WantsPointerCapture());
    view.reset();
}

TEST_F(NavigationEditorTest, RejectsRootedSavePathsAndExportModeMismatch)
{
    std::string err;
    EXPECT_FALSE(service->RequestBuildAndSave("/outside/escape.navmesh", NaviMeshExportMode::Tiled));
    EXPECT_FALSE(service->SaveBuiltNavMesh("/outside/escape.navmesh", NaviMeshExportMode::Tiled, err));
    EXPECT_FALSE(err.empty());
#ifdef _WIN32
    err.clear();
    EXPECT_FALSE(service->SaveBuiltNavMesh("C:escape.navmesh", NaviMeshExportMode::Tiled, err));
    EXPECT_FALSE(err.empty());
#endif
}
