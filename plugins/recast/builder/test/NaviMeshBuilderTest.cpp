//
// Created on 2026/12/13.
//

#include <builder/navigation/NaviMeshBuilder.h>

#include <content/assets/WorldAsset.h>
#include <content/assets/WorldSource.h>
#include <core/file/FileSystem.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/asset/AssetProductBundle.h>
#include <framework/compression/Compressor.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <navigation/INavigationSystem.h>
#include <navigation/NaviMeshAsset.h>
#include <navigation/NaviMeshFactory.h>
#include <navigation/NaviMeshSource.h>
#include <navigation/NavigationSystem.h>
#include <physics/IPhysicsSystem.h>
#include <recast/NavigationSubSystemConfig.h>
#include <recast/RecastNavCrowd.h>
#include <recast/RecastNaviMesh.h>
#include <recast/RecastNaviMeshGenerator.h>
#include <recast/RecastQueryFilter.h>

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <filesystem>

using namespace sky;
using namespace sky::ai;
using namespace sky::builder;

namespace {
    class CopyCompressor final : public ICompressor {
    public:
        uint32_t CompressBound(uint32_t size) override { return size; }
        CompressResult Compress(const std::span<const uint8_t> &input, const std::span<uint8_t> &output, uint32_t) override
        {
            if (input.size() > output.size())
                return {false, 0};
            std::memcpy(output.data(), input.data(), input.size());
            return {true, static_cast<uint32_t>(input.size())};
        }
        CompressResult DeCompress(const std::span<const uint8_t> &input, const std::span<uint8_t> &output, uint32_t flags) override
        {
            return Compress(input, output, flags);
        }
    };

    class BuilderRecastFactory final : public NaviMeshFactory::Impl {
    public:
        NaviMesh          *CreateNaviMesh() override { return new RecastNaviMesh(); }
        NaviMeshGenerator *CreateGenerator() override { return new RecastNaviMeshGenerator(); }
        NaviQueryFilter   *CreateQueryFilter() override { return new RecastQueryFilter(); }
        INavCrowd         *CreateCrowd() override { return new RecastNavCrowd(); }
    };

    class FloorPhysicsSystem final : public phy::IPhysicsSystem {
    public:
        phy::IPhysicsWorld *GetWorld() const override { return nullptr; }
        void                SetSimulating(bool) override {}
        bool                IsSimulating() const override { return false; }
        void                SingleStep() override {}
        void GatherCollisionMeshes(std::vector<phy::CollisionMeshInstance> &out) const override
        {
            CounterPtr<TriangleMesh> mesh = new TriangleMesh();
            const std::array<Vector3, 4> verts = {
                Vector3(-20.f, 0.f, -20.f),
                Vector3(20.f, 0.f, -20.f),
                Vector3(20.f, 0.f, 20.f),
                Vector3(-20.f, 0.f, 20.f),
            };
            const std::array<uint32_t, 6> idx = {0, 2, 1, 0, 3, 2};
            mesh->position.resize(sizeof(verts));
            std::memcpy(mesh->position.data(), verts.data(), sizeof(verts));
            mesh->indexRaw.resize(sizeof(idx));
            std::memcpy(mesh->indexRaw.data(), idx.data(), sizeof(idx));
            mesh->indexType = IndexType::U32;
            mesh->vtxStride = sizeof(Vector3);
            mesh->AddView(0, 4, 0, 6, AABB{Vector3(-20.f, 0.f, -20.f), Vector3(20.f, 0.f, 20.f)});

            phy::CollisionMeshInstance inst;
            inst.mesh = mesh;
            out.push_back(inst);
        }
    };

    class NaviMeshBuilderTest : public testing::Test {
    protected:
        void SetUp() override
        {
            root = std::filesystem::temp_directory_path() / ("sky_nav_builder_test_" + Uuid::Create().ToString());
            std::filesystem::create_directories(root / "assets");
            std::filesystem::create_directories(root / "products");

            workspaceFs = new NativeFileSystem(FilePath((root / "assets").string()));
            productsFs  = new NativeFileSystem(FilePath((root / "products").string()));

            AssetDataBase::Get()->SetWorkSpaceFs(workspaceFs);
            AssetManager::Get()->SetWorkFileSystem(new NativeFileSystem(FilePath(root.string())));
            AssetManager::Get()->AddAssetProductBundle(new HashedAssetBundle(productsFs, "test"));

            CompressionManager::Get()->SetEnabled(CompressionMethod::LZ4, true);
            CompressionManager::Get()->Register(CompressionMethod::LZ4, new CopyCompressor());
            NaviMeshFactory::Get()->Register(new BuilderRecastFactory());

            WorldSubSystemRegistration navReg;
            navReg.factory = [](World &, const Any &value) -> std::unique_ptr<IWorldSubSystem> {
                NavigationSubSystemConfig defaults;
                const auto               *cfg = value ? value.GetAsConst<NavigationSubSystemConfig>() : &defaults;
                if (!cfg)
                    return nullptr;
                auto        sys = std::make_unique<NavigationSystem>();
                std::string err;
                return sys->Init(*cfg, err) ? std::move(sys) : nullptr;
            };
            navReg.configType        = TypeInfoObj<NavigationSubSystemConfig>::Get()->RtInfo();
            navReg.makeDefaultConfig = [] { return Any(std::in_place_type<NavigationSubSystemConfig>); };
            navReg.validate          = [](const Any &value, std::string &err) {
                NavigationSubSystemConfig defaults;
                const auto               *cfg = value ? value.GetAsConst<NavigationSubSystemConfig>() : &defaults;
                return cfg != nullptr && cfg->Validate(err);
            };
            navReg.collectAssetReferences = [](const Any &value, std::vector<AssetProductReference> &out, std::string &err) {
                NavigationSubSystemConfig defaults;
                const auto               *cfg = value ? value.GetAsConst<NavigationSubSystemConfig>() : &defaults;
                if (!cfg || !cfg->Validate(err))
                    return false;
                out.clear();
                if (cfg->navMeshAsset)
                    out.push_back({cfg->navMeshAsset, std::string(AssetTraits<NaviMesh>::ASSET_TYPE)});
                return true;
            };
            WorldSubSystemRegistry::Get().Register(Name(INavigationSystem::NAME.data()), std::move(navReg));

            WorldSubSystemRegistration phyReg;
            phyReg.factory = [](World &, const Any &) -> std::unique_ptr<IWorldSubSystem> {
                return std::make_unique<FloorPhysicsSystem>();
            };
            phyReg.validate               = [](const Any &, std::string &) { return true; };
            phyReg.collectAssetReferences = [](const Any &, std::vector<AssetProductReference> &out, std::string &) {
                out.clear();
                return true;
            };
            WorldSubSystemRegistry::Get().Register(Name(phy::PHYSICS_SYSTEM_NAME.data()), std::move(phyReg));
        }

        void TearDown() override
        {
            TaskExecutor::Get()->WaitForAll();
            WorldSubSystemRegistry::Get().Unregister(Name(INavigationSystem::NAME.data()));
            WorldSubSystemRegistry::Get().Unregister(Name(phy::PHYSICS_SYSTEM_NAME.data()));
            NaviMeshFactory::Get()->UnRegister();
            CompressionManager::Get()->UnRegister(CompressionMethod::LZ4);
            AssetDataBase::Get()->SetWorkSpaceFs(nullptr);
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }

        FilePtr WriteNavSource(const std::string &relPath, const NaviMeshSourceData &src)
        {
            auto file = workspaceFs->CreateOrOpenFile(FilePath(relPath));
            EXPECT_NE(file, nullptr);
            auto              oa = file->WriteAsArchive();
            JsonOutputArchive json(*oa);
            json.SaveValueObject(src);
            return file;
        }

        std::filesystem::path root;
        NativeFileSystemPtr   workspaceFs;
        NativeFileSystemPtr   productsFs;
        NaviMeshBuilder       builder;
    };
} // namespace

TEST_F(NaviMeshBuilderTest, RejectsInvalidExportModeAndPathTraversal)
{
    AssetBuilder &base = builder;
    AssetSourcePtr info = new AssetSourceInfo();
    info->uuid = Uuid::Create();

    NaviMeshSourceData badMode;
    badMode.scene      = "level.world";
    badMode.exportMode = static_cast<uint32_t>(NaviMeshExportMode::END);
    AssetBuildRequest req;
    req.file      = WriteNavSource("bad_mode.navmesh", badMode);
    req.assetInfo = info;
    req.bundle    = "test";
    AssetBuildResult res;
    base.Request(req, res);
    EXPECT_EQ(res.retCode, AssetBuildRetCode::FAILED);
    EXPECT_FALSE(res.error.empty());

    NaviMeshSourceData escape;
    escape.scene      = "../outside.world";
    escape.exportMode = 0;
    req.file          = WriteNavSource("escape.navmesh", escape);
    base.Request(req, res);
    EXPECT_EQ(res.retCode, AssetBuildRetCode::FAILED);
    EXPECT_NE(res.error.find("escapes"), std::string::npos);

    std::vector<std::string> inputs;
    EXPECT_FALSE(base.CollectAdditionalInputFiles(workspaceFs, FilePath("escape.navmesh"), inputs));
}

TEST_F(NaviMeshBuilderTest, CollectsReferencedSceneInputAndCooksTiledAndFullProducts)
{
    AssetBuilder &base = builder;
    WorldPtr sceneWorld = World::CreateWorld();
    auto    *desc       = sceneWorld->GetMutableWorldDesc();
    desc->subSystems.push_back({Name(INavigationSystem::NAME.data()), Any(std::in_place_type<NavigationSubSystemConfig>), true});
    desc->subSystems.push_back({Name(phy::PHYSICS_SYSTEM_NAME.data()), {}, true});
    {
        auto worldFile = workspaceFs->CreateOrOpenFile(FilePath("level.world"));
        ASSERT_NE(worldFile, nullptr);
        auto              oa = worldFile->WriteAsArchive();
        JsonOutputArchive json(*oa);
        SaveWorldJson(*sceneWorld, json);
    }

    NaviMeshSourceData src;
    src.scene      = "level.world";
    src.cellSize   = 0.3f;
    src.cellHeight = 0.25f;
    src.tileSize   = 10.f; // Exercises 10.0 / 0.3 exact tileVoxels rounding!
    src.boundsMinX = -20.f;
    src.boundsMinY = -2.f;
    src.boundsMinZ = -20.f;
    src.boundsMaxX = 20.f;
    src.boundsMaxY = 4.f;
    src.boundsMaxZ = 20.f;
    src.exportMode = static_cast<uint32_t>(NaviMeshExportMode::Tiled);

    auto file = WriteNavSource("level.navmesh", src);

    std::vector<std::string> additionalInputs;
    ASSERT_TRUE(base.CollectAdditionalInputFiles(workspaceFs, FilePath("level.navmesh"), additionalInputs));
    ASSERT_EQ(additionalInputs.size(), 1u);
    EXPECT_NE(additionalInputs[0].find("level.world"), std::string::npos);

    AssetSourcePtr info = new AssetSourceInfo();
    info->uuid = Uuid::Create();
    AssetBuildRequest req;
    req.file      = file;
    req.assetInfo = info;
    req.bundle    = "test";
    AssetBuildResult res;
    base.Request(req, res);
    ASSERT_EQ(res.retCode, AssetBuildRetCode::SUCCESS) << res.error;

    // Reload cooked tiled product and verify pathfinding works.
    AssetManager::Get()->RefreshProductIndex();
    auto cooked = AssetManager::Get()->LoadAsset<NaviMesh>(info->uuid, AssetLoadPolicy::ProductsOnly);
    ASSERT_NE(cooked, nullptr);
    cooked->BlockUntilLoaded();
    ASSERT_TRUE(cooked->IsLoaded());
    EXPECT_EQ(cooked->Data().params.tileVoxels, 33);
    auto mesh = CreateNaviMeshFromAsset(cooked);
    ASSERT_NE(mesh, nullptr);
    auto     filter = NaviMeshFactory::Get()->CreateQueryFilter();
    NaviPath path;
    EXPECT_EQ(mesh->QueryPath({-12.f, 0.f, 0.f}, {12.f, 0.f, 0.f}, filter, {}, path), NaviQueryResult::SUCCESS);

    // Full export mode also cooks cleanly.
    src.exportMode = static_cast<uint32_t>(NaviMeshExportMode::Full);
    auto fullFile  = WriteNavSource("level_full.navmesh", src);
    AssetSourcePtr fullInfo = new AssetSourceInfo();
    fullInfo->uuid = Uuid::Create();
    req.file       = fullFile;
    req.assetInfo  = fullInfo;
    base.Request(req, res);
    ASSERT_EQ(res.retCode, AssetBuildRetCode::SUCCESS) << res.error;
}

TEST_F(NaviMeshBuilderTest, CooksFromCookedNonWorldSceneWithoutNavMeshDependencyCycleAndSaveWorldJsonIncludesSubSystemRefs)
{
    AssetBuilder &base = builder;

    // Register a placeholder non-.world scene source (e.g. OpenUSD scene) and publish its cooked World product.
    const Uuid navUuid = Uuid::Create();
    {
        auto sceneFile = workspaceFs->CreateOrOpenFile(FilePath("usd_level.usda"));
        ASSERT_NE(sceneFile, nullptr);
        auto oa = sceneFile->WriteAsArchive();
        oa->SaveRaw("#usda 1.0\n", 10);
    }
    const auto sceneSource = AssetDataBase::Get()->RegisterAsset(FilePath("usd_level.usda"), false);
    ASSERT_NE(sceneSource, nullptr);

    NavigationSubSystemConfig navCfg;
    navCfg.navMeshAsset = navUuid; // World already points at the navmesh UUID about to be cooked.

    WorldCookInput cookInput;
    cookInput.subSystems.push_back({std::string(INavigationSystem::NAME), true, Any(std::in_place_type<NavigationSubSystemConfig>, navCfg)});
    cookInput.subSystems.push_back({std::string(phy::PHYSICS_SYSTEM_NAME), true, {}});
    cookInput.roots.push_back({navUuid, std::string(AssetTraits<NaviMesh>::ASSET_TYPE)});

    WorldAssetData cookedWorldData;
    std::string    worldErr;
    ASSERT_TRUE(CookWorldData(cookInput, cookedWorldData, worldErr)) << worldErr;

    auto cookedWorldAsset = std::static_pointer_cast<Asset<World>>(
        AssetManager::Get()->CreateBuildAsset(sceneSource->uuid, Name(AssetTraits<World>::ASSET_TYPE.data())));
    ASSERT_NE(cookedWorldAsset, nullptr);
    cookedWorldAsset->Data() = cookedWorldData;
    const auto savedWorld = AssetManager::Get()->SaveAsset(cookedWorldAsset, "test");
    ASSERT_TRUE(static_cast<bool>(savedWorld)) << savedWorld.Describe();

    // Cook the .navmesh referencing usd_level.usda: InspectProduct avoids circular loading of navUuid.
    NaviMeshSourceData src;
    src.scene      = "usd_level.usda";
    src.cellSize   = 0.3f;
    src.cellHeight = 0.25f;
    src.tileSize   = 10.f;
    src.boundsMinX = -20.f;
    src.boundsMinY = -2.f;
    src.boundsMinZ = -20.f;
    src.boundsMaxX = 20.f;
    src.boundsMaxY = 4.f;
    src.boundsMaxZ = 20.f;
    src.exportMode = static_cast<uint32_t>(NaviMeshExportMode::Tiled);

    AssetSourcePtr navInfo = new AssetSourceInfo();
    navInfo->uuid = navUuid;
    AssetBuildRequest req;
    req.file      = WriteNavSource("usd_level.navmesh", src);
    req.assetInfo = navInfo;
    req.bundle    = "test";
    AssetBuildResult res;
    base.Request(req, res);
    ASSERT_EQ(res.retCode, AssetBuildRetCode::SUCCESS) << res.error;

    // Runtime NavigationSystem::Init loads the cooked navMeshAsset directly and finds a path.
    AssetManager::Get()->RefreshProductIndex();
    NavigationSystem runtimeNav;
    std::string      initErr;
    ASSERT_TRUE(runtimeNav.Init(navCfg, initErr)) << initErr;
    ASSERT_NE(runtimeNav.GetNaviMesh(), nullptr);
    auto     filter = NaviMeshFactory::Get()->CreateQueryFilter();
    NaviPath path;
    EXPECT_EQ(runtimeNav.GetNaviMesh()->QueryPath({-10.f, 0.f, 0.f}, {10.f, 0.f, 0.f}, filter, {}, path), NaviQueryResult::SUCCESS);

    // SaveWorldJson also persists subsystem navMeshAsset references in assetRoots.
    WorldPtr jsonWorld = World::CreateWorld();
    jsonWorld->GetMutableWorldDesc()->subSystems.push_back(
        {Name(INavigationSystem::NAME.data()), Any(std::in_place_type<NavigationSubSystemConfig>, navCfg), true});
    {
        auto wf = workspaceFs->CreateOrOpenFile(FilePath("refs_check.world"));
        ASSERT_NE(wf, nullptr);
        auto              oa = wf->WriteAsArchive();
        JsonOutputArchive json(*oa);
        SaveWorldJson(*jsonWorld, json);
    }
    auto        rf = workspaceFs->OpenFile(FilePath("refs_check.world"));
    std::string rawJson;
    ASSERT_TRUE(rf->ReadString(rawJson));
    EXPECT_NE(rawJson.find(navUuid.ToString()), std::string::npos);
    EXPECT_NE(rawJson.find("\"NaviMesh\""), std::string::npos);
}
