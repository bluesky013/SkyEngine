//
// Unit tests for engine/framework/budget (BudgetProfile reflection, presets,
// BudgetCoordinator VRAM partitioning, CVar lifecycle, and pressure directives).
//

#include <core/archive/StreamArchive.h>
#include <core/budget/BudgetRegistry.h>
#include <core/console/CVar.h>
#include <core/console/CommandRegistry.h>
#include <framework/budget/BudgetCoordinator.h>
#include <framework/budget/BudgetProfile.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>

#include <gtest/gtest.h>
#include <sstream>
#include <thread>

using namespace sky;

namespace {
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
    EXPECT_NE(node->members.find("vramTextureWeight"), node->members.end());
    EXPECT_NE(node->members.find("animCpuBudgetMs"), node->members.end());
    EXPECT_NE(node->members.find("maxActiveParticles"), node->members.end());

    const BudgetProfile mobile = BudgetProfile::MakePreset(BudgetPreset::MOBILE_LOW);
    EXPECT_LT(mobile.maxActiveParticles, BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH).maxActiveParticles);
    EXPECT_LT(mobile.maxFullRateAnimations, BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH).maxFullRateAnimations);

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

TEST_F(BudgetCoordinatorTest, SymmetricInitShutdownManagesSingleOwnerCvarsAndLiveOverride)
{
    auto *coord = BudgetCoordinator::Get();
    auto *cmds  = CommandRegistry::Get();

    EXPECT_EQ(cmds->FindCVar("budget.particles.maxActive"), nullptr);

    coord->Init(BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH));
    auto *cvar = cmds->FindCVar("budget.particles.maxActive");
    ASSERT_NE(cvar, nullptr);
    ASSERT_TRUE(cvar->SetFromString("12345"));

    coord->UpdateFrame({.frameIndex = 1, .cpuFrameMs = 8.0F});
    const auto snap = BudgetRegistry::Get()->GetSnapshot(BudgetNames::COUNT_PARTICLES_ACTIVE);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->hardCap, 12345u);

    coord->Shutdown();
    EXPECT_EQ(cmds->FindCVar("budget.particles.maxActive"), nullptr);

    // Re-init works cleanly without duplicate CVar conflicts.
    coord->Init(BudgetProfile::MakePreset(BudgetPreset::MOBILE_HIGH));
    EXPECT_NE(cmds->FindCVar("budget.particles.maxActive"), nullptr);
}

TEST_F(BudgetCoordinatorTest, HardwareVramPartitioningRespectsDiscreteUmaAndFallback)
{
    auto *coord = BudgetCoordinator::Get();
    auto *reg   = BudgetRegistry::Get();
    coord->Init(BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH));

    // Invalid query uses fallback total (1024 MiB).
    coord->UpdateHardwareMemory({.valid = false});
    const uint64_t mib = 1024ull * 1024ull;
    EXPECT_EQ(reg->GetSnapshot(BudgetNames::GPU_VRAM)->hardCap, 1024ull * mib);

    // Discrete 4096 MiB available -> 70% = 2867.2 MiB, textures get 50% weight.
    coord->UpdateHardwareMemory({.valid           = true,
                                 .budgetBytes     = 6144ull * mib,
                                 .usageBytes      = 1024ull * mib,
                                 .availableBytes  = 4096ull * mib,
                                 .isUnifiedMemory = false});
    const uint64_t discreteRoot = reg->GetSnapshot(BudgetNames::GPU_VRAM)->hardCap;
    const uint64_t discreteTex  = reg->GetSnapshot(BudgetNames::GPU_VRAM_TEXTURES)->hardCap;
    EXPECT_GT(discreteRoot, 2500ull * mib);
    EXPECT_NEAR(static_cast<double>(discreteTex), static_cast<double>(discreteRoot) * 0.5, static_cast<double>(mib * 2u));

    // UMA with same available bytes uses lower UMA fraction (45%).
    coord->UpdateHardwareMemory({.valid           = true,
                                 .budgetBytes     = 6144ull * mib,
                                 .usageBytes      = 1024ull * mib,
                                 .availableBytes  = 4096ull * mib,
                                 .isUnifiedMemory = true});
    const uint64_t umaRoot = reg->GetSnapshot(BudgetNames::GPU_VRAM)->hardCap;
    EXPECT_LT(umaRoot, discreteRoot);
}

TEST_F(BudgetCoordinatorTest, MultiSignalPressureEscalatesDirectivesAndRecoversWithHysteresis)
{
    BudgetProfile profile         = BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH);
    profile.pressureEscalateFrames = 2;
    profile.pressureRecoverFrames  = 4;
    profile.vramOverrideTotalMiB   = 100;

    auto *coord = BudgetCoordinator::Get();
    auto *reg   = BudgetRegistry::Get();
    coord->Init(profile);

    // Push VRAM to ~95% (HIGH pressure) via texture borrowing.
    const uint64_t mib = 1024ull * 1024ull;
    auto           res = reg->TryReserve(coord->GetVramTexturesPool(), 95ull * mib);
    ASSERT_TRUE(res.IsValid());
    ASSERT_TRUE(reg->Commit(res));

    const ThermalSnapshot hot{.status = ThermalStatus::SEVERE, .headroom = 0.25F};
    // 1st frame: hysteresis prevents immediate jump on non-critical HIGH.
    coord->UpdateFrame({.frameIndex = 1, .cpuFrameMs = 17.0F}, &hot);
    // 2nd frame: escalates to HIGH across VRAM, CPU, and Thermal.
    coord->UpdateFrame({.frameIndex = 2, .cpuFrameMs = 17.0F}, &hot);

    const auto highDir = coord->GetDirective();
    EXPECT_GE(highDir.vramPressure, BudgetPressureLevel::HIGH);
    EXPECT_GE(highDir.thermalPressure, BudgetPressureLevel::HIGH);
    EXPECT_GE(highDir.textureMipBias, 1.0F);
    EXPECT_GE(highDir.meshLodBias, 1.0F);
    EXPECT_LE(highDir.particleRateScale, 0.50F);
    EXPECT_LE(highDir.animFullRateRatio, 0.50F);
    EXPECT_GE(highDir.animMaxDetailTier, 1u);
    EXPECT_NE(highDir.vramReclaimAction, BudgetReclaimAction::NONE);

    // Release VRAM and cool down; recovery should step down gradually after recoverFrames.
    reg->Release(coord->GetVramTexturesPool(), 80ull * mib);
    const ThermalSnapshot cool{.status = ThermalStatus::NONE, .headroom = 1.0F};
    for (uint64_t f = 3; f <= 5; ++f) {
        coord->UpdateFrame({.frameIndex = f, .cpuFrameMs = 6.0F}, &cool);
    }
    // Still elevated/high before full multi-step hysteresis completes.
    EXPECT_GT(static_cast<uint8_t>(coord->GetDirective().overallPressure), static_cast<uint8_t>(BudgetPressureLevel::NOMINAL));

    for (uint64_t f = 6; f <= 30; ++f) {
        coord->UpdateFrame({.frameIndex = f, .cpuFrameMs = 6.0F}, &cool);
    }
    const auto recovered = coord->GetDirective();
    EXPECT_EQ(recovered.overallPressure, BudgetPressureLevel::NOMINAL);
    EXPECT_FLOAT_EQ(recovered.textureMipBias, 0.0F);
    EXPECT_FLOAT_EQ(recovered.meshLodBias, 0.0F);
    EXPECT_FLOAT_EQ(recovered.particleRateScale, 1.0F);
    EXPECT_FLOAT_EQ(recovered.animFullRateRatio, 1.0F);
    EXPECT_EQ(recovered.animMaxDetailTier, 0u);
}

TEST_F(BudgetCoordinatorTest, VramBucketPriorityAndConcurrentCoordinatorUpdates)
{
    auto *coord = BudgetCoordinator::Get();
    auto *reg   = BudgetRegistry::Get();
    coord->Init(BudgetProfile::MakePreset(BudgetPreset::DESKTOP_HIGH));

    const auto texSnap  = reg->GetSnapshot(BudgetNames::GPU_VRAM_TEXTURES);
    const auto geomSnap = reg->GetSnapshot(BudgetNames::GPU_VRAM_GEOMETRY);
    ASSERT_TRUE(texSnap.has_value());
    ASSERT_TRUE(geomSnap.has_value());
    EXPECT_LT(texSnap->reclaimPriority, geomSnap->reclaimPriority);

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
            coord->UpdateFrame({.frameIndex = f, .cpuFrameMs = 10.0F, .animCpuMs = 1.0F});
            const auto d = coord->GetDirective();
            EXPECT_GE(d.particleRateScale, 0.25F);
            EXPECT_LE(d.particleRateScale, 1.0F);
        }
    });
    renderThread.join();
    mainThread.join();
}
