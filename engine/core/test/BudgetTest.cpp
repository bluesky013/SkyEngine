//
// Unit tests for engine/core/budget (BudgetRegistry, two-phase reservation,
// soft borrow / reclaim, significance, hysteresis, eviction, detail planner).
//

#include <core/budget/BudgetPolicy.h>
#include <core/budget/BudgetRegistry.h>

#include <atomic>
#include <gtest/gtest.h>
#include <thread>
#include <vector>

using namespace sky;

namespace {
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

TEST_F(BudgetRegistryTest, SoftBorrowReclaimsTextureBucketBeforeGeometryBucket)
{
    auto      *reg       = BudgetRegistry::Get();
    const auto vramRoot  = reg->RegisterPool(BudgetNames::GPU_VRAM, BudgetKind::CAPACITY, {.softCap = 800, .hardCap = 1000});
    const auto textures  = reg->RegisterPool(BudgetNames::GPU_VRAM_TEXTURES, BudgetKind::CAPACITY,
                                             {.guaranteedMin = 200, .softCap = 340, .hardCap = 400, .reclaimPriority = 10, .canBorrowSlack = true},
                                             vramRoot);
    const auto geometry  = reg->RegisterPool(BudgetNames::GPU_VRAM_GEOMETRY, BudgetKind::CAPACITY,
                                             {.guaranteedMin = 100, .softCap = 170, .hardCap = 200, .reclaimPriority = 20, .canBorrowSlack = true},
                                             vramRoot);
    const auto particles = reg->RegisterPool(BudgetNames::GPU_VRAM_PARTICLES, BudgetKind::CAPACITY,
                                             {.guaranteedMin = 100, .softCap = 170, .hardCap = 200, .reclaimPriority = 40, .canBorrowSlack = false},
                                             vramRoot);

    // Textures borrows 200 slack (600/400), geometry borrows 100 slack (300/200). Total = 900 (> parent softCap 800 by 100).
    auto texRes = reg->TryReserve(textures, 600);
    ASSERT_TRUE(texRes.IsValid());
    ASSERT_TRUE(reg->Commit(texRes));
    auto geomRes = reg->TryReserve(geometry, 300);
    ASSERT_TRUE(geomRes.IsValid());
    ASSERT_TRUE(reg->Commit(geomRes));

    // Parent excess = 100 (plus particles guaranteedMin shortfall 100 => parentNeed = 100); textures absorbs all of it, geometry stays untouched.
    auto texReclaim  = reg->ComputeReclaimTarget(textures);
    auto geomReclaim = reg->ComputeReclaimTarget(geometry);
    EXPECT_EQ(texReclaim.reclaimBytes, 100u);
    EXPECT_NE(texReclaim.action, BudgetReclaimAction::NONE);
    EXPECT_EQ(geomReclaim.reclaimBytes, 0u);
    EXPECT_EQ(geomReclaim.action, BudgetReclaimAction::NONE);

    // Now particles consumes 100 (total = 1000, parent excess = 200): textures yields its full 200 slack; geometry still 0.
    auto partRes = reg->TryReserve(particles, 100);
    ASSERT_TRUE(partRes.IsValid());
    ASSERT_TRUE(reg->Commit(partRes));
    EXPECT_EQ(reg->ComputeReclaimTarget(textures).reclaimBytes, 200u);
    EXPECT_EQ(reg->ComputeReclaimTarget(geometry).reclaimBytes, 0u);

    // Tighten parent softCap to 750 => parent excess = 250: textures yields 200, geometry yields overflow 50.
    ASSERT_TRUE(reg->SetLimits(vramRoot, {.softCap = 750, .hardCap = 1000}));
    EXPECT_EQ(reg->ComputeReclaimTarget(textures).reclaimBytes, 200u);
    EXPECT_EQ(reg->ComputeReclaimTarget(geometry).reclaimBytes, 50u);
    EXPECT_NE(reg->ComputeReclaimTarget(geometry).action, BudgetReclaimAction::NONE);

    // Non-borrowing pool cannot exceed its own cap even if parent has room.
    reg->Release(geometry, 100);
    auto overPart = reg->TryReserve(particles, 150);
    EXPECT_FALSE(overPart.IsValid());
}

TEST_F(BudgetRegistryTest, PreviewExemptReservationAdmitsOverCapAndAccountsTruthfully)
{
    auto      *reg  = BudgetRegistry::Get();
    const auto pool = reg->RegisterPool("test.preview", BudgetKind::CAPACITY, {.softCap = 80, .hardCap = 100});

    auto mainRes = reg->TryReserve(pool, 90);
    ASSERT_TRUE(mainRes.IsValid());
    ASSERT_TRUE(reg->Commit(mainRes));

    // Enforced reservation fails, exempt preview reservation succeeds and updates real used bytes.
    EXPECT_FALSE(reg->TryReserve(pool, 30, BudgetReservePolicy::ENFORCED).IsValid());
    auto previewRes = reg->TryReserve(pool, 30, BudgetReservePolicy::EXEMPT);
    ASSERT_TRUE(previewRes.IsValid());
    ASSERT_TRUE(reg->Commit(previewRes));
    EXPECT_EQ(reg->GetSnapshot(pool)->used, 120u);
}

TEST_F(BudgetRegistryTest, ConcurrentWorkerReservationsAccumulateTimeAndLockFreeDirective)
{
    auto      *reg  = BudgetRegistry::Get();
    const auto vram = reg->RegisterPool(BudgetNames::GPU_VRAM, BudgetKind::CAPACITY, {.softCap = 8000, .hardCap = 10000});
    const auto tex  = reg->RegisterPool(BudgetNames::GPU_VRAM_TEXTURES, BudgetKind::CAPACITY, {.softCap = 8000, .hardCap = 10000}, vram);
    const auto anim = reg->RegisterPool(BudgetNames::CPU_FRAME_US_ANIMATION, BudgetKind::TIME_SLICE, {.softCap = 2000, .hardCap = 2500});

    // Capture a stale reservation from before ResetForTesting in a separate check after threads finish.
    constexpr int            kThreads = 4;
    constexpr int            kIters   = 200;
    std::atomic<bool>        stopWriter{false};
    std::vector<std::thread> workers;

    std::thread writer([&] {
        uint32_t step = 0;
        while (!stopWriter.load(std::memory_order_acquire)) {
            BudgetQualityDirective d;
            d.textureMipBias    = static_cast<float>(step % 3u);
            d.meshLodBias       = static_cast<float>(step % 3u);
            d.particleRateScale = 1.0F - 0.25F * static_cast<float>(step % 3u);
            reg->SetDirective(d);
            ++step;
        }
    });

    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t] {
            for (int i = 0; i < kIters; ++i) {
                const auto d = reg->GetDirective();
                EXPECT_FLOAT_EQ(d.textureMipBias, d.meshLodBias);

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

    // All reservations were either cancelled or committed+released; zero leaked bytes.
    const auto texSnap  = reg->GetSnapshot(tex);
    const auto vramSnap = reg->GetSnapshot(vram);
    ASSERT_TRUE(texSnap.has_value());
    ASSERT_TRUE(vramSnap.has_value());
    EXPECT_EQ(texSnap->used, 0u);
    EXPECT_EQ(texSnap->reserved, 0u);
    EXPECT_EQ(vramSnap->used, 0u);
    EXPECT_EQ(vramSnap->reserved, 0u);

    // Parallel AccumulateTimeUs flushes cleanly on BeginFrame: 4 * 200 * 5 = 4000 us.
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
    const auto rate = reg->RegisterPool(BudgetNames::IO_READ_BYTES_PER_FRAME, BudgetKind::PER_FRAME_RATE, {.hardCap = 100});
    const auto conc = reg->RegisterPool(BudgetNames::IO_CONCURRENT_READS, BudgetKind::CONCURRENCY, {.hardCap = 2});
    const auto time = reg->RegisterPool(BudgetNames::CPU_FRAME_US_ANIMATION, BudgetKind::TIME_SLICE, {.softCap = 1500, .hardCap = 2000});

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

    // Upgrade is immediate.
    EXPECT_TRUE(ctrl.Update(2, cfg));
    EXPECT_EQ(ctrl.Current(), 2);

    // 3 frames of lower desire still blocked by minResidentFrames = 4.
    EXPECT_FALSE(ctrl.Update(1, cfg));
    EXPECT_FALSE(ctrl.Update(1, cfg));
    EXPECT_FALSE(ctrl.Update(1, cfg));
    EXPECT_EQ(ctrl.Current(), 2);

    // 4th frame meets both downgradeFrames (>=3) and minResidentFrames (>=4).
    EXPECT_TRUE(ctrl.Update(1, cfg));
    EXPECT_EQ(ctrl.Current(), 1);
}

TEST(BudgetPolicyTest, EvictionPlannerProtectsPinnedAndYoungAndOrdersDeterministically)
{
    const std::vector<EvictionCandidate> candidates = {
        {.key = 1, .reclaimBytes = 100, .lastUsedFrame = 1, .ageFrames = 50, .priority = 0.1F, .unneeded = true, .pinned = true},
        {.key = 2, .reclaimBytes = 100, .lastUsedFrame = 1, .ageFrames = 50, .priority = 0.1F, .unneeded = true, .alwaysResident = true},
        {.key = 3, .reclaimBytes = 100, .lastUsedFrame = 1, .ageFrames = 10, .priority = 0.1F, .unneeded = true}, // too young
        {.key = 4, .reclaimBytes = 60, .lastUsedFrame = 5, .ageFrames = 50, .priority = 0.2F, .overQuality = true},
        {.key = 5, .reclaimBytes = 50, .lastUsedFrame = 20, .ageFrames = 50, .priority = 0.5F, .unneeded = true},
        {.key = 6, .reclaimBytes = 50, .lastUsedFrame = 10, .ageFrames = 50, .priority = 0.2F, .unneeded = true},
    };

    const auto victims = PlanEvictions(90, 30, candidates);
    ASSERT_EQ(victims.size(), 2u);
    // Unneeded candidates come first, ordered by lower priority: index 5 (key 6), then index 4 (key 5).
    EXPECT_EQ(victims[0], 5u);
    EXPECT_EQ(victims[1], 4u);
}

TEST(BudgetPolicyTest, DetailPlannerStaggersUpdatesAndShedsNodesUnderCpuPressure)
{
    std::vector<DetailInstanceInput> instances;
    // 0: CRITICAL hero (must remain FULL regardless of tight budget).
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
    };
    const auto plan0 = PlanDetailAssignments(params, instances);
    ASSERT_EQ(plan0.size(), instances.size());

    // Critical hero stays FULL with all node feature bits active and boneLodLevel = 0.
    EXPECT_EQ(plan0[0].tier, DetailTier::FULL);
    EXPECT_EQ(plan0[0].tickInterval, 1u);
    EXPECT_EQ(plan0[0].boneLodLevel, 0u);
    EXPECT_EQ(plan0[0].enabledFeatureMask, DetailFeatureBit::ALL);

    // Lower-significance visible rigs degrade to REDUCED / MINIMAL with bone LOD and shed Motion Matching / secondary physics / fine detail.
    bool sawReduced = false;
    bool sawMinimal = false;
    for (size_t i = 2; i <= 6; ++i) {
        if (plan0[i].tier == DetailTier::REDUCED) {
            sawReduced = true;
            EXPECT_EQ(plan0[i].tickInterval, 2u);
            EXPECT_EQ(plan0[i].boneLodLevel, 1u);
            EXPECT_EQ(plan0[i].enabledFeatureMask & DetailFeatureBit::FINE_DETAIL, 0u);
            EXPECT_EQ(plan0[i].enabledFeatureMask & DetailFeatureBit::SECONDARY_PHYSICS, 0u);
            EXPECT_EQ(plan0[i].enabledFeatureMask & DetailFeatureBit::MOTION_MATCHING, 0u);
            EXPECT_NE(plan0[i].enabledFeatureMask & DetailFeatureBit::PRIMARY, 0u);
        } else if (plan0[i].tier == DetailTier::MINIMAL) {
            sawMinimal = true;
            EXPECT_EQ(plan0[i].tickInterval, 4u);
            EXPECT_EQ(plan0[i].boneLodLevel, 2u);
            EXPECT_EQ(plan0[i].enabledFeatureMask, DetailFeatureBit::PRIMARY);
        }
    }
    EXPECT_TRUE(sawReduced || sawMinimal);

    // HERO in REDUCED retains MOTION_MATCHING while GAMEPLAY sheds it.
    EXPECT_NE(DefaultFeatureMaskForTier(DetailTier::REDUCED, SignificanceClass::HERO) & DetailFeatureBit::MOTION_MATCHING, 0u);
    EXPECT_EQ(DefaultFeatureMaskForTier(DetailTier::REDUCED, SignificanceClass::GAMEPLAY) & DetailFeatureBit::MOTION_MATCHING, 0u);

    // Offscreen instance freezes with boneLodLevel = 3 and clock-only advancement.
    EXPECT_EQ(plan0[7].tier, DetailTier::FROZEN);
    EXPECT_EQ(plan0[7].tickInterval, 0u);
    EXPECT_EQ(plan0[7].boneLodLevel, 3u);
    EXPECT_FALSE(plan0[7].shouldTickNow);
    EXPECT_TRUE(plan0[7].advanceClockOnly);

    // Editor preview exempt rig stays FULL / boneLodLevel 0 / ALL features despite low significance.
    EXPECT_EQ(plan0[8].tier, DetailTier::FULL);
    EXPECT_EQ(plan0[8].tickInterval, 1u);
    EXPECT_EQ(plan0[8].boneLodLevel, 0u);
    EXPECT_EQ(plan0[8].enabledFeatureMask, DetailFeatureBit::ALL);

    // Verify phase staggering across consecutive frames for a REDUCED (interval=2) instance.
    auto params1       = params;
    params1.frameIndex = 1;
    const auto plan1   = PlanDetailAssignments(params1, instances);
    for (size_t i = 1; i <= 6; ++i) {
        if (plan0[i].tickInterval == 2u) {
            EXPECT_NE(plan0[i].shouldTickNow, plan1[i].shouldTickNow);
        }
    }
}
