//
// Unit tests for engine/core/budget (BudgetRegistry, auto-rebalance, UnregisterPool,
// two-phase reservation, two-stage soft-borrow/hard-reclaim, wait-free pressure state,
// significance, hysteresis, eviction, and domain-agnostic detail planner).
//

#include <core/budget/BudgetPolicy.h>
#include <core/budget/BudgetRegistry.h>

#include <atomic>
#include <cstdint>
#include <gtest/gtest.h>
#include <string_view>
#include <thread>
#include <vector>

using namespace sky;

namespace {
    // Domain-local pool names owned by subsystems (not Core).
    constexpr std::string_view TEST_VRAM_TEXTURES  = "gpu.vram.textures";
    constexpr std::string_view TEST_VRAM_GEOMETRY  = "gpu.vram.geometry";
    constexpr std::string_view TEST_VRAM_PARTICLES = "gpu.vram.particles";
    constexpr std::string_view TEST_CPU_ANIMATION  = "cpu.frame_us.animation";

    // Example domain-defined feature bits (e.g., owned by engine/animation, not Core).
    namespace TestAnimFeatureBit {
        inline constexpr uint32_t PRIMARY           = 1u << 0u;
        inline constexpr uint32_t SECONDARY_LAYERS  = 1u << 1u;
        inline constexpr uint32_t ADDITIVE_BLENDS   = 1u << 2u;
        inline constexpr uint32_t CONSTRAINTS_IK    = 1u << 3u;
        inline constexpr uint32_t MOTION_MATCHING   = 1u << 4u;
        inline constexpr uint32_t SECONDARY_PHYSICS = 1u << 5u;
        inline constexpr uint32_t FINE_DETAIL       = 1u << 6u;
        inline constexpr uint32_t ALL               = 0xFFFFFFFFu;
    } // namespace TestAnimFeatureBit

    DetailFeatureProfile MakeTestAnimFeatureProfile() noexcept
    {
        DetailFeatureProfile profile;
        profile.defaultMasks[static_cast<size_t>(DetailTier::FULL)]    = TestAnimFeatureBit::ALL;
        profile.defaultMasks[static_cast<size_t>(DetailTier::REDUCED)] =
            TestAnimFeatureBit::PRIMARY | TestAnimFeatureBit::SECONDARY_LAYERS | TestAnimFeatureBit::ADDITIVE_BLENDS |
            TestAnimFeatureBit::CONSTRAINTS_IK;
        profile.defaultMasks[static_cast<size_t>(DetailTier::MINIMAL)] = TestAnimFeatureBit::PRIMARY;
        profile.defaultMasks[static_cast<size_t>(DetailTier::FROZEN)]  = 0u;

        profile.highPriorityMasks[static_cast<size_t>(DetailTier::FULL)] = TestAnimFeatureBit::ALL;
        profile.highPriorityMasks[static_cast<size_t>(DetailTier::REDUCED)] =
            profile.defaultMasks[static_cast<size_t>(DetailTier::REDUCED)] | TestAnimFeatureBit::MOTION_MATCHING;
        profile.highPriorityMasks[static_cast<size_t>(DetailTier::MINIMAL)] =
            TestAnimFeatureBit::PRIMARY | TestAnimFeatureBit::CONSTRAINTS_IK;
        profile.highPriorityMasks[static_cast<size_t>(DetailTier::FROZEN)] = 0u;
        return profile;
    }

    class BudgetRegistryTest : public ::testing::Test {
    protected:
        void SetUp() override
        {
            BudgetRegistry::Get()->ResetForTesting();
        }
        void TearDown() override
        {
            BudgetRegistry::Get()->ResetForTesting();
        }
    };
} // namespace

TEST_F(BudgetRegistryTest, TwoPhaseReservationPreventsCrossFrameOvershootAndAdjustsOnCommit)
{
    auto      *reg  = BudgetRegistry::Get();
    const auto pool = reg->RegisterPool("test.vram", BudgetKind::CAPACITY, {.softCap = 80, .hardCap = 100});
    ASSERT_NE(pool, INVALID_BUDGET_POOL);

    auto r1 = reg->TryReserve(pool, 60);
    ASSERT_TRUE(r1.IsValid());
    auto r2 = reg->TryReserve(pool, 30);
    ASSERT_TRUE(r2.IsValid());

    // 60 + 30 = 90 reserved; another 20 would exceed hardCap 100.
    auto r3 = reg->TryReserve(pool, 20);
    EXPECT_FALSE(r3.IsValid());

    auto snap = reg->GetSnapshot(pool);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->used, 0u);
    EXPECT_EQ(snap->reserved, 90u);
    EXPECT_EQ(snap->deferrals, 1u);

    // Commit r1 with actual size smaller than reserved (50 instead of 60).
    ASSERT_TRUE(reg->Commit(r1, 50));
    EXPECT_FALSE(r1.IsValid());

    snap = reg->GetSnapshot(pool);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->used, 50u);
    EXPECT_EQ(snap->reserved, 30u);

    // Now 50 + 30 = 80 committed, so 20 fits.
    {
        ScopedBudgetReservation scoped(reg, reg->TryReserve(pool, 20));
        ASSERT_TRUE(scoped.IsValid());
        EXPECT_EQ(reg->GetSnapshot(pool)->reserved, 50u);
    }
    // Scoped reservation auto-cancelled on scope exit.
    EXPECT_EQ(reg->GetSnapshot(pool)->reserved, 30u);

    reg->Cancel(r2);
    EXPECT_EQ(reg->GetSnapshot(pool)->reserved, 0u);
    reg->Release(pool, 50);
    EXPECT_EQ(reg->GetSnapshot(pool)->used, 0u);
}

TEST_F(BudgetRegistryTest, RejectsMismatchedKindReRegistration)
{
    auto      *reg = BudgetRegistry::Get();
    const auto p1  = reg->RegisterPool("test.dup", BudgetKind::CAPACITY, {.hardCap = 100});
    ASSERT_NE(p1, INVALID_BUDGET_POOL);
    const auto p2 = reg->RegisterPool("test.dup", BudgetKind::PER_FRAME_RATE, {.hardCap = 50});
    EXPECT_EQ(p2, INVALID_BUDGET_POOL);
    EXPECT_EQ(reg->GetSnapshot(p1)->kind, BudgetKind::CAPACITY);
    EXPECT_EQ(reg->GetSnapshot(p1)->hardCap, 100u);
}

TEST_F(BudgetRegistryTest, DeriveCapFromParentAutoRebalancesAndUnregisterPoolCleansUp)
{
    auto      *reg  = BudgetRegistry::Get();
    const auto root = reg->RegisterPool(BudgetRootNames::GPU_VRAM, BudgetKind::CAPACITY, {.hardCap = 1000});
    ASSERT_NE(root, INVALID_BUDGET_POOL);

    // Fixed child claims 200; remaining 800 distributes by weight across deriveCapFromParent children (3:1 -> 600 & 200).
    const auto fixedChild = reg->RegisterPool("gpu.vram.fixed", BudgetKind::CAPACITY, {.hardCap = 200}, root);
    const auto texChild   = reg->RegisterPool(TEST_VRAM_TEXTURES, BudgetKind::CAPACITY,
                                              {.guaranteedMin = 100, .weight = 0.75F, .reclaimPriority = 10, .canBorrowSlack = true, .deriveCapFromParent = true},
                                              root);
    const auto geomChild  = reg->RegisterPool(TEST_VRAM_GEOMETRY, BudgetKind::CAPACITY,
                                              {.guaranteedMin = 50, .weight = 0.25F, .reclaimPriority = 20, .canBorrowSlack = true, .deriveCapFromParent = true},
                                              root);

    ASSERT_NE(fixedChild, INVALID_BUDGET_POOL);
    ASSERT_NE(texChild, INVALID_BUDGET_POOL);
    ASSERT_NE(geomChild, INVALID_BUDGET_POOL);

    EXPECT_EQ(reg->GetSnapshot(texChild)->hardCap, 600u);
    EXPECT_EQ(reg->GetSnapshot(geomChild)->hardCap, 200u);

    // Parent cap grows to 1800 -> distributable 1600 -> 1200 & 400 automatically.
    ASSERT_TRUE(reg->SetLimits(root, {.hardCap = 1800}));
    EXPECT_EQ(reg->GetSnapshot(texChild)->hardCap, 1200u);
    EXPECT_EQ(reg->GetSnapshot(geomChild)->hardCap, 400u);

    // Allocate used + reserved on geomChild, then unregister it (simulating plugin unload).
    auto usedRes = reg->TryReserve(geomChild, 120);
    ASSERT_TRUE(usedRes.IsValid());
    ASSERT_TRUE(reg->Commit(usedRes));
    auto pendRes = reg->TryReserve(geomChild, 80);
    ASSERT_TRUE(pendRes.IsValid());
    EXPECT_EQ(reg->GetSnapshot(root)->used, 120u);
    EXPECT_EQ(reg->GetSnapshot(root)->reserved, 80u);

    ASSERT_TRUE(reg->UnregisterPool(geomChild));
    EXPECT_EQ(reg->FindPool(TEST_VRAM_GEOMETRY), INVALID_BUDGET_POOL);
    EXPECT_FALSE(reg->GetSnapshot(geomChild).has_value());
    EXPECT_FALSE(reg->Commit(pendRes));

    // Ancestor residual accounting is released and remaining derived sibling gets the full distributable 1600.
    EXPECT_EQ(reg->GetSnapshot(root)->used, 0u);
    EXPECT_EQ(reg->GetSnapshot(root)->reserved, 0u);
    EXPECT_EQ(reg->GetSnapshot(texChild)->hardCap, 1600u);
}

TEST_F(BudgetRegistryTest, SoftBorrowAndStageTwoReclaimRespectReclaimPriority)
{
    auto      *reg       = BudgetRegistry::Get();
    const auto vramRoot  = reg->RegisterPool(BudgetRootNames::GPU_VRAM, BudgetKind::CAPACITY, {.softCap = 800, .hardCap = 1000});
    const auto textures  = reg->RegisterPool(TEST_VRAM_TEXTURES, BudgetKind::CAPACITY,
                                             {.guaranteedMin = 200, .softCap = 340, .hardCap = 400, .reclaimPriority = 10, .canBorrowSlack = true},
                                             vramRoot);
    const auto geometry  = reg->RegisterPool(TEST_VRAM_GEOMETRY, BudgetKind::CAPACITY,
                                             {.guaranteedMin = 100, .softCap = 170, .hardCap = 200, .reclaimPriority = 20, .canBorrowSlack = true},
                                             vramRoot);
    const auto particles = reg->RegisterPool(TEST_VRAM_PARTICLES, BudgetKind::CAPACITY,
                                             {.guaranteedMin = 100, .softCap = 170, .hardCap = 200, .reclaimPriority = 40, .canBorrowSlack = false},
                                             vramRoot);

    // Stage 1: textures borrows 200 slack (600/400), geometry borrows 100 slack (300/200). Total = 900 (> parent softCap 800 by 100).
    auto texRes = reg->TryReserve(textures, 600);
    ASSERT_TRUE(texRes.IsValid());
    ASSERT_TRUE(reg->Commit(texRes));
    auto geomRes = reg->TryReserve(geometry, 300);
    ASSERT_TRUE(geomRes.IsValid());
    ASSERT_TRUE(reg->Commit(geomRes));

    auto texReclaim  = reg->ComputeReclaimTarget(textures);
    auto geomReclaim = reg->ComputeReclaimTarget(geometry);
    EXPECT_EQ(texReclaim.reclaimBytes, 100u);
    EXPECT_NE(texReclaim.action, BudgetReclaimAction::NONE);
    EXPECT_EQ(geomReclaim.reclaimBytes, 0u);
    EXPECT_EQ(geomReclaim.action, BudgetReclaimAction::NONE);

    // Particles claims 100 (total = 1000, parent excess = 200): textures yields its full 200 slack; geometry still 0.
    auto partRes = reg->TryReserve(particles, 100);
    ASSERT_TRUE(partRes.IsValid());
    ASSERT_TRUE(reg->Commit(partRes));
    EXPECT_EQ(reg->ComputeReclaimTarget(textures).reclaimBytes, 200u);
    EXPECT_EQ(reg->ComputeReclaimTarget(geometry).reclaimBytes, 0u);

    // Tighten parent softCap to 750 => parent excess = 250: textures yields 200 slack, geometry yields overflow 50.
    ASSERT_TRUE(reg->SetLimits(vramRoot, {.softCap = 750, .hardCap = 1000}));
    EXPECT_EQ(reg->ComputeReclaimTarget(textures).reclaimBytes, 200u);
    EXPECT_EQ(reg->ComputeReclaimTarget(geometry).reclaimBytes, 50u);
    EXPECT_NE(reg->ComputeReclaimTarget(geometry).action, BudgetReclaimAction::NONE);

    // Non-borrowing pool cannot exceed its own cap even if parent has room.
    reg->Release(geometry, 100);
    EXPECT_FALSE(reg->TryReserve(particles, 150).IsValid());

    // Stage 2: release borrowed slack so both children sit inside their own hardCaps (textures=350, geometry=200, particles=100 => total=650).
    reg->Release(textures, 250);
    EXPECT_EQ(reg->GetSnapshot(textures)->borrowedSlack, 0u);
    EXPECT_EQ(reg->GetSnapshot(geometry)->borrowedSlack, 0u);

    // Sudden hardware VRAM shrink: parent hardCap drops to 500 (softCap 450) -> committed 650 is CRITICAL, parentNeed = 200.
    // Stage 2 reclaims above guaranteedMin in priority order: textures yields 150 (350->200), geometry yields remaining 50 (200->150).
    ASSERT_TRUE(reg->SetLimits(vramRoot, {.softCap = 450, .hardCap = 500}));
    const auto texStage2  = reg->ComputeReclaimTarget(textures);
    const auto geomStage2 = reg->ComputeReclaimTarget(geometry);
    const auto partStage2 = reg->ComputeReclaimTarget(particles);
    EXPECT_EQ(texStage2.reclaimBytes, 150u);
    EXPECT_EQ(texStage2.action, BudgetReclaimAction::EMERGENCY_SHED);
    EXPECT_EQ(geomStage2.reclaimBytes, 50u);
    EXPECT_EQ(geomStage2.action, BudgetReclaimAction::EMERGENCY_SHED);
    EXPECT_EQ(partStage2.reclaimBytes, 0u);
}

TEST_F(BudgetRegistryTest, PreviewExemptReservationAdmitsOverCapAndAccountsTruthfully)
{
    auto      *reg  = BudgetRegistry::Get();
    const auto pool = reg->RegisterPool("test.preview", BudgetKind::CAPACITY, {.softCap = 80, .hardCap = 100});

    auto mainRes = reg->TryReserve(pool, 90);
    ASSERT_TRUE(mainRes.IsValid());
    ASSERT_TRUE(reg->Commit(mainRes));

    EXPECT_FALSE(reg->TryReserve(pool, 30, BudgetReservePolicy::ENFORCED).IsValid());
    auto previewRes = reg->TryReserve(pool, 30, BudgetReservePolicy::EXEMPT);
    ASSERT_TRUE(previewRes.IsValid());
    ASSERT_TRUE(reg->Commit(previewRes));
    EXPECT_EQ(reg->GetSnapshot(pool)->used, 120u);
}

TEST_F(BudgetRegistryTest, ConcurrentWorkerReservationsAccumulateTimeAndWaitFreePressureState)
{
    auto      *reg  = BudgetRegistry::Get();
    const auto vram = reg->RegisterPool(BudgetRootNames::GPU_VRAM, BudgetKind::CAPACITY, {.softCap = 8000, .hardCap = 10000});
    const auto tex  = reg->RegisterPool(TEST_VRAM_TEXTURES, BudgetKind::CAPACITY, {.softCap = 8000, .hardCap = 10000}, vram);
    const auto anim = reg->RegisterPool(TEST_CPU_ANIMATION, BudgetKind::TIME_SLICE, {.softCap = 2000, .hardCap = 2500});

    constexpr int            kThreads = 4;
    constexpr int            kIters   = 200;
    std::atomic<bool>        stopWriter{false};
    std::vector<std::thread> workers;

    std::thread writer([&] {
        uint32_t step = 0;
        while (!stopWriter.load(std::memory_order_acquire)) {
            const auto          lvl = static_cast<BudgetPressureLevel>(step % 4u);
            BudgetPressureState state;
            state.vramPressure        = lvl;
            state.overallPressure     = lvl;
            state.forcedMinDetailTier = static_cast<uint8_t>(step % 4u);
            state.vramScale           = 1.0F - 0.25F * static_cast<float>(step % 4u);
            state.computeScale        = state.vramScale;
            reg->SetPressureState(state);
            ++step;
        }
    });

    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t] {
            for (int i = 0; i < kIters; ++i) {
                const auto state = reg->GetPressureState();
                // Single 64-bit atomic guarantees all fields belong to the same published snapshot.
                EXPECT_EQ(state.vramPressure, state.overallPressure);
                EXPECT_NEAR(state.vramScale, state.computeScale, 0.002F);

                auto res = reg->TryReserve(tex, 10);
                if (res.IsValid()) {
                    if ((i + t) % 2 == 0) {
                        ASSERT_TRUE(reg->Commit(res, 10));
                        reg->Release(tex, 10);
                    } else {
                        reg->Cancel(res);
                    }
                }
                reg->AccumulateTimeUs(anim, 5);
            }
        });
    }

    for (auto &w : workers) {
        w.join();
    }
    stopWriter.store(true, std::memory_order_release);
    writer.join();

    const auto texSnap  = reg->GetSnapshot(tex);
    const auto vramSnap = reg->GetSnapshot(vram);
    ASSERT_TRUE(texSnap.has_value());
    ASSERT_TRUE(vramSnap.has_value());
    EXPECT_EQ(texSnap->used, 0u);
    EXPECT_EQ(texSnap->reserved, 0u);
    EXPECT_EQ(vramSnap->used, 0u);
    EXPECT_EQ(vramSnap->reserved, 0u);

    // Parallel shared_lock AccumulateTimeUs flushes cleanly on BeginFrame: 4 * 200 * 5 = 4000 us.
    reg->BeginFrame();
    const auto animSnap = reg->GetSnapshot(anim);
    ASSERT_TRUE(animSnap.has_value());
    EXPECT_EQ(animSnap->used, static_cast<uint64_t>(kThreads * kIters * 5));
    EXPECT_EQ(animSnap->level, BudgetPressureLevel::CRITICAL);

    // Epoch guard: reservation captured before ResetForTesting becomes a safe no-op.
    auto stale = reg->TryReserve(tex, 100);
    ASSERT_TRUE(stale.IsValid());
    reg->ResetForTesting();
    EXPECT_FALSE(reg->Commit(stale));
}

TEST_F(BudgetRegistryTest, RateConcurrencyAndTimeSlicePools)
{
    auto      *reg  = BudgetRegistry::Get();
    const auto rate = reg->RegisterPool(BudgetRootNames::IO_READ_BYTES_PER_FRAME, BudgetKind::PER_FRAME_RATE, {.hardCap = 100});
    const auto conc = reg->RegisterPool(BudgetRootNames::IO_CONCURRENT_READS, BudgetKind::CONCURRENCY, {.hardCap = 2});
    const auto time = reg->RegisterPool(TEST_CPU_ANIMATION, BudgetKind::TIME_SLICE, {.softCap = 1500, .hardCap = 2000});

    EXPECT_TRUE(reg->TryConsume(rate, 60));
    EXPECT_FALSE(reg->TryConsume(rate, 50));
    EXPECT_EQ(reg->GetSnapshot(rate)->deferrals, 1u);
    reg->BeginFrame();
    EXPECT_EQ(reg->GetSnapshot(rate)->used, 0u);
    EXPECT_EQ(reg->GetSnapshot(rate)->peak, 60u);
    EXPECT_TRUE(reg->TryConsume(rate, 100));

    EXPECT_TRUE(reg->TryAcquire(conc, 1));
    EXPECT_TRUE(reg->TryAcquire(conc, 1));
    EXPECT_FALSE(reg->TryAcquire(conc, 1));
    reg->Release(conc, 1);
    EXPECT_TRUE(reg->TryAcquire(conc, 1));

    reg->ReportTimeUs(time, 2200);
    const auto timeSnap = reg->GetSnapshot(time);
    ASSERT_TRUE(timeSnap.has_value());
    EXPECT_EQ(timeSnap->level, BudgetPressureLevel::CRITICAL);
}

TEST(BudgetPolicyTest, SignificancePreservesClassHierarchyAndVisibility)
{
    const float heroFar = ComputeSignificance({.priorityClass = SignificanceClass::HERO, .screenCoverage = 0.05F, .distance = 120.0F, .visible = true});
    const float ambientNear =
        ComputeSignificance({.priorityClass = SignificanceClass::AMBIENT, .screenCoverage = 0.90F, .distance = 2.0F, .visible = true});
    const float gameplayVis =
        ComputeSignificance({.priorityClass = SignificanceClass::GAMEPLAY, .screenCoverage = 0.50F, .distance = 10.0F, .visible = true});
    const float gameplayOff =
        ComputeSignificance({.priorityClass = SignificanceClass::GAMEPLAY, .screenCoverage = 0.50F, .distance = 10.0F, .visible = false});

    EXPECT_GT(heroFar, ambientNear);
    EXPECT_GT(gameplayVis, gameplayOff);
    EXPECT_GE(heroFar, 0.70F);
    EXPECT_LE(ambientNear, 0.39F);
}

TEST(BudgetPolicyTest, HysteresisUpgradesImmediatelyAndHonorsMinResidentFrames)
{
    HysteresisController<int> ctrl(0, 0);
    const HysteresisController<int>::Config cfg{.downgradeFrames = 3, .unloadFrames = 5, .minResidentFrames = 4};

    EXPECT_TRUE(ctrl.Update(2, cfg));
    EXPECT_EQ(ctrl.Current(), 2);

    EXPECT_FALSE(ctrl.Update(1, cfg));
    EXPECT_FALSE(ctrl.Update(1, cfg));
    EXPECT_FALSE(ctrl.Update(1, cfg));
    EXPECT_EQ(ctrl.Current(), 2);

    EXPECT_TRUE(ctrl.Update(1, cfg));
    EXPECT_EQ(ctrl.Current(), 1);
}

TEST(BudgetPolicyTest, EvictionPlannerProtectsPinnedAndYoungAndOrdersDeterministically)
{
    const std::vector<EvictionCandidate> candidates = {
        {.key = 1, .reclaimBytes = 100, .lastUsedFrame = 1, .ageFrames = 50, .priority = 0.1F, .unneeded = true, .pinned = true},
        {.key = 2, .reclaimBytes = 100, .lastUsedFrame = 1, .ageFrames = 50, .priority = 0.1F, .unneeded = true, .alwaysResident = true},
        {.key = 3, .reclaimBytes = 100, .lastUsedFrame = 1, .ageFrames = 10, .priority = 0.1F, .unneeded = true},
        {.key = 4, .reclaimBytes = 60, .lastUsedFrame = 5, .ageFrames = 50, .priority = 0.2F, .overQuality = true},
        {.key = 5, .reclaimBytes = 50, .lastUsedFrame = 20, .ageFrames = 50, .priority = 0.5F, .unneeded = true},
        {.key = 6, .reclaimBytes = 50, .lastUsedFrame = 10, .ageFrames = 50, .priority = 0.2F, .unneeded = true},
    };

    const auto victims = PlanEvictions(90, 30, candidates);
    ASSERT_EQ(victims.size(), 2u);
    EXPECT_EQ(victims[0], 5u);
    EXPECT_EQ(victims[1], 4u);
}

TEST(BudgetPolicyTest, DetailPlannerStaggersUpdatesAndAppliesDomainFeatureProfile)
{
    const DetailFeatureProfile       animProfile = MakeTestAnimFeatureProfile();
    std::vector<DetailInstanceInput> instances;
    // 0: CRITICAL hero (remains FULL regardless of tight budget).
    instances.push_back({.stableKey             = 100,
                         .priorityClass         = SignificanceClass::CRITICAL,
                         .significance          = 0.99F,
                         .fullCostUs            = 200,
                         .maxAllowedDegradation = DetailTier::REDUCED,
                         .visible               = true});
    // 1..6: visible GAMEPLAY/AMBIENT rigs competing for tight 350 us budget and maxFullRateCount = 2.
    for (uint64_t i = 1; i <= 6; ++i) {
        instances.push_back({.stableKey             = i,
                             .priorityClass         = i <= 3 ? SignificanceClass::GAMEPLAY : SignificanceClass::AMBIENT,
                             .significance          = 0.70F - static_cast<float>(i) * 0.08F,
                             .fullCostUs            = 120,
                             .maxAllowedDegradation = DetailTier::MINIMAL,
                             .visible               = true});
    }
    // 7: offscreen ambient rig -> FROZEN.
    instances.push_back({.stableKey           = 77,
                         .priorityClass       = SignificanceClass::AMBIENT,
                         .significance        = 0.05F,
                         .fullCostUs          = 120,
                         .visible             = false,
                         .keepClockWhenFrozen = true});
    // 8: editor preview viewport rig -> exempt from throttling and does not consume scene budget.
    instances.push_back({.stableKey            = 999,
                         .priorityClass        = SignificanceClass::AMBIENT,
                         .significance         = 0.01F,
                         .fullCostUs           = 500,
                         .visible              = true,
                         .exemptFromThrottling = true});

    const DetailBudgetPlanParams params{
        .frameIndex       = 0,
        .cpuBudgetUs      = 350,
        .maxFullRateCount = 2,
        .throttleScale    = 1.0F,
        .forcedMinTier    = 0,
        .featureProfile   = animProfile,
    };
    const auto plan0 = PlanDetailAssignments(params, instances);
    ASSERT_EQ(plan0.size(), instances.size());

    EXPECT_EQ(plan0[0].tier, DetailTier::FULL);
    EXPECT_EQ(plan0[0].tickInterval, 1u);
    EXPECT_EQ(plan0[0].detailLod, 0u);
    EXPECT_EQ(plan0[0].enabledFeatureMask, TestAnimFeatureBit::ALL);

    bool sawReduced = false;
    bool sawMinimal = false;
    for (size_t i = 2; i <= 6; ++i) {
        if (plan0[i].tier == DetailTier::REDUCED) {
            sawReduced = true;
            EXPECT_EQ(plan0[i].tickInterval, 2u);
            EXPECT_EQ(plan0[i].detailLod, 1u);
            EXPECT_EQ(plan0[i].enabledFeatureMask & TestAnimFeatureBit::FINE_DETAIL, 0u);
            EXPECT_EQ(plan0[i].enabledFeatureMask & TestAnimFeatureBit::SECONDARY_PHYSICS, 0u);
            EXPECT_EQ(plan0[i].enabledFeatureMask & TestAnimFeatureBit::MOTION_MATCHING, 0u);
            EXPECT_NE(plan0[i].enabledFeatureMask & TestAnimFeatureBit::PRIMARY, 0u);
        } else if (plan0[i].tier == DetailTier::MINIMAL) {
            sawMinimal = true;
            EXPECT_EQ(plan0[i].tickInterval, 4u);
            EXPECT_EQ(plan0[i].detailLod, 2u);
            EXPECT_EQ(plan0[i].enabledFeatureMask, TestAnimFeatureBit::PRIMARY);
        }
    }
    EXPECT_TRUE(sawReduced || sawMinimal);

    // Domain feature profile differentiates HERO vs GAMEPLAY in REDUCED tier.
    EXPECT_NE(ResolveFeatureMask(animProfile, DetailTier::REDUCED, SignificanceClass::HERO) & TestAnimFeatureBit::MOTION_MATCHING, 0u);
    EXPECT_EQ(ResolveFeatureMask(animProfile, DetailTier::REDUCED, SignificanceClass::GAMEPLAY) & TestAnimFeatureBit::MOTION_MATCHING, 0u);

    // Offscreen instance freezes with detailLod = 3 and clock-only advancement.
    EXPECT_EQ(plan0[7].tier, DetailTier::FROZEN);
    EXPECT_EQ(plan0[7].tickInterval, 0u);
    EXPECT_EQ(plan0[7].detailLod, 3u);
    EXPECT_FALSE(plan0[7].shouldTickNow);
    EXPECT_TRUE(plan0[7].advanceClockOnly);

    // Editor preview exempt rig stays FULL / detailLod = 0 / ALL features despite low significance.
    EXPECT_EQ(plan0[8].tier, DetailTier::FULL);
    EXPECT_EQ(plan0[8].tickInterval, 1u);
    EXPECT_EQ(plan0[8].detailLod, 0u);
    EXPECT_EQ(plan0[8].enabledFeatureMask, TestAnimFeatureBit::ALL);

    // Verify phase staggering across consecutive frames for REDUCED (interval=2) instances.
    auto params1       = params;
    params1.frameIndex = 1;
    const auto plan1   = PlanDetailAssignments(params1, instances);
    for (size_t i = 1; i <= 6; ++i) {
        if (plan0[i].tickInterval == 2u) {
            EXPECT_NE(plan0[i].shouldTickNow, plan1[i].shouldTickNow);
        }
    }
}
