//
// Created on 2026/09/23.
//

#include <navigation/terrain/TerrainNavRebuild.h>

#include <navigation/INavigationSystem.h>
#include <navigation/NaviMeshFactory.h>
#include <navigation/terrain/TerrainNavigationBridge.h>

#include <terrain/TerrainQuery.h>
#include <terrain/TerrainSystemInterface.h>

#include <core/async/Task.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

using namespace sky;
using namespace sky::ai;
using namespace sky::terrain;

namespace {

    class FakeField : public ITerrainField {
    public:
        explicit FakeField(const TerrainMeta &inMeta) : meta(inMeta)
        {
        }

        const TerrainMeta &GetMeta() const override
        {
            return meta;
        }
        uint32_t GetLoadedTileCount() const override
        {
            return 0;
        }
        bool GetTileHeights(const TerrainTileCoord &, const float *&, uint32_t &) const override
        {
            return false;
        }
        bool QueryHeight(const Vector3 &, float &) const override
        {
            return false;
        }
        bool QueryNormal(const Vector3 &, Vector3 &) const override
        {
            return false;
        }
        bool QuerySplatWeights(const Vector3 &, Vector4 &) const override
        {
            return false;
        }
        bool Raycast(const Vector3 &, const Vector3 &, float, TerrainRaycastHit &) const override
        {
            return false;
        }

    private:
        TerrainMeta meta;
    };

    class FakeTerrainSystem : public ITerrainSystem {
    public:
        FakeTerrainSystem()
        {
            meta.tileSize   = 16;
            meta.resolution = 1.f;
            field           = std::make_unique<FakeField>(meta);
        }

        bool coverage = true;

        const ITerrainField &GetField() const override
        {
            return *field;
        }
        const TerrainMeta &GetMeta() const override
        {
            return meta;
        }
        const TerrainTileManifest &GetManifest() const override
        {
            return manifest;
        }
        uint32_t GetLoadedTileCount() const override
        {
            return 0;
        }
        bool SampleRegionLod0(const AABB &bounds, ITerrainRegionSink &) const override
        {
            sampledBounds.push_back(bounds);
            return coverage;
        }
        mutable std::vector<AABB> sampledBounds;
        bool ConsumeResidencyDelta(std::vector<TerrainTileLodRef> &, std::vector<TerrainTileLodRef> &) override
        {
            return false;
        }

        void AddChangeListener(ITerrainChangeListener *listener) override
        {
            if (listener != nullptr) {
                listeners.push_back(listener);
            }
        }
        void RemoveChangeListener(ITerrainChangeListener *listener) override
        {
            listeners.erase(std::remove(listeners.begin(), listeners.end(), listener), listeners.end());
        }
        void NotifyTilesChanged(const std::vector<TerrainTileCoord> &coords) override
        {
            for (auto *listener : listeners) {
                listener->OnTerrainTilesChanged(coords);
            }
        }

    private:
        TerrainMeta                           meta;
        TerrainTileManifest                   manifest;
        std::unique_ptr<FakeField>            field;
        std::vector<ITerrainChangeListener *> listeners;
    };

    class FakeGenerator : public NaviMeshGenerator {
    public:
        void Setup(const WorldPtr &) override
        {
        }
        bool HasSucceeded() const override
        {
            return success;
        }
        bool             success = true;
        std::string_view GetError() const override
        {
            return {};
        }
        NaviMeshBuildParams GetBuildParams() const override
        {
            return params;
        }
        void CollectTiles(NaviMeshData &) const override
        {
        }

    protected:
        bool DoWork() override
        {
            return true;
        }

    private:
        NaviMeshBuildParams params;
    };

    struct NavigationLifetime {
        bool     destroyed              = false;
        uint32_t removals               = 0;
        size_t   providersAtDestruction = 0;
        uint32_t navMeshChangedCalls    = 0;
    };

    class TrackingNavigationSystem final : public INavigationSystem {
    public:
        explicit TrackingNavigationSystem(NavigationLifetime &value) : lifetime(value)
        {
        }
        ~TrackingNavigationSystem() override
        {
            lifetime.providersAtDestruction = providers.size();
            lifetime.destroyed              = true;
        }
        const CounterPtr<NaviMesh> &GetNaviMesh() const override
        {
            return mesh;
        }
        void OnNavMeshChanged() override
        {
            ++lifetime.navMeshChangedCalls;
        }
        bool SetupStreaming(const NaviMeshData &) override
        {
            return false;
        }
        void SetStreamingEnabled(bool) override
        {
        }
        void SetStreamingFocus(const Vector3 &) override
        {
        }
        bool SetStreamingRadii(float, float) override
        {
            return false;
        }
        void SetLoadBudget(uint32_t) override
        {
        }
        uint32_t GetLoadedTileCount() const override
        {
            return 0;
        }
        uint32_t GetPendingLoadCount() const override
        {
            return 0;
        }
        void AddGeometryProvider(INaviGeometryProvider *provider) override
        {
            providers.push_back(provider);
        }
        void RemoveGeometryProvider(INaviGeometryProvider *provider) override
        {
            ++lifetime.removals;
            std::erase(providers, provider);
        }
        const std::vector<INaviGeometryProvider *> &GetGeometryProviders() const override
        {
            return providers;
        }
        NaviPathQueryTaskPtr RequestPath(const Vector3 &, const Vector3 &, const NaviQueryFilterPtr &) override
        {
            return nullptr;
        }
        void CancelPath(const NaviPathQueryTaskPtr &) override
        {
        }
        void SetQueryBudget(uint32_t) override
        {
        }
        uint32_t GetActiveQueryCount() const override
        {
            return 0;
        }

    private:
        NavigationLifetime                  &lifetime;
        CounterPtr<NaviMesh>                 mesh;
        std::vector<INaviGeometryProvider *> providers;
    };

    class FakeFactory : public NaviMeshFactory::Impl {
    public:
        NaviMesh *CreateNaviMesh() override
        {
            return nullptr;
        }
        NaviMeshGenerator *CreateGenerator() override
        {
            // Retain ownership so the raw pointer stays valid after the async build releases its reference.
            lastGeneratorHolder    = new FakeGenerator();
            lastGenerator          = lastGeneratorHolder.Get();
            lastGenerator->success = succeeds;
            ++created;
            return lastGeneratorHolder.Get();
        }
        NaviQueryFilter *CreateQueryFilter() override
        {
            return nullptr;
        }

        bool                      succeeds      = true;
        uint32_t                  created       = 0;
        FakeGenerator            *lastGenerator = nullptr;
        CounterPtr<FakeGenerator> lastGeneratorHolder;
    };

    NaviMeshBuildParams MakeNavParams()
    {
        NaviMeshBuildParams params;
        params.resolution.tileSize = 10.f;
        params.bounds              = AABB(Vector3(0.f, -100.f, 0.f), Vector3(1000.f, 100.f, 1000.f));
        return params;
    }

} // namespace

TEST(TerrainNavRebuildTest, RebuildsMappedTiles)
{
    FakeTerrainSystem terrain;
    auto             *factory = new FakeFactory();
    NaviMeshFactory::Get()->Register(factory);

    TerrainNavRebuildCoordinator coordinator;
    coordinator.Setup(&terrain, MakeNavParams(), nullptr);

    // 16m terrain tile -> 2x2 nav tiles (10m) -> 4 tiles.
    terrain.NotifyTilesChanged({{0, 0}});
    EXPECT_EQ(coordinator.GetPendingCount(), 4u);

    const uint32_t built = coordinator.Update();
    TaskExecutor::Get()->WaitForAll();
    EXPECT_EQ(built, 4u);
    EXPECT_EQ(coordinator.GetPendingCount(), 0u);

    ASSERT_EQ(coordinator.GetLastBuiltTiles().size(), 4u);
    EXPECT_EQ(coordinator.GetLastBuiltTiles()[0].x, 0);
    EXPECT_EQ(coordinator.GetLastBuiltTiles()[0].y, 0);
    EXPECT_EQ(coordinator.GetLastBuiltTiles()[3].x, 1);
    EXPECT_EQ(coordinator.GetLastBuiltTiles()[3].y, 1);

    ASSERT_NE(factory->lastGenerator, nullptr);
    EXPECT_EQ(factory->lastGenerator->GetRebuildTiles().size(), 4u);
    EXPECT_EQ(factory->lastGenerator->GetExportMode(), NaviMeshExportMode::Tiled);

    coordinator.Shutdown();
    NaviMeshFactory::Get()->UnRegister();
}

TEST(TerrainNavRebuildTest, DefersWhenLod0Missing)
{
    FakeTerrainSystem terrain;
    terrain.coverage = false;

    auto *factory = new FakeFactory();
    NaviMeshFactory::Get()->Register(factory);

    TerrainNavRebuildCoordinator coordinator;
    coordinator.Setup(&terrain, MakeNavParams(), nullptr);

    terrain.NotifyTilesChanged({{0, 0}});
    EXPECT_EQ(coordinator.Update(), 0u);
    EXPECT_EQ(coordinator.GetPendingCount(), 4u); // still queued

    terrain.coverage = true;
    EXPECT_EQ(coordinator.Update(), 4u);
    TaskExecutor::Get()->WaitForAll();
    EXPECT_EQ(coordinator.GetPendingCount(), 0u);

    coordinator.Shutdown();
    NaviMeshFactory::Get()->UnRegister();
}

TEST(TerrainNavRebuildTest, DeterministicOrder)
{
    FakeTerrainSystem terrain;
    auto             *factory = new FakeFactory();
    NaviMeshFactory::Get()->Register(factory);

    TerrainNavRebuildCoordinator coordinator;
    coordinator.Setup(&terrain, MakeNavParams(), nullptr);

    terrain.NotifyTilesChanged({{1, 0}, {0, 0}, {0, 1}});
    coordinator.Update();
    TaskExecutor::Get()->WaitForAll();

    const auto first = coordinator.GetLastBuiltTiles();
    // Sorted ascending by (x, y).
    for (size_t i = 1; i < first.size(); ++i) {
        const bool ordered = first[i - 1].x < first[i].x || (first[i - 1].x == first[i].x && first[i - 1].y <= first[i].y);
        EXPECT_TRUE(ordered);
    }

    coordinator.Shutdown();
    NaviMeshFactory::Get()->UnRegister();
}

TEST(TerrainNavRebuildTest, FailedBuildRetriesAndKeepsChangesArrivingDuringTheBuild)
{
    FakeTerrainSystem terrain;
    auto             *factory = new FakeFactory();
    factory->succeeds         = false;
    ASSERT_TRUE(NaviMeshFactory::Get()->Register(factory));
    TerrainNavRebuildCoordinator coordinator;
    coordinator.Setup(&terrain, MakeNavParams(), nullptr);
    terrain.NotifyTilesChanged({{0, 0}});
    EXPECT_EQ(coordinator.Update(), 4u);
    terrain.NotifyTilesChanged({{0, 0}});
    EXPECT_EQ(coordinator.GetPendingCount(), 4u);
    TaskExecutor::Get()->WaitForAll();
    factory->succeeds = true;
    EXPECT_EQ(coordinator.Update(), 4u);
    TaskExecutor::Get()->WaitForAll();
    EXPECT_EQ(factory->created, 2u);
    EXPECT_EQ(coordinator.Update(), 0u);
    coordinator.Shutdown();
    NaviMeshFactory::Get()->UnRegister();
}

TEST(TerrainNavRebuildTest, BridgeUnregistersProviderBeforeReleasingItsLastWorldReference)
{
    FakeTerrainSystem  terrain;
    NavigationLifetime lifetime;
    WorldPtr           world      = World::CreateWorld();
    auto              *navigation = new TrackingNavigationSystem(lifetime);
    world->AddSubSystem(Name(INavigationSystem::NAME.data()), navigation);

    TerrainNavigationBridge bridge;
    bridge.Setup(world, &terrain, MakeNavParams());
    ASSERT_EQ(navigation->GetGeometryProviders().size(), 1u);
    world = nullptr;
    EXPECT_FALSE(lifetime.destroyed);

    bridge.Shutdown();
    EXPECT_TRUE(lifetime.destroyed);
    EXPECT_EQ(lifetime.providersAtDestruction, 0u);
    EXPECT_EQ(lifetime.removals, 1u);

    bridge.Shutdown();
    EXPECT_EQ(lifetime.removals, 1u);
}

TEST(TerrainNavRebuildTest, BorderMarginAndExponentialBackoffAndNavMeshNotification)
{
    FakeTerrainSystem  terrain;
    NavigationLifetime lifetime;
    WorldPtr           world      = World::CreateWorld();
    auto              *navigation = new TrackingNavigationSystem(lifetime);
    world->AddSubSystem(Name(INavigationSystem::NAME.data()), navigation);

    auto *factory     = new FakeFactory();
    factory->succeeds = false;
    ASSERT_TRUE(NaviMeshFactory::Get()->Register(factory));

    NaviMeshBuildParams params = MakeNavParams();
    params.resolution.cellSize = 0.5f;
    params.borderSize          = 4; // 2.0m border margin

    TerrainNavRebuildCoordinator coordinator;
    coordinator.Setup(&terrain, params, world);

    // Terrain tile (1, 1) covers [16, 32] -> nav tiles (1..3, 1..3).
    // First probed nav tile (1, 1) covers [10, 20]x[10, 20]; with 2.0m border margin, probe covers [8, 22]x[8, 22].
    terrain.NotifyTilesChanged({{1, 1}});
    EXPECT_GT(coordinator.Update(), 0u);
    ASSERT_FALSE(terrain.sampledBounds.empty());
    EXPECT_LE(terrain.sampledBounds.front().min.x, 8.01f);
    EXPECT_GE(terrain.sampledBounds.front().max.x, 21.99f);
    TaskExecutor::Get()->WaitForAll();

    // First failure retries immediately on next Update(); second consecutive failure applies backoff.
    EXPECT_GT(coordinator.Update(), 0u);
    TaskExecutor::Get()->WaitForAll();
    EXPECT_EQ(coordinator.Update(), 0u); // Backoff tick skipped!
    EXPECT_EQ(coordinator.GetConsecutiveFailures(), 2u);

    // Succeeding clears failures and notifies INavigationSystem::OnNavMeshChanged().
    factory->succeeds = true;
    EXPECT_GT(coordinator.Update(), 0u);
    TaskExecutor::Get()->WaitForAll();
    EXPECT_EQ(coordinator.Update(), 0u);
    EXPECT_EQ(coordinator.GetConsecutiveFailures(), 0u);
    EXPECT_EQ(lifetime.navMeshChangedCalls, 1u);

    coordinator.Shutdown();
    NaviMeshFactory::Get()->UnRegister();
}
