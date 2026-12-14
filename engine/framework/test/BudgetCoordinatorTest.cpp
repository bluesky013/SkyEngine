//
// Unit tests for engine/framework/budget (root BudgetProfile reflection, presets,
// BudgetCoordinator root pools, single-owner root CVars, dynamic pool overrides,
// hardware VRAM scaling with auto-rebalanced domain children, and pressure state).
//

#include <core/archive/StreamArchive.h>
#include <core/budget/BudgetRegistry.h>
#include <core/console/CVar.h>
#include <core/console/CommandRegistry.h>
#include <framework/budget/BudgetCoordinator.h>
#include <framework/budget/BudgetProfile.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>

#include <cstdint>
#include <gtest/gtest.h>
#include <sstream>
#include <string_view>
#include <thread>

using namespace sky;

namespace {
    // Domain-local pool names simulating subsystem registration (Framework does not own these names).
    constexpr std::string_view DOMAIN_VRAM_TEXTURES = "gpu.vram.textures";
    constexpr std::string_view DOMAIN_VRAM_GEOMETRY = "gpu.vram.geometry";

    class BudgetCoordinatorTest : public ::testing::Test {
    protected:
        void SetUp() override
        {
            BudgetCoordinator::Get()->Shutdown();
            BudgetRegistry::Get()->ResetForTesting();
        }
        void TearDown() override
        {
            BudgetCoordinator::Get()->Shutdown();
            BudgetRegistry::Get()->ResetForTesting();
        }
    };
} // namespace

TEST_F(BudgetCoordinatorTest, ProfileReflectionAndJsonRoundTrip)
{
    auto *ctx  = SerializationContext::Get();
    auto *node = ctx->FindTypeById(TypeInfo<BudgetProfile>::RegisteredId());
    ASSERT_NE(node, nullptr);
    EXPECT_NE(node->members.find("vramDiscreteFraction"), node->members.end());
    EXPECT_NE(node->members.find("ramTotalCapMiB"), node->members.end());
    EXPECT_NE(node->members.find("targetFrameMs"), node->members.end());
    EXPECT_NE(node->members.find("ioReadMiBPerFrame"), node->members.end());

    const BudgetProfile mobile  = BudgetProfile::MakePreset(BudgetPreset::MOBILE_LOW);
    const BudgetProfile desktop = BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH);
    EXPECT_LT(mobile.vramFallbackTotalMiB, desktop.vramFallbackTotalMiB);
    EXPECT_LT(mobile.ramTotalCapMiB, desktop.ramTotalCapMiB);
    EXPECT_LT(mobile.ioReadMiBPerFrame, desktop.ioReadMiBPerFrame);

    std::string json;
    {
        std::ostringstream oss;
        OStreamArchive     stream(oss);
        JsonOutputArchive  out(stream);
        out.SaveValueObject(mobile);
        json = oss.str();
    }
    BudgetProfile restored;
    {
        std::istringstream iss(json);
        IStreamArchive     stream(iss);
        JsonInputArchive   in(stream);
        in.LoadValueObject(restored);
    }
    EXPECT_EQ(restored, mobile);
}

TEST_F(BudgetCoordinatorTest, SymmetricInitShutdownManagesRootCvarsAndDynamicPoolOverrides)
{
    auto *coord = BudgetCoordinator::Get();
    auto *cmds  = CommandRegistry::Get();
    auto *reg   = BudgetRegistry::Get();

    EXPECT_EQ(cmds->FindCVar("budget.io.readMiBPerFrame"), nullptr);

    coord->Init(BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH));
    auto *ioCvar = cmds->FindCVar("budget.io.readMiBPerFrame");
    ASSERT_NE(ioCvar, nullptr);
    ASSERT_TRUE(ioCvar->SetFromString("24"));

    // Pre-register a dynamic override BEFORE the domain registers its pool.
    const uint64_t mib = 1024ull * 1024ull;
    coord->SetPoolOverride(DOMAIN_VRAM_TEXTURES, {.guaranteedMin = 64ull * mib, .hardCap = 300ull * mib, .reclaimPriority = 10, .canBorrowSlack = true});

    const auto texPool = reg->RegisterPool(DOMAIN_VRAM_TEXTURES, BudgetKind::CAPACITY,
                                           {.weight = 0.50F, .reclaimPriority = 10, .canBorrowSlack = true, .deriveCapFromParent = true},
                                           coord->GetVramRootPool());
    ASSERT_NE(texPool, INVALID_BUDGET_POOL);

    coord->UpdateFrame({.frameIndex = 1, .cpuFrameMs = 8.0F});
    const auto ioSnap = reg->GetSnapshot(BudgetRootNames::IO_READ_BYTES_PER_FRAME);
    ASSERT_TRUE(ioSnap.has_value());
    EXPECT_EQ(ioSnap->hardCap, 24ull * mib);

    // Pre-registered domain override took effect on UpdateFrame.
    const auto texSnap = reg->GetSnapshot(texPool);
    ASSERT_TRUE(texSnap.has_value());
    EXPECT_EQ(texSnap->hardCap, 300ull * mib);

    // Immediate override on an already-registered domain pool.
    coord->SetPoolOverride(DOMAIN_VRAM_TEXTURES, {.guaranteedMin = 64ull * mib, .hardCap = 450ull * mib, .reclaimPriority = 10, .canBorrowSlack = true});
    EXPECT_EQ(reg->GetSnapshot(texPool)->hardCap, 450ull * mib);
    coord->ClearPoolOverride(DOMAIN_VRAM_TEXTURES);

    coord->Shutdown();
    EXPECT_EQ(cmds->FindCVar("budget.io.readMiBPerFrame"), nullptr);

    // Re-init works cleanly without duplicate CVar conflicts.
    coord->Init(BudgetProfile::MakePreset(BudgetPreset::MOBILE_HIGH));
    EXPECT_NE(cmds->FindCVar("budget.io.readMiBPerFrame"), nullptr);
}

TEST_F(BudgetCoordinatorTest, HardwareVramScalingAutoRebalancesRegisteredDomainChildren)
{
    auto *coord = BudgetCoordinator::Get();
    auto *reg   = BudgetRegistry::Get();
    coord->Init(BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH));

    // Domain modules attach their own child pools under the physical VRAM root with deriveCapFromParent = true (weights 2:1).
    const auto textures = reg->RegisterPool(DOMAIN_VRAM_TEXTURES, BudgetKind::CAPACITY,
                                            {.weight = 0.50F, .reclaimPriority = 10, .canBorrowSlack = true, .deriveCapFromParent = true},
                                            coord->GetVramRootPool());
    const auto geometry = reg->RegisterPool(DOMAIN_VRAM_GEOMETRY, BudgetKind::CAPACITY,
                                            {.weight = 0.25F, .reclaimPriority = 20, .canBorrowSlack = true, .deriveCapFromParent = true},
                                            coord->GetVramRootPool());
    ASSERT_NE(textures, INVALID_BUDGET_POOL);
    ASSERT_NE(geometry, INVALID_BUDGET_POOL);

    // Invalid query uses fallback total (1024 MiB).
    coord->UpdateHardwareMemory({.valid = false});
    const uint64_t mib = 1024ull * 1024ull;
    EXPECT_EQ(reg->GetSnapshot(BudgetRootNames::GPU_VRAM)->hardCap, 1024ull * mib);

    // Discrete 4096 MiB available -> 70% = 2867.2 MiB; registered children auto-rebalance in 2:1 ratio (2/3 and 1/3).
    coord->UpdateHardwareMemory({.valid           = true,
                                 .budgetBytes     = 6144ull * mib,
                                 .usageBytes      = 1024ull * mib,
                                 .availableBytes  = 4096ull * mib,
                                 .isUnifiedMemory = false});
    const uint64_t discreteRoot = reg->GetSnapshot(BudgetRootNames::GPU_VRAM)->hardCap;
    const uint64_t discreteTex  = reg->GetSnapshot(textures)->hardCap;
    const uint64_t discreteGeom = reg->GetSnapshot(geometry)->hardCap;
    EXPECT_GT(discreteRoot, 2500ull * mib);
    EXPECT_NEAR(static_cast<double>(discreteTex), static_cast<double>(discreteRoot) * (2.0 / 3.0), static_cast<double>(mib * 2u));
    EXPECT_NEAR(static_cast<double>(discreteGeom), static_cast<double>(discreteRoot) * (1.0 / 3.0), static_cast<double>(mib * 2u));

    // UMA with same available bytes uses lower UMA fraction (45%), auto-scaling both domain children down.
    coord->UpdateHardwareMemory({.valid           = true,
                                 .budgetBytes     = 6144ull * mib,
                                 .usageBytes      = 1024ull * mib,
                                 .availableBytes  = 4096ull * mib,
                                 .isUnifiedMemory = true});
    const uint64_t umaRoot = reg->GetSnapshot(BudgetRootNames::GPU_VRAM)->hardCap;
    EXPECT_LT(umaRoot, discreteRoot);
    EXPECT_LT(reg->GetSnapshot(textures)->hardCap, discreteTex);
    EXPECT_LT(reg->GetSnapshot(geometry)->hardCap, discreteGeom);
}

TEST_F(BudgetCoordinatorTest, MultiSignalPressureEscalatesPressureStateAndRecoversWithHysteresis)
{
    BudgetProfile profile          = BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH);
    profile.pressureEscalateFrames = 2;
    profile.pressureRecoverFrames  = 4;
    profile.vramOverrideTotalMiB   = 100;

    auto *coord = BudgetCoordinator::Get();
    auto *reg   = BudgetRegistry::Get();
    coord->Init(profile);

    // Domain attaches a child pool under VRAM root and pushes VRAM to 95% (HIGH pressure).
    const auto texPool = reg->RegisterPool(DOMAIN_VRAM_TEXTURES, BudgetKind::CAPACITY,
                                           {.weight = 1.0F, .reclaimPriority = 10, .canBorrowSlack = true, .deriveCapFromParent = true},
                                           coord->GetVramRootPool());
    ASSERT_NE(texPool, INVALID_BUDGET_POOL);

    const uint64_t mib = 1024ull * 1024ull;
    auto           res = reg->TryReserve(texPool, 95ull * mib);
    ASSERT_TRUE(res.IsValid());
    ASSERT_TRUE(reg->Commit(res));

    const ThermalSnapshot hot{.status = ThermalStatus::SEVERE, .headroom = 0.25F};
    // 1st frame: hysteresis prevents immediate jump on non-critical HIGH.
    coord->UpdateFrame({.frameIndex = 1, .cpuFrameMs = 17.0F}, &hot);
    // 2nd frame: escalates to HIGH across VRAM, CPU, and Thermal.
    coord->UpdateFrame({.frameIndex = 2, .cpuFrameMs = 17.0F}, &hot);

    const auto highState = coord->GetPressureState();
    EXPECT_GE(highState.vramPressure, BudgetPressureLevel::HIGH);
    EXPECT_GE(highState.cpuPressure, BudgetPressureLevel::HIGH);
    EXPECT_GE(highState.thermalPressure, BudgetPressureLevel::HIGH);
    EXPECT_LE(highState.vramScale, 0.50F);
    EXPECT_LE(highState.computeScale, 0.50F);
    EXPECT_GE(highState.forcedMinDetailTier, 1u);
    EXPECT_NE(highState.vramReclaimAction, BudgetReclaimAction::NONE);

    // Release VRAM and cool down; recovery steps down gradually after recoverFrames.
    reg->Release(texPool, 80ull * mib);
    const ThermalSnapshot cool{.status = ThermalStatus::NONE, .headroom = 1.0F};
    for (uint64_t f = 3; f <= 5; ++f) {
        coord->UpdateFrame({.frameIndex = f, .cpuFrameMs = 6.0F}, &cool);
    }
    EXPECT_GT(static_cast<uint8_t>(coord->GetPressureState().overallPressure), static_cast<uint8_t>(BudgetPressureLevel::NOMINAL));

    for (uint64_t f = 6; f <= 30; ++f) {
        coord->UpdateFrame({.frameIndex = f, .cpuFrameMs = 6.0F}, &cool);
    }
    const auto recovered = coord->GetPressureState();
    EXPECT_EQ(recovered.overallPressure, BudgetPressureLevel::NOMINAL);
    EXPECT_FLOAT_EQ(recovered.vramScale, 1.0F);
    EXPECT_FLOAT_EQ(recovered.ramScale, 1.0F);
    EXPECT_FLOAT_EQ(recovered.computeScale, 1.0F);
    EXPECT_EQ(recovered.forcedMinDetailTier, 0u);
    EXPECT_EQ(recovered.vramReclaimAction, BudgetReclaimAction::NONE);
}

TEST_F(BudgetCoordinatorTest, ConcurrentCoordinatorHardwareAndFrameUpdatesStayCoherent)
{
    auto *coord = BudgetCoordinator::Get();
    auto *reg   = BudgetRegistry::Get();
    coord->Init(BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH));

    const auto textures = reg->RegisterPool(DOMAIN_VRAM_TEXTURES, BudgetKind::CAPACITY,
                                            {.weight = 0.60F, .reclaimPriority = 10, .canBorrowSlack = true, .deriveCapFromParent = true},
                                            coord->GetVramRootPool());
    const auto geometry = reg->RegisterPool(DOMAIN_VRAM_GEOMETRY, BudgetKind::CAPACITY,
                                            {.weight = 0.40F, .reclaimPriority = 20, .canBorrowSlack = true, .deriveCapFromParent = true},
                                            coord->GetVramRootPool());
    ASSERT_NE(textures, INVALID_BUDGET_POOL);
    ASSERT_NE(geometry, INVALID_BUDGET_POOL);

    const uint64_t mib = 1024ull * 1024ull;
    std::thread    renderThread([&] {
        for (int i = 0; i < 60; ++i) {
            coord->UpdateHardwareMemory({.valid           = true,
                                            .budgetBytes     = 4096ull * mib,
                                            .usageBytes      = 1024ull * mib,
                                            .availableBytes  = (2048ull + static_cast<uint64_t>(i * 8)) * mib,
                                            .isUnifiedMemory = false});
        }
    });
    std::thread mainThread([&] {
        for (uint64_t f = 1; f <= 60; ++f) {
            coord->UpdateFrame({.frameIndex = f, .cpuFrameMs = 10.0F, .gpuFrameMs = 9.0F});
            const auto state = coord->GetPressureState();
            EXPECT_GE(state.computeScale, 0.25F);
            EXPECT_LE(state.computeScale, 1.0F);
        }
    });
    renderThread.join();
    mainThread.join();

    const auto texSnap  = reg->GetSnapshot(textures);
    const auto geomSnap = reg->GetSnapshot(geometry);
    ASSERT_TRUE(texSnap.has_value());
    ASSERT_TRUE(geomSnap.has_value());
    EXPECT_GT(texSnap->hardCap, geomSnap->hardCap);
}
