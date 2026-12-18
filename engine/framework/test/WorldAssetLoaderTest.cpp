#include <framework/interface/Interface.h>
#include <framework/world/IWorldAssetLoader.h>
#include <framework/world/World.h>
#include <framework/world/WorldDesc.h>
#include <framework/world/WorldStreaming.h>
#include <gtest/gtest.h>

using namespace sky;

TEST(WorldAssetLoaderTest, MissingServicePreservesExistingWorld)
{
    ASSERT_EQ(Interface<IWorldAssetLoader>::Get()->GetApi(), nullptr);
    WorldPtr    world    = World::CreateWorld();
    const auto  previous = world;
    std::string error;
    EXPECT_FALSE(LoadWorldAsset("worlds/main.world", world, error));
    EXPECT_EQ(world.Get(), previous.Get());
    EXPECT_NE(error.find("unavailable"), std::string::npos);
}

TEST(WorldAssetLoaderTest, FailedProviderCannotPublishItsCandidate)
{
    class FailingLoader final : public IWorldAssetLoader {
    public:
        bool Load(std::string_view, WorldPtr &out, std::string &error) const override
        {
            out   = World::CreateWorld();
            error = "injected load failure";
            return false;
        }
    } loader;
    auto *service = Interface<IWorldAssetLoader>::Get();
    ASSERT_EQ(service->GetApi(), nullptr);
    struct Registration {
        ~Registration()
        {
            Interface<IWorldAssetLoader>::Get()->UnRegister();
        }
    } registration;
    service->Register(loader);
    WorldPtr    world    = World::CreateWorld();
    const auto  previous = world;
    std::string error;
    EXPECT_FALSE(LoadWorldAsset("worlds/main.world", world, error));
    EXPECT_EQ(world.Get(), previous.Get());
    EXPECT_EQ(error, "injected load failure");
}

TEST(WorldAssemblyTest, InitialActorValidationPreservesOwnershipAndBuildIsRequired)
{
    WorldPtr                            world = World::CreateWorld();
    const auto                          id    = Uuid::Create();
    std::vector<std::unique_ptr<Actor>> actors;
    actors.push_back(std::make_unique<Actor>(id));
    actors.push_back(std::make_unique<Actor>(id));
    const auto *first = actors.front().get();
    EXPECT_FALSE(world->SetInitialActors(actors));
    ASSERT_EQ(actors.size(), 2u);
    EXPECT_EQ(actors.front().get(), first);
    EXPECT_TRUE(world->GetActors().empty());
    actors.pop_back();
    ASSERT_TRUE(world->SetInitialActors(actors));
    EXPECT_TRUE(actors.empty());
    EXPECT_EQ(world->GetActorByUuid(id), first);
    EXPECT_EQ(first->GetWorld(), nullptr);
    ASSERT_TRUE(world->Build(WorldDesc{}));
    EXPECT_EQ(first->GetWorld(), world.Get());
    std::vector<std::unique_ptr<Actor>> next;
    next.push_back(std::make_unique<Actor>(Uuid::Create()));
    EXPECT_FALSE(world->SetInitialActors(next));
    EXPECT_EQ(next.size(), 1u);
}

TEST(WorldStreamingSpatialTest, SpatialHysteresisAndHlodParentHandoff)
{
    WorldPtr world = World::CreateWorld();
    ASSERT_TRUE(world->Build(WorldDesc{}));
    auto &streaming = world->GetStreaming();

    const Uuid hlodId  = Uuid::Create();
    const Uuid cell0Id = Uuid::Create();
    const Uuid cell1Id = Uuid::Create();
    const Uuid hlodActorId  = Uuid::Create();
    const Uuid cell0ActorId = Uuid::Create();
    const Uuid cell1ActorId = Uuid::Create();

    std::string error;
    {
        std::vector<std::unique_ptr<Actor>> defs;
        auto actor = std::make_unique<Actor>(hlodActorId);
        actor->SetName("HLOD_Proxy");
        defs.push_back(std::move(actor));
        WorldCellDesc desc;
        desc.hasBounds    = true;
        desc.bounds       = AABB{{0.f, 0.f, 0.f}, {512.f, 100.f, 256.f}};
        desc.unloadRadius = 2000.f;
        ASSERT_TRUE(streaming.AddCell(hlodId, defs, error, desc)) << error;
    }
    {
        std::vector<std::unique_ptr<Actor>> defs;
        auto actor = std::make_unique<Actor>(cell0ActorId);
        actor->SetName("Cell0_Building");
        defs.push_back(std::move(actor));
        WorldCellDesc desc;
        desc.hasBounds = true;
        desc.bounds    = AABB{{0.f, 0.f, 0.f}, {256.f, 100.f, 256.f}};
        desc.hlodCell  = hlodId;
        ASSERT_TRUE(streaming.AddCell(cell0Id, defs, error, desc)) << error;
    }
    {
        std::vector<std::unique_ptr<Actor>> defs;
        auto actor = std::make_unique<Actor>(cell1ActorId);
        actor->SetName("Cell1_Building");
        defs.push_back(std::move(actor));
        WorldCellDesc desc;
        desc.hasBounds = true;
        desc.bounds    = AABB{{256.f, 0.f, 0.f}, {512.f, 100.f, 256.f}};
        desc.hlodCell  = hlodId;
        ASSERT_TRUE(streaming.AddCell(cell1Id, defs, error, desc)) << error;
    }

    WorldStreamingPolicy policy;
    policy.loadRadius   = 300.f;
    policy.readyRadius  = 400.f;
    policy.unloadRadius = 500.f;

    // Far away (1000m): detail cells stay Unloaded, HLOD proxy becomes Active.
    streaming.UpdateSpatial({1500.f, 0.f, 128.f}, policy);
    for (int i = 0; i < 4; ++i)
        streaming.Tick();
    EXPECT_EQ(streaming.GetState(cell0Id), WorldCellState::Unloaded);
    EXPECT_EQ(streaming.GetState(cell1Id), WorldCellState::Unloaded);
    EXPECT_EQ(streaming.GetState(hlodId), WorldCellState::Active);
    EXPECT_NE(world->GetActorByUuid(hlodActorId), nullptr);

    // Move close to both cells (x=256, inside both bounds' loadRadius): both detail cells activate, then HLOD unloads!
    streaming.UpdateSpatial({256.f, 0.f, 128.f}, policy);
    for (int i = 0; i < 4; ++i) {
        streaming.UpdateSpatial({256.f, 0.f, 128.f}, policy);
        streaming.Tick();
    }
    EXPECT_EQ(streaming.GetState(cell0Id), WorldCellState::Active);
    EXPECT_EQ(streaming.GetState(cell1Id), WorldCellState::Active);
    EXPECT_EQ(streaming.GetState(hlodId), WorldCellState::Unloaded);
    EXPECT_NE(world->GetActorByUuid(cell0ActorId), nullptr);
    EXPECT_NE(world->GetActorByUuid(cell1ActorId), nullptr);
    EXPECT_EQ(world->GetActorByUuid(hlodActorId), nullptr);

    // Move into hysteresis band (420m from cell1, 676m from cell0 -> cell1 stays Active because < unloadRadius 500m, cell0 unloads after HLOD reactivates!).
    streaming.UpdateSpatial({932.f, 0.f, 128.f}, policy);
    // First tick: HLOD reactivates before cell0 retires (zero-hole handoff!).
    streaming.Tick();
    EXPECT_EQ(streaming.GetState(hlodId), WorldCellState::Active);
    EXPECT_EQ(streaming.GetState(cell1Id), WorldCellState::Active);
    // Second pass: now that HLOD is Active, cell0 unloads cleanly!
    streaming.UpdateSpatial({932.f, 0.f, 128.f}, policy);
    streaming.Tick();
    EXPECT_EQ(streaming.GetState(cell0Id), WorldCellState::Unloaded);
    EXPECT_EQ(streaming.GetState(cell1Id), WorldCellState::Active);
    EXPECT_EQ(streaming.GetState(hlodId), WorldCellState::Active);
}

TEST(WorldStreamingSpatialTest, SpatialStreamingThreeTierHlodHandoff)
{
    WorldPtr world = World::CreateWorld();
    ASSERT_TRUE(world->Build(WorldDesc{}));
    auto &streaming = world->GetStreaming();

    const Uuid l0Id = Uuid::Create();
    const Uuid l1Id = Uuid::Create();
    const Uuid l2Id = Uuid::Create();

    std::string error;
    {
        std::vector<std::unique_ptr<Actor>> defs;
        defs.push_back(std::make_unique<Actor>(Uuid::Create()));
        WorldCellDesc desc;
        desc.hasBounds    = true;
        desc.bounds       = AABB{{0.f, 0.f, 0.f}, {1024.f, 100.f, 1024.f}};
        desc.loadRadius   = 5000.f;
        desc.unloadRadius = 6000.f;
        ASSERT_TRUE(streaming.AddCell(l2Id, defs, error, desc)) << error;
    }
    {
        std::vector<std::unique_ptr<Actor>> defs;
        defs.push_back(std::make_unique<Actor>(Uuid::Create()));
        WorldCellDesc desc;
        desc.hasBounds    = true;
        desc.bounds       = AABB{{0.f, 0.f, 0.f}, {512.f, 100.f, 512.f}};
        desc.loadRadius   = 2000.f;
        desc.unloadRadius = 2500.f;
        desc.hlodCell     = l2Id;
        ASSERT_TRUE(streaming.AddCell(l1Id, defs, error, desc)) << error;
    }
    {
        std::vector<std::unique_ptr<Actor>> defs;
        defs.push_back(std::make_unique<Actor>(Uuid::Create()));
        WorldCellDesc desc;
        desc.hasBounds    = true;
        desc.bounds       = AABB{{0.f, 0.f, 0.f}, {256.f, 100.f, 256.f}};
        desc.loadRadius   = 500.f;
        desc.unloadRadius = 640.f;
        desc.hlodCell     = l1Id;
        ASSERT_TRUE(streaming.AddCell(l0Id, defs, error, desc)) << error;
    }

    WorldStreamingPolicy policy;
    policy.loadRadius   = 500.f;
    policy.readyRadius  = 560.f;
    policy.unloadRadius = 640.f;

    const auto settle = [&](const Vector3 &pos) {
        for (int i = 0; i < 6; ++i) {
            streaming.UpdateSpatial(pos, policy);
            streaming.Tick();
        }
    };

    // 1. Near (128m): only L0 Active (L1 and L2 both Unloaded because L0 covers the hierarchy).
    settle({128.f, 0.f, 128.f});
    EXPECT_EQ(streaming.GetState(l0Id), WorldCellState::Active);
    EXPECT_EQ(streaming.GetState(l1Id), WorldCellState::Unloaded);
    EXPECT_EQ(streaming.GetState(l2Id), WorldCellState::Unloaded);

    // 2. Mid-range (1500m from bounds): L0 Unloaded, L1 Active, L2 Unloaded.
    settle({1756.f, 0.f, 128.f});
    EXPECT_EQ(streaming.GetState(l0Id), WorldCellState::Unloaded);
    EXPECT_EQ(streaming.GetState(l1Id), WorldCellState::Active);
    EXPECT_EQ(streaming.GetState(l2Id), WorldCellState::Unloaded);

    // 3. Far skyline (3500m from bounds): L2 activates before L1 retires (zero-hole handoff!).
    streaming.UpdateSpatial({4012.f, 0.f, 128.f}, policy);
    streaming.Tick();
    EXPECT_EQ(streaming.GetState(l2Id), WorldCellState::Active);
    EXPECT_EQ(streaming.GetState(l1Id), WorldCellState::Active);
    settle({4012.f, 0.f, 128.f});
    EXPECT_EQ(streaming.GetState(l0Id), WorldCellState::Unloaded);
    EXPECT_EQ(streaming.GetState(l1Id), WorldCellState::Unloaded);
    EXPECT_EQ(streaming.GetState(l2Id), WorldCellState::Active);

    // 4. Beyond horizon (8000m): all tiers Unloaded.
    settle({9024.f, 0.f, 128.f});
    EXPECT_EQ(streaming.GetState(l0Id), WorldCellState::Unloaded);
    EXPECT_EQ(streaming.GetState(l1Id), WorldCellState::Unloaded);
    EXPECT_EQ(streaming.GetState(l2Id), WorldCellState::Unloaded);
}

TEST(WorldStreamingTest, LazyStreamingCellMaterializesOnPrepareAndReleasesOnRetire)
{
    auto world = World::CreateWorld();
    world->Init();
    ASSERT_TRUE(world->Build(WorldDesc{}));

    const Uuid cellId  = Uuid::Create();
    const Uuid actorId = Uuid::Create();
    uint32_t   loads   = 0;

    WorldCellDesc desc;
    desc.hasBounds    = true;
    desc.bounds       = AABB{{0.f, 0.f, 0.f}, {100.f, 50.f, 100.f}};
    desc.loadRadius   = 200.f;
    desc.unloadRadius = 300.f;

    std::string error;
    auto       &streaming = world->GetStreaming();
    ASSERT_TRUE(streaming.AddLazyCell(
        cellId, desc, {actorId},
        [&](std::vector<std::unique_ptr<Actor>> &outDefs, std::string &) {
            ++loads;
            auto a = std::make_unique<Actor>(actorId);
            a->SetName("LazyBuilding");
            outDefs.push_back(std::move(a));
            return true;
        },
        error))
        << error;

    EXPECT_EQ(loads, 0u);
    EXPECT_FALSE(streaming.IsCellMaterialized(cellId));
    EXPECT_TRUE(streaming.OwnsActor(actorId));
    EXPECT_EQ(world->GetActorByUuid(actorId), nullptr);

    ASSERT_TRUE(streaming.Request(cellId, WorldCellTarget::Active));
    streaming.Tick();
    EXPECT_EQ(loads, 1u);
    EXPECT_EQ(streaming.GetState(cellId), WorldCellState::Active);
    EXPECT_TRUE(streaming.IsCellMaterialized(cellId));
    ASSERT_NE(world->GetActorByUuid(actorId), nullptr);

    ASSERT_TRUE(streaming.Request(cellId, WorldCellTarget::Unloaded));
    streaming.Tick();
    EXPECT_EQ(streaming.GetState(cellId), WorldCellState::Unloaded);
    EXPECT_FALSE(streaming.IsCellMaterialized(cellId));
    EXPECT_EQ(world->GetActorByUuid(actorId), nullptr);

    // Re-activating invokes the lazy loader again cleanly.
    ASSERT_TRUE(streaming.Request(cellId, WorldCellTarget::Active));
    streaming.Tick();
    EXPECT_EQ(loads, 2u);
    EXPECT_EQ(streaming.GetState(cellId), WorldCellState::Active);
    EXPECT_NE(world->GetActorByUuid(actorId), nullptr);
}

TEST(WorldStreamingTest, GetStatsAvoidsMaterializationAndFailedCellsDoNotStarveSpatialStreaming)
{
    auto world = World::CreateWorld();
    world->Init();
    ASSERT_TRUE(world->Build(WorldDesc{}));
    auto &streaming = world->GetStreaming();

    uint32_t    lazyLoads = 0;
    std::string error;
    WorldCellDesc desc;
    desc.hasBounds    = true;
    desc.bounds       = AABB{{0.f, 0.f, 0.f}, {100.f, 50.f, 100.f}};
    desc.loadRadius   = 500.f;
    desc.unloadRadius = 600.f;

    // Register 6 failing cells and 4 valid cells in the same spatial zone.
    std::vector<Uuid> validCells;
    for (int i = 0; i < 6; ++i) {
        const Uuid cellId  = Uuid::Create();
        const Uuid actorId = Uuid::Create();
        ASSERT_TRUE(streaming.AddLazyCell(
            cellId, desc, {actorId},
            [&](std::vector<std::unique_ptr<Actor>> &, std::string &err) {
                ++lazyLoads;
                err = "injected cell failure";
                return false;
            },
            error))
            << error;
    }
    for (int i = 0; i < 4; ++i) {
        const Uuid cellId  = Uuid::Create();
        const Uuid actorId = Uuid::Create();
        validCells.push_back(cellId);
        ASSERT_TRUE(streaming.AddLazyCell(
            cellId, desc, {actorId},
            [&, actorId](std::vector<std::unique_ptr<Actor>> &outDefs, std::string &) {
                ++lazyLoads;
                auto a = std::make_unique<Actor>(actorId);
                a->SetName("ValidBuilding");
                outDefs.push_back(std::move(a));
                return true;
            },
            error))
            << error;
    }

    const auto initialStats = streaming.GetStats();
    EXPECT_EQ(initialStats.totalCells, 10u);
    EXPECT_EQ(initialStats.unloadedCells, 10u);
    EXPECT_EQ(initialStats.materializedCells, 0u);
    EXPECT_EQ(lazyLoads, 0u);

    WorldStreamingPolicy policy;
    policy.loadRadius   = 500.f;
    policy.readyRadius  = 550.f;
    policy.unloadRadius = 600.f;
    for (int tick = 0; tick < 8; ++tick) {
        streaming.UpdateSpatial({50.f, 0.f, 50.f}, policy);
        streaming.Tick();
    }

    const auto finalStats = streaming.GetStats();
    EXPECT_EQ(finalStats.failedCells, 6u);
    EXPECT_EQ(finalStats.activeCells, 4u);
    EXPECT_EQ(finalStats.materializedCells, 4u);
    EXPECT_EQ(finalStats.firstError, "injected cell failure");
    for (const auto &cid : validCells) {
        EXPECT_EQ(streaming.GetState(cid), WorldCellState::Active);
    }
}
