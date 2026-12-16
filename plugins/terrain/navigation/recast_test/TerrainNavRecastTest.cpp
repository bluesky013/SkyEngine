//
// End-to-end Terrain LOD0 + Physics Collision -> Recast navigation integration tests.
//

#include <core/async/Task.h>
#include <core/environment/Environment.h>
#include <framework/application/ModuleManager.h>
#include <framework/compression/Compressor.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <navigation/INavigationSystem.h>
#include <navigation/NaviMeshFactory.h>
#include <navigation/NavigationSystem.h>
#include <navigation/terrain/TerrainNavigationBridge.h>
#include <physics/IPhysicsSystem.h>
#include <recast/RecastNavCrowd.h>
#include <recast/RecastNaviMesh.h>
#include <recast/RecastNaviMeshGenerator.h>
#include <recast/RecastQueryFilter.h>
#include <terrain/TerrainAsset.h>
#include <terrain/TerrainSystem.h>

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <vector>

using namespace sky;
using namespace sky::ai;
using namespace sky::terrain;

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

    class TestRecastFactory final : public NaviMeshFactory::Impl {
    public:
        NaviMesh          *CreateNaviMesh() override { return new RecastNaviMesh(); }
        NaviMeshGenerator *CreateGenerator() override { return new RecastNaviMeshGenerator(); }
        NaviQueryFilter   *CreateQueryFilter() override { return new RecastQueryFilter(); }
        INavCrowd         *CreateCrowd() override { return new RecastNavCrowd(); }
    };

    // Synthetic collision wall source implementing IPhysicsSystem (no backend coupling needed).
    class WallPhysicsSystem final : public phy::IPhysicsSystem {
    public:
        phy::IPhysicsWorld *GetWorld() const override { return nullptr; }
        void                SetSimulating(bool) override {}
        bool                IsSimulating() const override { return false; }
        void                SingleStep() override {}
        struct BoxObstacleSpec {
            Vector3 center;
            Vector3 halfExt;
            Vector3 scale = VEC3_ONE;
        };

        void GatherCollisionMeshes(std::vector<phy::CollisionMeshInstance> &out) const override
        {
            for (const auto &spec : boxes) {
                const float x = spec.halfExt.x, y = spec.halfExt.y, z = spec.halfExt.z;
                const std::array<Vector3, 8> verts = {{
                    {-x, -y, -z}, {+x, -y, -z}, {+x, +y, -z}, {-x, +y, -z},
                    {-x, -y, +z}, {+x, -y, +z}, {+x, +y, +z}, {-x, +y, +z},
                }};
                const std::array<uint32_t, 36> idx = {
                    3, 7, 6, 3, 6, 2,
                    0, 1, 5, 0, 5, 4,
                    1, 2, 6, 1, 6, 5,
                    0, 4, 7, 0, 7, 3,
                    4, 5, 6, 4, 6, 7,
                    0, 3, 2, 0, 2, 1,
                };
                CounterPtr<TriangleMesh> mesh = new TriangleMesh();
                mesh->position.resize(sizeof(verts));
                std::memcpy(mesh->position.data(), verts.data(), sizeof(verts));
                mesh->indexRaw.resize(sizeof(idx));
                std::memcpy(mesh->indexRaw.data(), idx.data(), sizeof(idx));
                mesh->indexType = IndexType::U32;
                mesh->vtxStride = sizeof(Vector3);
                mesh->AddView(0, 8, 0, 36, AABB{{-x, -y, -z}, {x, y, z}});

                phy::CollisionMeshInstance inst;
                inst.mesh                  = mesh;
                inst.transform.translation = spec.center;
                inst.transform.scale       = spec.scale;
                out.push_back(inst);
            }
        }

        std::vector<BoxObstacleSpec> boxes;
    };

    TerrainAssetData MakeTerrainAsset(uint32_t tileSize, float res, int32_t tilesX, int32_t tilesY, const std::function<float(float, float)> &heightFn)
    {
        TerrainAssetData data;
        data.meta.tileSize     = tileSize;
        data.meta.resolution   = res;
        data.meta.heightFormat = TerrainHeightFormat::R32_SFLOAT;
        data.meta.heightScale  = 1.f;
        data.meta.heightOffset = 0.f;
        data.meta.tileCountX   = static_cast<uint32_t>(tilesX);
        data.meta.tileCountY   = static_cast<uint32_t>(tilesY);
        data.meta.lodCount     = 1;
        data.meta.origin       = VEC3_ZERO;

        const uint32_t vSize = tileSize + 1;
        for (int32_t ty = 0; ty < tilesY; ++ty) {
            for (int32_t tx = 0; tx < tilesX; ++tx) {
                TerrainTilePayload tile;
                tile.coord = {tx, ty};

                TerrainLodPayload lod0;
                lod0.height.resize(static_cast<size_t>(vSize) * vSize * sizeof(float));
                float minH = 1e9f, maxH = -1e9f;
                for (uint32_t vz = 0; vz < vSize; ++vz) {
                    for (uint32_t vx = 0; vx < vSize; ++vx) {
                        const float wx = (static_cast<float>(tx * static_cast<int32_t>(tileSize)) + static_cast<float>(vx)) * res;
                        const float wz = (static_cast<float>(ty * static_cast<int32_t>(tileSize)) + static_cast<float>(vz)) * res;
                        const float h  = heightFn(wx, wz);
                        minH           = std::min(minH, h);
                        maxH           = std::max(maxH, h);
                        std::memcpy(lod0.height.data() + (static_cast<size_t>(vz) * vSize + vx) * sizeof(float), &h, sizeof(float));
                    }
                }
                tile.lods.push_back(std::move(lod0));
                data.tiles.push_back(std::move(tile));

                TerrainTileInfo info;
                info.coord     = {tx, ty};
                info.hasData   = true;
                info.minHeight = minH;
                info.maxHeight = maxH;
                data.manifest.push_back(info);
            }
        }
        return data;
    }

    class TerrainNavRecastTest : public testing::Test {
    protected:
        void SetUp() override
        {
            CompressionManager::Get()->SetEnabled(CompressionMethod::LZ4, true);
            CompressionManager::Get()->Register(CompressionMethod::LZ4, new CopyCompressor());
            NaviMeshFactory::Get()->Register(new TestRecastFactory());

            world = World::CreateWorld();
            auto *nav = new NavigationSystem();
            NavigationSubSystemConfig cfg;
            cfg.cellSize      = 0.25f;
            cfg.cellHeight    = 0.2f;
            cfg.tileSize      = 8.f;
            cfg.agentHeight   = 1.8f;
            cfg.agentRadius   = 0.35f;
            cfg.agentMaxSlope = 40.f;
            cfg.agentMaxClimb = 0.3f;
            cfg.boundsMin     = {0.f, -2.f, 0.f};
            cfg.boundsMax     = {16.f, 12.f, 16.f};
            std::string err;
            ASSERT_TRUE(nav->Init(cfg, err)) << err;
            navSys = nav;
            world->AddSubSystem(Name(INavigationSystem::NAME.data()), nav);

            terrainSys = new TerrainSystem();
            world->AddSubSystem(Name(TerrainSystem::NAME.data()), terrainSys);
        }

        void TearDown() override
        {
            TaskExecutor::Get()->WaitForAll();
            world      = nullptr;
            navSys     = nullptr;
            terrainSys = nullptr;
            NaviMeshFactory::Get()->UnRegister();
            CompressionManager::Get()->UnRegister(CompressionMethod::LZ4);
        }

        void LoadTerrain(const TerrainAssetData &assetData)
        {
            ASSERT_TRUE(terrainSys->Setup(assetData));
            terrainSys->SetStreamingRadii(128.f, 192.f);
            terrainSys->SetLoadBudget(16);
            terrainSys->SetStreamingFocus({8.f, 0.f, 8.f});
            terrainSys->SetStreamingEnabled(true);
            // Trigger tile prefetch & apply into TerrainField.
            world->Tick(0.016f);
            TaskExecutor::Get()->WaitForAll();
            world->Tick(0.016f);
            ASSERT_GT(terrainSys->GetLoadedTileCount(), 0u);
        }

        CounterPtr<NaviMeshGenerator> BuildNavMesh()
        {
            auto gen = NaviMeshFactory::Get()->CreateGenerator();
            gen->Setup(world);
            gen->StartAsync();
            gen->Wait();
            return gen;
        }

        WorldPtr          world;
        NavigationSystem *navSys     = nullptr;
        TerrainSystem    *terrainSys = nullptr;
    };
} // namespace

TEST_F(TerrainNavRecastTest, FlatTerrainLod0ProducesWalkableNavMeshViaAutoWiredBridge)
{
    const auto data = MakeTerrainAsset(16, 1.f, 2, 2, [](float, float) { return 0.f; });
    LoadTerrain(data);
    // TerrainSystem auto-wires TerrainNavigationBridge into NavigationSystem.
    EXPECT_EQ(navSys->GetGeometryProviders().size(), 1u);

    const auto gen = BuildNavMesh();
    ASSERT_TRUE(gen->HasSucceeded()) << gen->GetError();

    auto     filter = NaviMeshFactory::Get()->CreateQueryFilter();
    NaviPath path;
    EXPECT_EQ(navSys->GetNaviMesh()->QueryPath({2.f, 0.f, 2.f}, {14.f, 0.f, 14.f}, filter, {}, path), NaviQueryResult::SUCCESS);
    ASSERT_GE(path.points.size(), 2u);
}

TEST_F(TerrainNavRecastTest, SteepSlopedTerrainExcludesUnwalkableCliff)
{
    // A 60+ degree vertical cliff at x = 8 separates x < 7 (y = 0) from x > 9 (y = 8).
    const auto data = MakeTerrainAsset(16, 1.f, 2, 2, [](float x, float) {
        if (x <= 7.f)
            return 0.f;
        if (x >= 9.f)
            return 8.f;
        return (x - 7.f) * 4.f; // slope = atan(4) ~= 76 deg > 40 deg maxSlope
    });
    LoadTerrain(data);

    const auto gen = BuildNavMesh();
    ASSERT_TRUE(gen->HasSucceeded()) << gen->GetError();

    auto     filter = NaviMeshFactory::Get()->CreateQueryFilter();
    NaviPath path;
    EXPECT_EQ(navSys->GetNaviMesh()->QueryPath({2.f, 0.f, 8.f}, {5.f, 0.f, 8.f}, filter, {}, path), NaviQueryResult::SUCCESS);
    EXPECT_EQ(navSys->GetNaviMesh()->QueryPath({11.f, 8.f, 8.f}, {14.f, 8.f, 8.f}, filter, {}, path), NaviQueryResult::SUCCESS);
    EXPECT_EQ(navSys->GetNaviMesh()->QueryPath({2.f, 0.f, 8.f}, {14.f, 8.f, 8.f}, filter, {}, path), NaviQueryResult::FAILED);
}

TEST_F(TerrainNavRecastTest, CombinedTerrainAndCollisionGeometryRoutesAroundWallAndHandlesNegativeScale)
{
    const auto data = MakeTerrainAsset(16, 1.f, 2, 2, [](float, float) { return 0.f; });
    LoadTerrain(data);

    auto *wallPhy = new WallPhysicsSystem();
    // Place a wall spanning x=8, z in [0, 11], leaving a gap at z in [12, 15].
    // Use negative X scale (-1, 1, 1) to simultaneously verify negative-determinant winding flip!
    wallPhy->boxes.push_back({Vector3(8.f, 2.f, 5.5f), Vector3(0.5f, 2.f, 5.5f), Vector3(-1.f, 1.f, 1.f)});
    world->AddSubSystem(Name(phy::PHYSICS_SYSTEM_NAME.data()), wallPhy);

    const auto gen = BuildNavMesh();
    ASSERT_TRUE(gen->HasSucceeded()) << gen->GetError();

    auto     filter = NaviMeshFactory::Get()->CreateQueryFilter();
    NaviPath path;
    ASSERT_EQ(navSys->GetNaviMesh()->QueryPath({3.f, 0.f, 4.f}, {13.f, 0.f, 4.f}, filter, {}, path), NaviQueryResult::SUCCESS);
    // Path must route around the wall past z > 10.5 instead of walking straight through x=8, z=4.
    bool wentAround = false;
    for (const auto &pt : path.points) {
        if (pt.z > 10.5f) {
            wentAround = true;
            break;
        }
    }
    EXPECT_TRUE(wentAround);
}

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    sky::Environment::Get();
    sky::SerializationContext::Get();
    sky::TaskExecutor::Get();

    const int result = RUN_ALL_TESTS();
    sky::TaskExecutor::Get()->WaitForAll();
    sky::Environment::Destroy();
    return result;
}
