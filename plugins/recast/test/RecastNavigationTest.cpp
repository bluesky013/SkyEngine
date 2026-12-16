//
// Created on 2026/10/30.
//

#include <framework/compression/Compressor.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/TransformComponent.h>
#include <navigation/NaviMeshFactory.h>
#include <navigation/NaviMeshTypes.h>
#include <navigation/NavigationComponentData.h>
#include <navigation/NavigationSystem.h>
#include <navigation/components/NavigationComponents.h>
#include <recast/RecastNavCrowd.h>
#include <recast/RecastNaviMesh.h>
#include <recast/RecastNaviMeshGenerator.h>
#include <recast/RecastQueryFilter.h>

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>
#include <latch>
#include <limits>

using namespace sky;
using namespace sky::ai;

namespace {
    class RecastNavigationTestMetadata final : public testing::Environment {
    public:
        void SetUp() override
        {
            auto *ctx = SerializationContext::Get();
            RegisterNavigationSharedMeta(ctx);
            RegisterNavigationComponents(ctx);
        }
    };
    const auto *recastTestMetadata = testing::AddGlobalTestEnvironment(new RecastNavigationTestMetadata());

    class CopyCompressor final : public ICompressor {
    public:
        uint32_t CompressBound(uint32_t size) override
        {
            return size;
        }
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

    class TestFactory final : public NaviMeshFactory::Impl {
    public:
        NaviMesh *CreateNaviMesh() override
        {
            return new RecastNaviMesh();
        }
        NaviMeshGenerator *CreateGenerator() override
        {
            return new RecastNaviMeshGenerator();
        }
        NaviQueryFilter *CreateQueryFilter() override
        {
            return new RecastQueryFilter();
        }
        INavCrowd *CreateCrowd() override
        {
            return new RecastNavCrowd();
        }
    };

    class PlainFilter : public NaviQueryFilter {
    public:
        void SetAreaCost(AreaId, float value) override
        {
            cost = value;
        }
        void SetIncludeFlags(FilterFlags value) override
        {
            include = value;
        }
        void SetExcludeFlags(FilterFlags value) override
        {
            exclude = value;
        }
        float GetAreaCost(AreaId) const override
        {
            return cost;
        }
        FilterFlags GetIncludeFlags() const override
        {
            return include;
        }
        FilterFlags GetExcludeFlags() const override
        {
            return exclude;
        }

    private:
        float       cost    = 1.f;
        FilterFlags include = 0xffff;
        FilterFlags exclude = 0;
    };

    class BlockingFilter final : public PlainFilter {
    public:
        BlockingFilter() : releaseFuture(release.get_future().share())
        {
        }
        float GetAreaCost(AreaId area) const override
        {
            if (area == 0) {
                entered.set_value();
                releaseFuture.wait();
            }
            return PlainFilter::GetAreaCost(area);
        }
        std::future<void> GetEnteredFuture()
        {
            return entered.get_future();
        }
        void Release()
        {
            release.set_value();
        }

    private:
        mutable std::promise<void> entered;
        std::promise<void>         release;
        std::shared_future<void>   releaseFuture;
    };

    class PlaneProvider final : public INaviGeometryProvider {
    public:
        struct Plane {
            float x0, x1, z0, z1, height;
        };
        bool Collect(const AABB &, INaviGeometrySink &sink) override
        {
            for (const auto &plane : planes) {
                const std::array<Vector3, 4> vertices  = {Vector3(plane.x0, plane.height, plane.z0), Vector3(plane.x1, plane.height, plane.z0),
                                                          Vector3(plane.x1, plane.height, plane.z1), Vector3(plane.x0, plane.height, plane.z1)};
                const uint32_t               indices[] = {0, 2, 1, 0, 3, 2};
                sink.AddTriangles(vertices.data(), static_cast<uint32_t>(vertices.size()), indices, 6);
            }
            return complete;
        }
        std::vector<Plane> planes   = {{-20.f, 20.f, -10.f, 10.f, 0.f}};
        bool               complete = true;
    };

    class RecastNavigationTest : public testing::Test {
    protected:
        void SetUp() override
        {
            ASSERT_TRUE(CompressionManager::Get()->SetEnabled(CompressionMethod::LZ4, true));
            ASSERT_TRUE(CompressionManager::Get()->Register(CompressionMethod::LZ4, new CopyCompressor()));
            ASSERT_TRUE(NaviMeshFactory::Get()->Register(new TestFactory()));
            world                                = World::CreateWorld();
            auto                      navigation = std::make_unique<NavigationSystem>();
            NavigationSubSystemConfig config;
            config.cellSize    = .25f;
            config.cellHeight  = .2f;
            config.tileSize    = 10.f;
            config.agentHeight = 1.6f;
            config.agentRadius = .3f;
            std::string error;
            ASSERT_TRUE(navigation->Init(config, error)) << error;
            system = navigation.get();
            world->AddSubSystem(Name(INavigationSystem::NAME.data()), navigation.release());
            mesh = system->GetNaviMesh();
            ASSERT_NE(mesh, nullptr);
            mesh->SetBounds(AABB(Vector3(-20.f, -2.f, -10.f), Vector3(20.f, 4.f, 10.f)));
            system->AddGeometryProvider(&provider);
        }
        void TearDown() override
        {
            TaskExecutor::Get()->WaitForAll();
            mesh  = nullptr;
            world = nullptr;
            NaviMeshFactory::Get()->UnRegister();
            CompressionManager::Get()->UnRegister(CompressionMethod::LZ4);
            EXPECT_TRUE(CompressionManager::Get()->SetEnabled(CompressionMethod::LZ4, true));
        }
        CounterPtr<NaviMeshGenerator> Build(const std::vector<NaviMeshTileCoord> &tiles = {})
        {
            auto generator = NaviMeshFactory::Get()->CreateGenerator();
            generator->SetRebuildTiles(tiles);
            generator->Setup(world);
            generator->StartAsync();
            TaskExecutor::Get()->WaitForAll();
            return generator;
        }
        NaviQueryResult Query(const Vector3 &start, const Vector3 &end, NaviPath &path)
        {
            NaviQueryFilterPtr filter = new PlainFilter();
            return mesh->QueryPath(start, end, filter, {}, path);
        }

        WorldPtr             world;
        NavigationSystem    *system = nullptr;
        CounterPtr<NaviMesh> mesh;
        PlaneProvider        provider;
    };
} // namespace

TEST_F(RecastNavigationTest, BuildsAcrossTilesAndProjectsPathWithForeignFilter)
{
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    NaviPath path;
    ASSERT_EQ(Query({-15.f, 2.f, 0.f}, {15.f, 2.f, 0.f}, path), NaviQueryResult::SUCCESS);
    ASSERT_GE(path.points.size(), 2u);
    EXPECT_NEAR(path.points.front().x, -15.f, .1f);
    EXPECT_NEAR(path.points.back().x, 15.f, .1f);
    EXPECT_LT(std::abs(path.points.front().y), .5f);
    EXPECT_LT(std::abs(path.points.back().y), .5f);
    EXPECT_EQ(path.flags.size(), path.points.size());
    NaviDebugGeometry debug;
    mesh->BuildDebugGeometry(debug);
    EXPECT_FALSE(debug.vertices.empty());
}

TEST_F(RecastNavigationTest, UnavailableCompressionFailsExplicitly)
{
    ASSERT_TRUE(CompressionManager::Get()->SetEnabled(CompressionMethod::LZ4, false));
    const auto generator = Build();
    EXPECT_FALSE(generator->HasSucceeded());
    EXPECT_NE(generator->GetError().find("LZ4"), std::string_view::npos);
}

TEST_F(RecastNavigationTest, DisconnectedDestinationDoesNotReportSuccess)
{
    provider.planes      = {{-20.f, -5.f, -10.f, 10.f, 0.f}, {5.f, 20.f, -10.f, 10.f, 0.f}};
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    NaviPath path;
    EXPECT_EQ(Query({-15.f, 0.f, 0.f}, {15.f, 0.f, 0.f}, path), NaviQueryResult::FAILED);
    EXPECT_TRUE(path.points.empty());
    EXPECT_FALSE(path.IsValid());
    EXPECT_EQ(Query({-16.f, 0.f, 0.f}, {-8.f, 0.f, 0.f}, path), NaviQueryResult::SUCCESS);
}

TEST_F(RecastNavigationTest, IncrementalBuildRetainsUnchangedTiles)
{
    const auto initial = Build();
    ASSERT_TRUE(initial->HasSucceeded()) << initial->GetError();
    const auto incremental = Build({{0, 0}});
    ASSERT_TRUE(incremental->HasSucceeded()) << incremental->GetError();
    NaviPath path;
    EXPECT_EQ(Query({5.f, 0.f, 0.f}, {15.f, 0.f, 0.f}, path), NaviQueryResult::SUCCESS);
    EXPECT_EQ(Query({-15.f, 0.f, 0.f}, {15.f, 0.f, 0.f}, path), NaviQueryResult::SUCCESS);
}

TEST_F(RecastNavigationTest, TiledAndFullPayloadRoundTripsPreserveReachability)
{
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    NaviMeshData data;
    generator->CollectTiles(data);
    ASSERT_FALSE(data.tiles.empty());
    EXPECT_EQ(data.tiles.front().tx, 0);
    EXPECT_EQ(data.tiles.front().ty, 0);
    CounterPtr<NaviMesh> loaded = new RecastNaviMesh();
    ASSERT_TRUE(loaded->LoadData(data));
    NaviQueryFilterPtr filter = new PlainFilter();
    NaviPath           path;
    EXPECT_EQ(loaded->QueryPath({-15.f, 0.f, 0.f}, {15.f, 0.f, 0.f}, filter, {}, path), NaviQueryResult::SUCCESS);
    data.mode = NaviMeshExportMode::Full;
    ASSERT_TRUE(mesh->SaveFullData(data.fullData));
    ASSERT_TRUE(loaded->LoadData(data));
    EXPECT_EQ(loaded->QueryPath({-15.f, 0.f, 0.f}, {15.f, 0.f, 0.f}, filter, {}, path), NaviQueryResult::SUCCESS);
}

TEST_F(RecastNavigationTest, CorruptTileFailsLoadingAndCanBeReloaded)
{
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    NaviMeshData good;
    generator->CollectTiles(good);
    auto corrupt = good;
    ASSERT_FALSE(corrupt.tiles.empty());
    corrupt.tiles.front().data.assign(8, 0xff);
    CounterPtr<NaviMesh> loaded = new RecastNaviMesh();
    EXPECT_FALSE(loaded->LoadData(corrupt));
    EXPECT_TRUE(loaded->LoadData(good));
    NaviQueryFilterPtr filter = new PlainFilter();
    NaviPath           path;
    EXPECT_EQ(loaded->QueryPath({-15.f, 0.f, 0.f}, {15.f, 0.f, 0.f}, filter, {}, path), NaviQueryResult::SUCCESS);
    EXPECT_FALSE(loaded->AddTile(corrupt.tiles.front()));
}

TEST_F(RecastNavigationTest, IncompleteProviderAndInvalidSetupFailExplicitly)
{
    provider.complete     = false;
    const auto incomplete = Build();
    EXPECT_FALSE(incomplete->HasSucceeded());
    EXPECT_FALSE(incomplete->GetError().empty());
    provider.complete = true;
    mesh->SetResolution({0.f, .2f, 10.f});
    const auto invalid = Build();
    EXPECT_FALSE(invalid->HasSucceeded());
    EXPECT_FALSE(invalid->GetError().empty());
    CounterPtr<NaviMeshGenerator> noWorld = new RecastNaviMeshGenerator();
    noWorld->Setup({});
    noWorld->StartAsync();
    TaskExecutor::Get()->WaitForAll();
    EXPECT_FALSE(noWorld->HasSucceeded());
    EXPECT_FALSE(noWorld->GetError().empty());
}

TEST_F(RecastNavigationTest, StreamingOwnsPayloadAndUsesBoundsOrigin)
{
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    {
        NaviMeshData data;
        generator->CollectTiles(data);
        ASSERT_TRUE(system->SetupStreaming(data));
    }
    ASSERT_TRUE(system->SetStreamingRadii(12.f, 20.f));
    system->SetStreamingFocus({-15.f, 0.f, -5.f});
    system->SetStreamingEnabled(true);
    static_cast<IWorldSubSystem *>(system)->Tick(0.f);
    EXPECT_GT(system->GetLoadedTileCount(), 0u);
    NaviPath path;
    EXPECT_EQ(Query({-17.f, 0.f, -5.f}, {-13.f, 0.f, -5.f}, path), NaviQueryResult::SUCCESS);
}

TEST_F(RecastNavigationTest, InvalidFilterCostsAndFlagsReturnFailure)
{
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    NaviQueryFilterPtr filter = new PlainFilter();
    NaviPath           path;
    filter->SetIncludeFlags(0);
    EXPECT_EQ(mesh->QueryPath({-15.f, 0.f, 0.f}, {15.f, 0.f, 0.f}, filter, {}, path), NaviQueryResult::FAILED);
    filter->SetIncludeFlags(0xffff);
    filter->SetAreaCost(0, std::numeric_limits<float>::quiet_NaN());
    EXPECT_EQ(mesh->QueryPath({-15.f, 0.f, 0.f}, {15.f, 0.f, 0.f}, filter, {}, path), NaviQueryResult::FAILED);
}

TEST_F(RecastNavigationTest, RemovingMissingCoordinatesIsIdempotentOnAnInitializedMesh)
{
    CounterPtr<NaviMesh> uninitialized = new RecastNaviMesh();
    EXPECT_FALSE(uninitialized->RemoveTile({0, 0}));
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    EXPECT_TRUE(mesh->RemoveTile({99, 99}));
    EXPECT_TRUE(mesh->RemoveTile({99, 99}));
    EXPECT_TRUE(mesh->RemoveTile({0, 0}));
    EXPECT_TRUE(mesh->RemoveTile({0, 0}));
}

TEST_F(RecastNavigationTest, StreamingRecoversAfterTheFirstLayerFailsWithoutLeavingATile)
{
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    NaviMeshData data;
    generator->CollectTiles(data);
    ASSERT_FALSE(data.tiles.empty());
    const auto &tile = data.tiles.front();
    const float x    = data.params.bounds.min.x + (static_cast<float>(tile.tx) + .5f) * data.params.resolution.tileSize;
    const float z    = data.params.bounds.min.z + (static_cast<float>(tile.ty) + .5f) * data.params.resolution.tileSize;
    ASSERT_TRUE(system->SetupStreaming(data));
    ASSERT_TRUE(system->SetStreamingRadii(1.f, 2.f));
    system->SetLoadBudget(1);
    system->SetStreamingFocus({x, 0.f, z});
    system->SetStreamingEnabled(true);
    ASSERT_TRUE(CompressionManager::Get()->SetEnabled(CompressionMethod::LZ4, false));
    static_cast<IWorldSubSystem *>(system)->Tick(0.f);
    EXPECT_EQ(system->GetLoadedTileCount(), 0u);
    EXPECT_EQ(system->GetPendingLoadCount(), 1u);
    ASSERT_TRUE(CompressionManager::Get()->SetEnabled(CompressionMethod::LZ4, true));
    static_cast<IWorldSubSystem *>(system)->Tick(0.f);
    EXPECT_EQ(system->GetLoadedTileCount(), 1u);
    EXPECT_EQ(system->GetPendingLoadCount(), 0u);
    NaviPath path;
    EXPECT_EQ(Query({x - 1.f, 0.f, z}, {x + 1.f, 0.f, z}, path), NaviQueryResult::SUCCESS);
}

TEST_F(RecastNavigationTest, ASecondReaderCompletesWhileTheFirstReaderIsHeld)
{
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    CounterPtr<BlockingFilter> filter       = new BlockingFilter();
    auto                       entered      = filter->GetEnteredFuture();
    auto                       first        = std::async(std::launch::async, [mesh = mesh, filter] {
        NaviPath path;
        return mesh->QueryPath({-15.f, 0.f, 0.f}, {15.f, 0.f, 0.f}, filter, {}, path);
    });
    const auto                 firstEntered = entered.wait_for(std::chrono::seconds(5));
    if (firstEntered != std::future_status::ready) {
        filter->Release();
        first.wait();
        FAIL() << "The first reader did not reach its held read section";
        return;
    }

    auto second = std::async(std::launch::async, [mesh = mesh] {
        NaviQueryFilterPtr otherFilter = new PlainFilter();
        NaviPath           path;
        return mesh->QueryPath({15.f, 0.f, 5.f}, {-15.f, 0.f, 5.f}, otherFilter, {}, path);
    });
    // This timeout bounds a deadlock; completion is required before releasing the first reader.
    const bool secondFinished = second.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    filter->Release();
    EXPECT_EQ(first.get(), NaviQueryResult::SUCCESS);
    EXPECT_EQ(second.get(), NaviQueryResult::SUCCESS);
    EXPECT_TRUE(secondFinished);
}

TEST_F(RecastNavigationTest, ConcurrentQueriesKeepTheirSearchResultsIndependent)
{
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    std::latch                       start(1);
    std::array<std::future<bool>, 4> readers;
    for (size_t worker = 0; worker < readers.size(); ++worker) {
        readers[worker] = std::async(std::launch::async, [mesh = mesh, &start, worker] {
            NaviQueryFilterPtr filter = new PlainFilter();
            const float        z      = -6.f + static_cast<float>(worker) * 4.f;
            start.wait();
            for (uint32_t repeat = 0; repeat < 64; ++repeat) {
                const float direction = repeat % 2 == 0 ? 1.f : -1.f;
                NaviPath    path;
                if (mesh->QueryPath({-15.f * direction, 0.f, z}, {15.f * direction, 0.f, z}, filter, {}, path) != NaviQueryResult::SUCCESS ||
                    path.points.size() < 2 || path.flags.size() != path.points.size() || std::abs(path.points.front().x + 15.f * direction) > .1f ||
                    std::abs(path.points.back().x - 15.f * direction) > .1f || std::abs(path.points.front().z - z) > .1f ||
                    std::abs(path.points.back().z - z) > .1f) {
                    return false;
                }
            }
            return true;
        });
    }
    start.count_down();
    for (auto &reader : readers) {
        EXPECT_TRUE(reader.get());
    }
}

TEST_F(RecastNavigationTest, ConcurrentQueriesSurviveUnrelatedTileReplacement)
{
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    NaviMeshData data;
    generator->CollectTiles(data);
    std::vector<NaviMeshTilePayload> layers;
    for (const auto &tile : data.tiles) {
        if (tile.tx == 0 && tile.ty == 0) {
            layers.push_back(tile);
        }
    }
    ASSERT_FALSE(layers.empty());
    std::latch                       start(1);
    std::array<std::future<bool>, 4> readers;
    for (auto &reader : readers) {
        reader = std::async(std::launch::async, [mesh = mesh, &start] {
            NaviQueryFilterPtr filter = new PlainFilter();
            start.wait();
            for (uint32_t repeat = 0; repeat < 64; ++repeat) {
                NaviPath path;
                if (mesh->QueryPath({5.f, 0.f, 5.f}, {15.f, 0.f, 5.f}, filter, {}, path) != NaviQueryResult::SUCCESS || path.points.size() < 2 ||
                    std::abs(path.points.front().x - 5.f) > .1f || std::abs(path.points.back().x - 15.f) > .1f) {
                    return false;
                }
            }
            return true;
        });
    }
    auto writer = std::async(std::launch::async, [mesh = mesh, &start, &layers] {
        start.wait();
        for (uint32_t repeat = 0; repeat < 32; ++repeat) {
            if (!mesh->RemoveTile({0, 0})) {
                return false;
            }
            for (const auto &layer : layers) {
                if (!mesh->AddTile(layer)) {
                    return false;
                }
            }
        }
        return true;
    });
    start.count_down();
    for (auto &reader : readers) {
        EXPECT_TRUE(reader.get());
    }
    EXPECT_TRUE(writer.get());
}

TEST_F(RecastNavigationTest, NonPowerOfTwoTileSizeDoesNotTruncateAndRoundTrips)
{
    mesh->SetResolution({0.3f, 0.25f, 10.f}); // 10.0 / 0.3 = 33.333... -> 33 exact voxels
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();

    NaviMeshData data;
    generator->CollectTiles(data);
    EXPECT_EQ(data.params.tileVoxels, 33);
    ASSERT_FALSE(data.tiles.empty());

    CounterPtr<NaviMesh> reloaded = new RecastNaviMesh();
    ASSERT_TRUE(reloaded->LoadData(data));
    NaviQueryFilterPtr filter = new RecastQueryFilter();
    NaviPath           path;
    EXPECT_EQ(reloaded->QueryPath({-15.f, 0.f, 0.f}, {15.f, 0.f, 0.f}, filter, {}, path), NaviQueryResult::SUCCESS);
}

TEST_F(RecastNavigationTest, FailedIncrementalApplyBuildRestoresPriorTiles)
{
    const auto initial = Build();
    ASSERT_TRUE(initial->HasSucceeded()) << initial->GetError();
    NaviMeshData data;
    initial->CollectTiles(data);

    NaviMeshData corrupt;
    corrupt.mode   = NaviMeshExportMode::Tiled;
    corrupt.params = data.params;
    corrupt.tiles.push_back(NaviMeshTilePayload{0, 0, 0, {0xff, 0x00, 0x01, 0x02}});

    EXPECT_FALSE(mesh->ApplyBuild(corrupt, {{0, 0}}));
    // Prior tile (0,0) covering [-20,-10]x[-10,0] must remain intact and queryable.
    NaviPath path;
    EXPECT_EQ(Query({-15.f, 0.f, -5.f}, {15.f, 0.f, -5.f}, path), NaviQueryResult::SUCCESS);
}

TEST_F(RecastNavigationTest, ExtendedSpatialQueriesAndPartialPaths)
{
    provider.planes      = {{-20.f, -5.f, -10.f, 10.f, 0.f}, {5.f, 20.f, -10.f, 10.f, 0.f}};
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();

    NaviQueryFilterPtr filter = new RecastQueryFilter();

    NaviPointHit nearest;
    ASSERT_EQ(mesh->FindNearestPoint({-12.f, 3.f, 2.f}, {5.f, 5.f, 5.f}, filter, nearest), NaviQueryResult::SUCCESS);
    EXPECT_TRUE(nearest.valid);
    EXPECT_NE(nearest.polyRef, 0u);
    EXPECT_NEAR(nearest.point.x, -12.f, 0.25f);
    EXPECT_NEAR(nearest.point.y, 0.f, 0.5f);

    // Raycast unobstructed within left island.
    NaviRaycastHit clearHit;
    ASSERT_EQ(mesh->Raycast({-15.f, 0.f, 0.f}, {-8.f, 0.f, 0.f}, {2.f, 2.f, 2.f}, filter, clearHit), NaviQueryResult::SUCCESS);
    EXPECT_FALSE(clearHit.hit);
    EXPECT_FLOAT_EQ(clearHit.t, 1.f);

    // Raycast hitting the cliff edge at x = -5.
    NaviRaycastHit edgeHit;
    ASSERT_EQ(mesh->Raycast({-15.f, 0.f, 0.f}, {10.f, 0.f, 0.f}, {2.f, 2.f, 2.f}, filter, edgeHit), NaviQueryResult::SUCCESS);
    EXPECT_TRUE(edgeHit.hit);
    EXPECT_LT(edgeHit.t, 1.f);
    EXPECT_LT(edgeHit.hitPoint.x, -4.f);

    NaviPointHit rnd;
    ASSERT_EQ(mesh->FindRandomPoint(filter, rnd), NaviQueryResult::SUCCESS);
    EXPECT_TRUE(rnd.valid);

    NaviPointHit circleRnd;
    ASSERT_EQ(mesh->FindRandomPointAroundCircle({-12.f, 0.f, 0.f}, 3.f, {2.f, 2.f, 2.f}, filter, circleRnd), NaviQueryResult::SUCCESS);
    EXPECT_TRUE(circleRnd.valid);

    // Partial path across disconnected islands succeeds only when allowPartialPath == true.
    NaviPathQueryParam partialParam;
    partialParam.allowPartialPath = true;
    NaviPath partialPath;
    ASSERT_EQ(mesh->QueryPath({-15.f, 0.f, 0.f}, {15.f, 0.f, 0.f}, filter, partialParam, partialPath), NaviQueryResult::SUCCESS);
    EXPECT_TRUE(partialPath.partial);
    EXPECT_FALSE(partialPath.points.empty());
}

TEST_F(RecastNavigationTest, DynamicObstaclesCarveAndRestorePath)
{
    // Narrow corridor: x in [-15, 15], z in [-2, 2].
    provider.planes      = {{-15.f, 15.f, -2.f, 2.f, 0.f}};
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();

    NaviQueryFilterPtr filter = new RecastQueryFilter();
    NaviPath           path;
    ASSERT_EQ(mesh->QueryPath({-12.f, 0.f, 0.f}, {12.f, 0.f, 0.f}, filter, {}, path), NaviQueryResult::SUCCESS);

    const uint64_t       revBefore = mesh->GetRevision();
    const NaviObstacleId obsId     = mesh->AddBoxObstacle({0.f, 0.f, 0.f}, {1.5f, 2.f, 3.f}, 0.f);
    ASSERT_NE(obsId, INVALID_NAVI_OBSTACLE);
    ASSERT_TRUE(mesh->UpdateObstacles(16));
    EXPECT_GT(mesh->GetRevision(), revBefore);
    EXPECT_EQ(mesh->GetObstacleCount(), 1u);

    // Corridor should now be blocked.
    EXPECT_EQ(mesh->QueryPath({-12.f, 0.f, 0.f}, {12.f, 0.f, 0.f}, filter, {}, path), NaviQueryResult::FAILED);

    // Remove obstacle -> corridor opens again.
    ASSERT_TRUE(mesh->RemoveObstacle(obsId));
    ASSERT_TRUE(mesh->UpdateObstacles(16));
    EXPECT_EQ(mesh->GetObstacleCount(), 0u);
    EXPECT_EQ(mesh->QueryPath({-12.f, 0.f, 0.f}, {12.f, 0.f, 0.f}, filter, {}, path), NaviQueryResult::SUCCESS);
}

TEST_F(RecastNavigationTest, ModifierVolumeBlocksAndMarksAreaFlags)
{
    provider.planes = {{-15.f, 15.f, -6.f, 6.f, 0.f}};
    // Mark central band x in [-2, 2], z in [-6, 6] as Water.
    const NaviModifierId waterId = system->AddModifierVolume({AABB{{-2.f, -1.f, -6.f}, {2.f, 2.f, 6.f}}, NaviAreaType::Water});
    ASSERT_NE(waterId, INVALID_NAVI_MODIFIER);

    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();

    // Filter allowing Swim traverses water.
    NaviQueryFilterPtr swimFilter = new RecastQueryFilter();
    swimFilter->SetIncludeFlags(NAVI_FLAG_WALK | NAVI_FLAG_SWIM);
    NaviPath path;
    EXPECT_EQ(mesh->QueryPath({-10.f, 0.f, 0.f}, {10.f, 0.f, 0.f}, swimFilter, {}, path), NaviQueryResult::SUCCESS);

    // Filter excluding Swim cannot cross the water band.
    NaviQueryFilterPtr walkOnlyFilter = new RecastQueryFilter();
    walkOnlyFilter->SetIncludeFlags(NAVI_FLAG_WALK);
    walkOnlyFilter->SetExcludeFlags(NAVI_FLAG_SWIM);
    EXPECT_EQ(mesh->QueryPath({-10.f, 0.f, 0.f}, {10.f, 0.f, 0.f}, walkOnlyFilter, {}, path), NaviQueryResult::FAILED);

    // Replace with Blocked volume -> fails even with NAVI_FLAG_ALL.
    ASSERT_TRUE(system->UpdateModifierVolume(waterId, {AABB{{-2.f, -1.f, -6.f}, {2.f, 2.f, 6.f}}, NaviAreaType::Blocked}));
    const auto blockedGen = Build();
    ASSERT_TRUE(blockedGen->HasSucceeded()) << blockedGen->GetError();
    EXPECT_EQ(mesh->QueryPath({-10.f, 0.f, 0.f}, {10.f, 0.f, 0.f}, swimFilter, {}, path), NaviQueryResult::FAILED);
}

TEST_F(RecastNavigationTest, OffMeshLinkBridgesDisconnectedIslands)
{
    provider.planes = {{-20.f, -3.f, -8.f, 8.f, 0.f}, {3.f, 20.f, -8.f, 8.f, 0.f}};
    NaviOffMeshLink jumpLink;
    jumpLink.start         = {-5.f, 0.f, 0.f};
    jumpLink.end           = {5.f, 0.f, 0.f};
    jumpLink.radius        = 1.2f;
    jumpLink.bidirectional = true;
    jumpLink.area          = NaviAreaType::Jump;
    jumpLink.flags         = NAVI_FLAG_JUMP;
    ASSERT_NE(system->AddOffMeshLink(jumpLink), INVALID_NAVI_OFFMESH_LINK);

    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();

    NaviQueryFilterPtr jumpFilter = new RecastQueryFilter();
    jumpFilter->SetIncludeFlags(NAVI_FLAG_WALK | NAVI_FLAG_JUMP);
    NaviPath path;
    ASSERT_EQ(mesh->QueryPath({-12.f, 0.f, 0.f}, {12.f, 0.f, 0.f}, jumpFilter, {}, path), NaviQueryResult::SUCCESS);
    EXPECT_GE(path.points.size(), 2u);

    // Excluding Jump flag prevents crossing the gap.
    NaviQueryFilterPtr noJump = new RecastQueryFilter();
    noJump->SetIncludeFlags(NAVI_FLAG_WALK);
    noJump->SetExcludeFlags(NAVI_FLAG_JUMP);
    EXPECT_EQ(mesh->QueryPath({-12.f, 0.f, 0.f}, {12.f, 0.f, 0.f}, noJump, {}, path), NaviQueryResult::FAILED);

    // Persisted NaviMeshData carries off-mesh links and reloads with link intact.
    NaviMeshData exported;
    generator->CollectTiles(exported);
    EXPECT_EQ(exported.offMeshLinks.size(), 1u);
    CounterPtr<NaviMesh> loaded = new RecastNaviMesh();
    ASSERT_TRUE(loaded->LoadData(exported));
    EXPECT_EQ(loaded->QueryPath({-12.f, 0.f, 0.f}, {12.f, 0.f, 0.f}, jumpFilter, {}, path), NaviQueryResult::SUCCESS);
}

TEST_F(RecastNavigationTest, DetourCrowdAndNavAgentComponentMoveAndAvoid)
{
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    system->OnNavMeshChanged();

    auto *crowd = system->GetCrowd();
    ASSERT_NE(crowd, nullptr);
    ASSERT_TRUE(crowd->IsInitialized());

    // Create two actors with NavAgentComponent walking directly toward each other.
    auto *actorA = world->CreateActor("AgentA");
    auto *tcA    = actorA->GetComponent<TransformComponent>();
    ASSERT_NE(tcA, nullptr);
    tcA->SetWorldTranslation({-10.f, 0.f, 0.f});
    auto *agentA = actorA->AddComponent<NavAgentComponent>();
    ASSERT_NE(agentA, nullptr);

    auto *actorB = world->CreateActor("AgentB");
    auto *tcB    = actorB->GetComponent<TransformComponent>();
    ASSERT_NE(tcB, nullptr);
    tcB->SetWorldTranslation({10.f, 0.f, 0.f});
    auto *agentB = actorB->AddComponent<NavAgentComponent>();
    ASSERT_NE(agentB, nullptr);

    ASSERT_TRUE(agentA->SetMoveTarget({10.f, 0.f, 0.f}));
    ASSERT_TRUE(agentB->SetMoveTarget({-10.f, 0.f, 0.f}));
    EXPECT_EQ(crowd->GetActiveAgentCount(), 2u);

    // Step simulation for 3 seconds (60 ticks at 0.05s).
    for (int step = 0; step < 60; ++step) {
        world->Tick(0.05f);
    }

    const Vector3 posA = tcA->GetWorldTransform().translation;
    const Vector3 posB = tcB->GetWorldTransform().translation;
    EXPECT_GT(posA.x, -5.f); // Moved significantly toward +10
    EXPECT_LT(posB.x, 5.f);  // Moved significantly toward -10
    const float dist = std::sqrt((posA.x - posB.x) * (posA.x - posB.x) + (posA.z - posB.z) * (posA.z - posB.z));
    EXPECT_GT(dist, 0.5f);   // Local avoidance prevents overlapping
}

TEST_F(RecastNavigationTest, InspectorDataChangesCrowdResetGenerationAndObstacleMeshRebuildSyncCorrectly)
{
    const auto generator = Build();
    ASSERT_TRUE(generator->HasSucceeded()) << generator->GetError();
    system->OnNavMeshChanged();

    // 1) Inspector ApplyPersistentData triggers OnDataChanged() on NavObstacleComponent and NavAgentComponent.
    auto *obsActor = world->CreateActor("InspectorObstacle");
    auto *obsComp  = obsActor->AddComponent<NavObstacleComponent>();
    ASSERT_NE(obsComp, nullptr);
    ASSERT_NE(obsComp->GetObstacleId(), INVALID_NAVI_OBSTACLE);
    const NaviObstacleId firstObsId = obsComp->GetObstacleId();

    NavObstacleData editedObs = obsComp->GetObstacleData();
    editedObs.radius          = 2.25f;
    std::string applyError;
    ASSERT_TRUE(obsComp->ApplyPersistentData(&editedObs, applyError, "radius")) << applyError;
    world->Tick(0.05f);
    EXPECT_NE(obsComp->GetObstacleId(), INVALID_NAVI_OBSTACLE);
    EXPECT_NE(obsComp->GetObstacleId(), firstObsId);

    // 2) Rebuilding the NavMesh bumps meshGeneration; NavObstacleComponent must recreate its dynamic obstacle.
    const auto rebuilt = Build();
    ASSERT_TRUE(rebuilt->HasSucceeded()) << rebuilt->GetError();
    EXPECT_EQ(mesh->GetObstacleCount(), 0u);
    world->Tick(0.05f);
    EXPECT_EQ(mesh->GetObstacleCount(), 1u);
    EXPECT_NE(obsComp->GetObstacleId(), INVALID_NAVI_OBSTACLE);

    // 3) Single-tile obstacle UpdateObstacles bumps revision once when upToDate==true on first step, then stays steady.
    const NaviObstacleId directObs = mesh->AddCylinderObstacle({0.f, 0.f, 0.f}, 0.5f, 2.f);
    ASSERT_NE(directObs, INVALID_NAVI_OBSTACLE);
    const uint64_t revBeforeUpdate = mesh->GetRevision();
    ASSERT_TRUE(mesh->UpdateObstacles(8));
    const uint64_t revAfterUpdate = mesh->GetRevision();
    EXPECT_GT(revAfterUpdate, revBeforeUpdate);
    ASSERT_TRUE(mesh->UpdateObstacles(8));
    EXPECT_EQ(mesh->GetRevision(), revAfterUpdate);
    ASSERT_TRUE(mesh->RemoveObstacle(directObs));
    ASSERT_TRUE(mesh->UpdateObstacles(8));

    // 4) Crowd reset bumps generation; two NavAgentComponents never alias slot 0 after reset.
    auto *actorA = world->CreateActor("GenAgentA");
    auto *actorB = world->CreateActor("GenAgentB");
    actorA->GetComponent<TransformComponent>()->SetWorldTranslation({-6.f, 0.f, 0.f});
    actorB->GetComponent<TransformComponent>()->SetWorldTranslation({6.f, 0.f, 0.f});
    auto *agentA = actorA->AddComponent<NavAgentComponent>();
    auto *agentB = actorB->AddComponent<NavAgentComponent>();
    ASSERT_NE(agentA, nullptr);
    ASSERT_NE(agentB, nullptr);
    const uint64_t genBefore = system->GetCrowd()->GetGeneration();

    // Incremental tile notification preserves crowd and generation.
    system->OnNavMeshTilesChanged();
    EXPECT_EQ(system->GetCrowd()->GetGeneration(), genBefore);
    EXPECT_EQ(system->GetCrowd()->GetActiveAgentCount(), 2u);

    // Full navmesh reset bumps crowd generation and both agents re-register cleanly with distinct IDs.
    system->OnNavMeshChanged();
    EXPECT_GT(system->GetCrowd()->GetGeneration(), genBefore);
    world->Tick(0.05f);
    EXPECT_EQ(system->GetCrowd()->GetActiveAgentCount(), 2u);
    EXPECT_NE(agentA->GetCrowdAgentId(), INVALID_CROWD_AGENT);
    EXPECT_NE(agentB->GetCrowdAgentId(), INVALID_CROWD_AGENT);
    EXPECT_NE(agentA->GetCrowdAgentId(), agentB->GetCrowdAgentId());
}
