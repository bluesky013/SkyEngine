#include <aurora/renderer/AuroraBudgetNames.h>
#include <aurora/renderer/streaming/TextureStreamingPolicy.h>
#include <aurora/renderer/streaming/WholeTextureResidencyBackend.h>
#include <core/budget/BudgetRegistry.h>

#include <array>
#include <memory>
#include <span>

#include <gtest/gtest.h>

using namespace sky;
using namespace sky::aurora;

namespace {

    TextureStreamingCandidate
    MakeTexture(uint32_t seed, uint32_t width, uint32_t height, uint32_t mipLevels, uint32_t fallbackMip, uint64_t fullBytes, uint64_t fallbackBytes)
    {
        TextureStreamingCandidate texture;
        texture.key              = RenderResourceKey{Uuid::CreateWithSeed(seed), 1, 1, 1, ResidencyLevel::UNLOADED};
        texture.width            = width;
        texture.height           = height;
        texture.mipLevels        = mipLevels;
        texture.fallbackMip      = fallbackMip;
        texture.uvArea           = 1.0F;
        texture.localSurfaceArea = 1.0F;
        texture.fullBytes        = fullBytes;
        texture.fallbackBytes    = fallbackBytes;
        return texture;
    }

    TextureStreamingInstance MakeInstance(float worldUnitsPerPixel, float scale = 1.0F, float coverage = 1.0F)
    {
        TextureStreamingInstance instance;
        instance.worldUnitsPerPixel = worldUnitsPerPixel;
        instance.scaleFactor        = scale;
        instance.screenCoverage     = coverage;
        return instance;
    }

    DeviceMemoryInfo MakeMemory(uint64_t available, bool uma = false, uint64_t budget = 0)
    {
        DeviceMemoryInfo info;
        info.valid           = true;
        info.budgetBytes     = budget;
        info.usageBytes      = 0;
        info.availableBytes  = available;
        info.isUnifiedMemory = uma;
        info.source          = MemoryBudgetSource::NATIVE_BUDGET;
        return info;
    }

    uint32_t RequiredMipFor(const TextureStreamingCandidate &source, float scale, float worldUnitsPerPixel)
    {
        TextureStreamingConfig config;
        config.residentCapOverrideBytes = 1ull << 30;
        config.downgradeFrames          = 0;
        config.unloadFrames             = 0;

        TextureStreamingPolicy policy(config);
        auto                   texture = source;
        texture.fallbackMip            = 0;
        texture.fallbackBytes          = 0;
        texture.instances.push_back(MakeInstance(worldUnitsPerPixel, scale));

        const auto plan = policy.Update({0}, std::span(&texture, 1), {});
        return plan.requests.empty() ? 0u : plan.requests.front().requiredMip;
    }

    class FakeBackend : public ITextureResidencyBackend {
    public:
        FakeBackend(ResidencyGranularity granularity, bool accept) : granularity_(granularity), accept_(accept)
        {
        }

        ResidencyGranularity GetGranularity() const override
        {
            return granularity_;
        }

        bool Request(const ResidencyRequest &request) override
        {
            requests.push_back(request);
            return accept_;
        }

        void Release(const RenderResourceKey &key) override
        {
            releases.push_back(key);
        }
        void Tick(uint64_t) override
        {
        }
        TextureStreamingStats GetStats() const override
        {
            return {};
        }

        std::vector<ResidencyRequest>  requests;
        std::vector<RenderResourceKey> releases;

    private:
        ResidencyGranularity granularity_;
        bool                 accept_;
    };

} // namespace

TEST(TextureStreamingCap, DerivesFromOverrideMemoryAndFallback)
{
    TextureStreamingConfig config;
    config.minResidentCapBytes      = 100;
    config.maxResidentCapBytes      = 1000;
    config.residentFractionDiscrete = 0.5F;
    config.residentFractionUma      = 0.25F;

    auto info = MakeMemory(1500, false, 2000);
    EXPECT_EQ(DeriveTextureStreamingCap(config, info), 750u);

    info.isUnifiedMemory = true;
    EXPECT_EQ(DeriveTextureStreamingCap(config, info), 375u);

    config.residentCapOverrideBytes = 123;
    EXPECT_EQ(DeriveTextureStreamingCap(config, info), 123u);

    config.residentCapOverrideBytes = 0;
    info.valid                      = false;
    EXPECT_EQ(DeriveTextureStreamingCap(config, info), config.fallbackResidentCapBytes);

    info.valid           = true;
    info.isUnifiedMemory = false;
    info.availableBytes  = 50;
    EXPECT_EQ(DeriveTextureStreamingCap(config, info), 50u);
}

TEST(TextureStreamingPolicy, RequiredMipUsesUvDensityAndScale)
{
    const auto texture = MakeTexture(1, 4096, 4096, 13, 4, 16ull << 20, 1ull << 20);

    EXPECT_EQ(RequiredMipFor(texture, 1.0F, 1.0F / 1024.0F), 2u);
    EXPECT_EQ(RequiredMipFor(texture, 2.0F, 1.0F / 1024.0F), 1u);
    EXPECT_EQ(RequiredMipFor(texture, 1.0F, 1.0F / 64.0F), 6u);
}

TEST(TextureStreamingPolicy, FallbackFirstThenFullUpgrade)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1ull << 30;

    TextureStreamingPolicy policy(config);
    auto                   texture = MakeTexture(2, 4096, 4096, 13, 4, 16ull << 20, 1ull << 20);
    texture.instances.push_back(MakeInstance(1.0F / 1024.0F));

    auto plan = policy.Update({0}, std::span(&texture, 1), {});
    ASSERT_EQ(plan.requests.size(), 1u);
    EXPECT_EQ(plan.requests.front().key.residency, ResidencyLevel::FALLBACK);
    EXPECT_EQ(plan.requests.front().requiredMip, 4u);

    texture.residentLevel = ResidencyLevel::FALLBACK;
    texture.residentMip   = 4;
    texture.residentBytes = texture.fallbackBytes;
    plan                  = policy.Update({1}, std::span(&texture, 1), {});
    ASSERT_EQ(plan.requests.size(), 1u);
    EXPECT_EQ(plan.requests.front().key.residency, ResidencyLevel::FULL);
    EXPECT_EQ(plan.requests.front().requiredMip, 2u);
    EXPECT_EQ(plan.stats.upgrades, 1u);
    EXPECT_EQ(plan.stats.residentFallbackBytes, texture.fallbackBytes);
    EXPECT_EQ(plan.stats.residentFallbackTextures, 1u);

    texture.residentLevel = ResidencyLevel::FULL;
    texture.residentMip   = 0;
    texture.residentBytes = texture.fullBytes;
    plan                  = policy.Update({2}, std::span(&texture, 1), {});
    EXPECT_TRUE(plan.requests.empty());
    EXPECT_EQ(plan.stats.residentFullBytes, texture.fullBytes);
    EXPECT_EQ(plan.stats.residentFullTextures, 1u);
}

TEST(TextureStreamingPolicy, HysteresisDelaysDowngrade)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1ull << 30;
    config.downgradeFrames          = 3;
    config.unloadFrames             = 5;

    TextureStreamingPolicy policy(config);
    auto                   texture = MakeTexture(3, 4096, 4096, 13, 4, 16ull << 20, 1ull << 20);
    texture.instances.push_back(MakeInstance(1.0F / 1024.0F));
    texture.residentLevel = ResidencyLevel::FALLBACK;
    texture.residentMip   = 4;
    texture.residentBytes = texture.fallbackBytes;

    auto plan = policy.Update({0}, std::span(&texture, 1), {});
    ASSERT_EQ(plan.requests.size(), 1u);
    EXPECT_EQ(plan.requests.front().key.residency, ResidencyLevel::FULL);
    EXPECT_EQ(plan.requests.front().requiredMip, 2u);

    texture.instances[0] = MakeInstance(1.0F / 64.0F);
    for (uint32_t frame = 1; frame <= 3; ++frame) {
        plan = policy.Update({frame}, std::span(&texture, 1), {});
        if (frame < 3) {
            ASSERT_EQ(plan.requests.size(), 1u);
            EXPECT_EQ(plan.requests.front().key.residency, ResidencyLevel::FULL);
            EXPECT_EQ(plan.requests.front().requiredMip, 2u);
        } else {
            EXPECT_TRUE(plan.requests.empty());
            EXPECT_EQ(plan.stats.downgrades, 1u);
        }
    }
}

TEST(TextureStreamingPolicy, DefersWhenBudgetFull)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1ull << 20;
    config.minResidentFrames        = 0;
    config.downgradeFrames          = 0;
    config.unloadFrames             = 0;

    TextureStreamingPolicy policy(config);
    auto                   first  = MakeTexture(3, 1024, 1024, 11, 0, 1ull << 20, 0);
    auto                   second = MakeTexture(4, 1024, 1024, 11, 0, 1ull << 20, 0);
    first.instances.push_back(MakeInstance(1.0F / 1024.0F));
    second.instances.push_back(MakeInstance(1.0F / 1024.0F));

    std::array<TextureStreamingCandidate, 2> textures{first, second};
    const auto                               plan = policy.Update({0}, textures, {});
    EXPECT_EQ(plan.requests.size(), 1u);
    EXPECT_EQ(plan.stats.deferrals, 1u);
    EXPECT_EQ(plan.stats.fullDeferrals, 1u);
}

TEST(TextureStreamingPolicy, DefersWhenReadBudgetFull)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1ull << 30;
    config.readBytesPerFrame        = 1024;
    config.downgradeFrames          = 0;
    config.unloadFrames             = 0;

    TextureStreamingPolicy policy(config);
    auto                   first  = MakeTexture(11, 1024, 1024, 11, 0, 1ull << 20, 0);
    auto                   second = MakeTexture(12, 1024, 1024, 11, 0, 1ull << 20, 0);
    first.instances.push_back(MakeInstance(1.0F / 1024.0F));
    second.instances.push_back(MakeInstance(1.0F / 1024.0F));
    first.readBytes  = 1024;
    second.readBytes = 1024;

    std::array<TextureStreamingCandidate, 2> textures{first, second};
    const auto                               plan = policy.Update({0}, textures, {});
    EXPECT_EQ(plan.requests.size(), 1u);
    EXPECT_EQ(plan.stats.readBytesThisFrame, 1024u);
    EXPECT_EQ(plan.stats.deferrals, 1u);
}

TEST(TextureStreamingPolicy, EvictsUnneededLeastRecent)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1ull << 20;
    config.minResidentFrames        = 0;
    config.downgradeFrames          = 0;
    config.unloadFrames             = 0;

    TextureStreamingPolicy policy(config);
    auto                   resident = MakeTexture(5, 1024, 1024, 11, 0, 1ull << 20, 0);
    resident.residentLevel          = ResidencyLevel::FULL;
    resident.residentBytes          = 1ull << 20;
    resident.lastUsedFrame          = 1;

    auto wanted = MakeTexture(6, 1024, 1024, 11, 0, 1ull << 20, 0);
    wanted.instances.push_back(MakeInstance(1.0F / 1024.0F));

    std::array<TextureStreamingCandidate, 2> textures{resident, wanted};
    const auto                               plan = policy.Update({1}, textures, {});
    ASSERT_EQ(plan.evictions.size(), 1u);
    EXPECT_EQ(plan.evictions.front().key.product, resident.key.product);
    EXPECT_EQ(plan.evictions.front().key.residency, ResidencyLevel::FULL);
    ASSERT_EQ(plan.requests.size(), 1u);
    EXPECT_EQ(plan.requests.front().key.product, wanted.key.product);
}

TEST(TextureStreamingPolicy, AlwaysResidentBypassesBudget)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1;
    config.downgradeFrames          = 0;
    config.unloadFrames             = 0;

    TextureStreamingPolicy policy(config);
    auto                   texture = MakeTexture(7, 1024, 1024, 11, 0, 1ull << 20, 0);
    texture.alwaysResident         = true;
    texture.instances.push_back(MakeInstance(1.0F / 1024.0F));

    const auto plan = policy.Update({0}, std::span(&texture, 1), {});
    ASSERT_EQ(plan.requests.size(), 1u);
    EXPECT_EQ(plan.requests.front().key.residency, ResidencyLevel::FULL);
    EXPECT_TRUE(plan.evictions.empty());
    EXPECT_EQ(plan.stats.deferrals, 0u);
}

TEST(TextureStreamingPolicy, DoesNotRequestSatisfiedResident)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1ull << 30;

    TextureStreamingPolicy policy(config);
    auto                   texture = MakeTexture(8, 1024, 1024, 11, 0, 1ull << 20, 0);
    texture.residentLevel          = ResidencyLevel::FULL;
    texture.residentBytes          = 1ull << 20;
    texture.instances.push_back(MakeInstance(1.0F / 1024.0F));

    const auto plan = policy.Update({0}, std::span(&texture, 1), {});
    EXPECT_TRUE(plan.requests.empty());
    EXPECT_TRUE(plan.evictions.empty());
}

TEST(TextureStreamingManager, BackendSeamReportsGranularity)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1ull << 30;

    auto                    backend = std::make_unique<FakeBackend>(ResidencyGranularity::PAGE, true);
    auto                   *raw     = backend.get();
    TextureStreamingManager manager(config, std::move(backend));

    auto texture = MakeTexture(9, 1024, 1024, 11, 0, 1ull << 20, 0);
    texture.instances.push_back(MakeInstance(1.0F / 1024.0F));

    const auto stats = manager.Update({0}, std::span(&texture, 1), {});
    EXPECT_EQ(stats.granularity, ResidencyGranularity::PAGE);
    ASSERT_EQ(raw->requests.size(), 1u);
    EXPECT_EQ(raw->requests.front().key.product, texture.key.product);
}

TEST(TextureStreamingManager, BackendRejectionCountsAsDeferral)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1ull << 30;

    auto                    backend = std::make_unique<FakeBackend>(ResidencyGranularity::WHOLE_TEXTURE, false);
    auto                   *raw     = backend.get();
    TextureStreamingManager manager(config, std::move(backend));

    auto texture = MakeTexture(10, 1024, 1024, 11, 0, 1ull << 20, 0);
    texture.instances.push_back(MakeInstance(1.0F / 1024.0F));

    const auto stats = manager.Update({0}, std::span(&texture, 1), {});
    EXPECT_EQ(stats.granularity, ResidencyGranularity::WHOLE_TEXTURE);
    EXPECT_EQ(stats.deferrals, 1u);
    EXPECT_EQ(raw->requests.size(), 1u);
}

TEST(TextureStreamingPolicy, InPlaceDowngradeLoadsFallbackBeforeReleasingFull)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 2000000;

    TextureStreamingPolicy policy(config);
    auto                   texture = MakeTexture(13, 4096, 4096, 13, 4, 1900000, 50000);
    texture.instances.push_back(MakeInstance(1.0F / 64.0F));
    texture.residentLevel  = ResidencyLevel::FULL;
    texture.fullResident   = true;
    texture.residentMip    = 0;
    texture.residentBytes  = texture.fullBytes;

    auto plan = policy.Update({0}, std::span(&texture, 1), {});
    ASSERT_EQ(plan.requests.size(), 1u);
    EXPECT_EQ(plan.requests.front().key.residency, ResidencyLevel::FALLBACK);
    EXPECT_TRUE(plan.evictions.empty());

    texture.fallbackResident = true;
    texture.residentBytes    = texture.fullBytes + texture.fallbackBytes;
    plan                     = policy.Update({1}, std::span(&texture, 1), {});
    EXPECT_TRUE(plan.requests.empty());
    ASSERT_EQ(plan.evictions.size(), 1u);
    EXPECT_EQ(plan.evictions.front().key.residency, ResidencyLevel::FULL);
}

TEST(TextureStreamingPolicy, PriorityDeficitRanksSharperNeededTexturesHigher)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1ull << 30;
    config.readBytesPerFrame        = 64ull << 20;
    config.downgradeFrames          = 0;
    config.unloadFrames             = 0;

    TextureStreamingPolicy policy(config);
    // Both currently at mip 4 (FALLBACK); sharp needs mip 0 (deficit 4), coarse needs mip 3 (deficit 1).
    auto sharp  = MakeTexture(20, 4096, 4096, 13, 4, 16ull << 20, 1ull << 20);
    auto coarse = MakeTexture(21, 4096, 4096, 13, 4, 16ull << 20, 1ull << 20);
    sharp.residentLevel  = ResidencyLevel::FALLBACK;
    sharp.residentMip    = 4;
    sharp.residentBytes  = sharp.fallbackBytes;
    coarse.residentLevel = ResidencyLevel::FALLBACK;
    coarse.residentMip   = 4;
    coarse.residentBytes = coarse.fallbackBytes;

    sharp.instances.push_back(MakeInstance(1.0F / 4096.0F, 1.0F, 0.5F));  // requiredMip = 0
    coarse.instances.push_back(MakeInstance(1.0F / 512.0F, 1.0F, 0.5F));  // requiredMip = 3

    std::array<TextureStreamingCandidate, 2> textures{coarse, sharp};
    const auto                               plan = policy.Update({0}, textures, {});
    ASSERT_EQ(plan.requests.size(), 2u);
    EXPECT_EQ(plan.requests[0].key.product, sharp.key.product);
    EXPECT_GT(plan.requests[0].priority, plan.requests[1].priority);
}

TEST(TextureStreamingPolicy, InFlightPendingBytesAndUpgradePeakPreventOvershoot)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1000;
    config.minResidentFrames        = 0;
    config.downgradeFrames          = 0;
    config.unloadFrames             = 0;

    TextureStreamingPolicy policy(config);
    // First texture has 600 bytes already pending in-flight; second needs 500 -> 600 + 500 > 1000 must defer.
    auto inflight         = MakeTexture(22, 1024, 1024, 11, 0, 600, 0);
    inflight.pendingLevel = ResidencyLevel::FULL;
    inflight.pendingBytes = 600;
    inflight.instances.push_back(MakeInstance(1.0F / 1024.0F));

    auto second = MakeTexture(23, 1024, 1024, 11, 0, 500, 0);
    second.instances.push_back(MakeInstance(1.0F / 1024.0F));

    std::array<TextureStreamingCandidate, 2> textures{inflight, second};
    auto                                     plan = policy.Update({0}, textures, {});
    EXPECT_TRUE(plan.requests.empty());
    EXPECT_EQ(plan.stats.deferrals, 1u);
    EXPECT_EQ(plan.stats.inFlightBytes, 600u);

    // Upgrade peak check: FALLBACK (300) + FULL (800) = 1100 > cap (1000) must defer until room exists.
    TextureStreamingPolicy upgradePolicy(config);
    auto                   upgrading = MakeTexture(24, 1024, 1024, 11, 4, 800, 300);
    upgrading.residentLevel          = ResidencyLevel::FALLBACK;
    upgrading.fallbackResident       = true;
    upgrading.residentMip            = 4;
    upgrading.residentBytes          = 300;
    upgrading.instances.push_back(MakeInstance(1.0F / 1024.0F));

    plan = upgradePolicy.Update({0}, std::span(&upgrading, 1), {});
    EXPECT_TRUE(plan.requests.empty());
    EXPECT_EQ(plan.stats.fullDeferrals, 1u);
}

TEST(TextureStreamingPolicy, MinResidentFramesProtectsYoungTextureFromEarlyEviction)
{
    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1000;
    config.minResidentFrames        = 30;
    config.downgradeFrames          = 0;
    config.unloadFrames             = 0;

    TextureStreamingPolicy policy(config);
    auto                   young = MakeTexture(25, 1024, 1024, 11, 0, 1000, 0);
    young.residentLevel          = ResidencyLevel::FULL;
    young.residentBytes          = 1000;
    young.lastUsedFrame          = 10;

    auto wanted = MakeTexture(26, 1024, 1024, 11, 0, 1000, 0);
    wanted.instances.push_back(MakeInstance(1.0F / 1024.0F));

    std::array<TextureStreamingCandidate, 2> textures{young, wanted};
    // Frame 25: age = 25 - 10 = 15 < 30 -> protected from eviction.
    auto plan = policy.Update({25}, textures, {});
    EXPECT_TRUE(plan.evictions.empty());
    EXPECT_TRUE(plan.requests.empty());

    // Frame 40: age = 40 - 10 = 30 >= 30 -> eligible for eviction, allowing wanted texture in.
    plan = policy.Update({40}, textures, {});
    ASSERT_EQ(plan.evictions.size(), 1u);
    EXPECT_EQ(plan.evictions.front().key.product, young.key.product);
    ASSERT_EQ(plan.requests.size(), 1u);
    EXPECT_EQ(plan.requests.front().key.product, wanted.key.product);
}

TEST(TextureStreamingPolicy, BudgetRegistryPressureRaisesMipBiasAndReclaimsTexturesBeforeGeometry)
{
    auto *reg = BudgetRegistry::Get();
    reg->ResetForTesting();
    auto pools = RegisterAuroraBudgetPools(1000, 100, 0);
    ASSERT_NE(pools.vramTextures, INVALID_BUDGET_POOL);
    ASSERT_NE(pools.vramGeometry, INVALID_BUDGET_POOL);

    // Textures borrows slack (700/500), geometry uses 200 (total = 900 > root softCap 850 -> parent excess 50).
    auto texRes  = reg->TryReserve(pools.vramTextures, 700);
    auto geomRes = reg->TryReserve(pools.vramGeometry, 200);
    ASSERT_TRUE(texRes.IsValid());
    ASSERT_TRUE(geomRes.IsValid());
    ASSERT_TRUE(reg->Commit(texRes));
    ASSERT_TRUE(reg->Commit(geomRes));

    // Geometry must NOT be asked to reclaim while textures holds returnable slack.
    EXPECT_EQ(reg->ComputeReclaimTarget(pools.vramGeometry).reclaimBytes, 0u);
    EXPECT_GT(reg->ComputeReclaimTarget(pools.vramTextures).reclaimBytes, 0u);

    BudgetPressureState highPressure;
    highPressure.vramPressure      = BudgetPressureLevel::HIGH;
    highPressure.overallPressure   = BudgetPressureLevel::HIGH;
    highPressure.vramReclaimAction = BudgetReclaimAction::STEP_DOWN_QUALITY;
    reg->SetPressureState(highPressure);

    TextureStreamingConfig config;
    config.minResidentFrames = 0;
    config.downgradeFrames   = 0;
    config.unloadFrames      = 0;
    TextureStreamingPolicy policy(config);
    policy.SetBudgetPool(pools.vramTextures);

    auto unneeded          = MakeTexture(27, 1024, 1024, 11, 0, 200, 0);
    unneeded.residentLevel = ResidencyLevel::FULL;
    unneeded.residentBytes = 200;
    unneeded.lastUsedFrame = 0;

    const auto plan = policy.Update({10}, std::span(&unneeded, 1), {});
    EXPECT_GE(plan.stats.effectiveMipBias, 1.0F);
    EXPECT_GT(plan.stats.reclaimTargetBytes, 0u);
    ASSERT_EQ(plan.evictions.size(), 1u);
    EXPECT_EQ(plan.evictions.front().key.product, unneeded.key.product);

    reg->Release(pools.vramTextures, 700);
    reg->Release(pools.vramGeometry, 200);
    UnregisterAuroraBudgetPools(pools);
    reg->ResetForTesting();
}

TEST(TextureStreamingPolicy, ManagerEvictsBeforeRequestingWhenBudgetPoolIsFull)
{
    auto *reg = BudgetRegistry::Get();
    reg->ResetForTesting();
    const auto pool = reg->RegisterPool(AuroraBudgetNames::GPU_VRAM_TEXTURES, BudgetKind::CAPACITY, {.softCap = 64, .hardCap = 64});
    ASSERT_NE(pool, INVALID_BUDGET_POOL);

    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 64;
    config.minResidentFrames        = 0;
    config.downgradeFrames          = 0;
    config.unloadFrames             = 0;

    auto backend = std::make_unique<WholeTextureResidencyBackend>(config, nullptr);
    auto *rawBackend = backend.get();
    TextureStreamingManager manager(config, std::move(backend));
    manager.SetBudgetPool(pool);

    const auto makeSrc = [](uint32_t seed) {
        StreamingTextureSource src;
        src.texture   = Uuid::CreateWithSeed(seed);
        src.key       = RenderResourceKey{src.texture, 1, 3, 1, ResidencyLevel::FULL};
        src.width     = 4;
        src.height    = 4;
        src.mipLevels = 1;
        src.fullBytes = 64;
        src.read      = [key = src.key](ResidencyLevel level, uint64_t revision) -> std::variant<RendererError, RenderResourcePayload> {
            RenderResourcePayload payload;
            payload.resource          = key;
            payload.resource.revision = revision;
            payload.resource.residency = level;
            payload.format            = Name("test-image");
            payload.bytes.resize(64);
            return payload;
        };
        return src;
    };

    const auto       srcA = makeSrc(80);
    const auto       srcB = makeSrc(81);
    const std::array sources{srcA, srcB};
    manager.SetSources(sources);

    // Frame 1: admit A and drain so A occupies all 64/64 bytes of the budget pool.
    auto candA          = MakeTexture(80, 4, 4, 1, 0, 64, 0);
    candA.key           = srcA.key;
    candA.instances.push_back(MakeInstance(1.0F / 64.0F));
    auto candB          = MakeTexture(81, 4, 4, 1, 0, 64, 0);
    candB.key           = srcB.key;

    std::array<TextureStreamingCandidate, 2> frame1{candA, candB};
    manager.Update({1}, frame1, {});
    std::vector<RenderResourcePayload> payloads;
    std::vector<RenderResourceKey>     releases;
    std::vector<std::string>           errors;
    manager.Drain(payloads, releases, errors);
    ASSERT_EQ(reg->GetSnapshot(pool)->used, 64u);

    // Frame 2: A becomes unneeded while B becomes needed. Eviction MUST execute before Request so TryReserve(B) succeeds!
    candA.instances.clear();
    candB.instances.push_back(MakeInstance(1.0F / 64.0F));
    std::array<TextureStreamingCandidate, 2> frame2{candA, candB};
    const auto stats = manager.Update({2}, frame2, {});
    EXPECT_EQ(stats.evictions, 1u);
    EXPECT_EQ(stats.deferrals, 0u);

    payloads.clear();
    releases.clear();
    manager.Drain(payloads, releases, errors);
    ResidencyLevel level = ResidencyLevel::UNLOADED;
    uint64_t       bytes = 0;
    uint32_t       mip   = 0;
    EXPECT_FALSE(rawBackend->QueryResidency(srcA.key, level, bytes, mip));
    EXPECT_TRUE(rawBackend->QueryResidency(srcB.key, level, bytes, mip));
    EXPECT_EQ(level, ResidencyLevel::FULL);
    EXPECT_EQ(reg->GetSnapshot(pool)->used, 64u);

    reg->ResetForTesting();
}

TEST(TextureStreamingPolicy, PolicyProjectedRespectsBudgetRegistryExternalOccupancyMinusRetiring)
{
    auto *reg = BudgetRegistry::Get();
    reg->ResetForTesting();
    const auto pool = reg->RegisterPool(AuroraBudgetNames::GPU_VRAM_TEXTURES, BudgetKind::CAPACITY, {.softCap = 1000, .hardCap = 1000});
    ASSERT_NE(pool, INVALID_BUDGET_POOL);

    // Commit 700 bytes externally (e.g. exempt preview textures outside scene candidates).
    auto extRes = reg->TryReserve(pool, 700, BudgetReservePolicy::EXEMPT);
    ASSERT_TRUE(extRes.IsValid());
    ASSERT_TRUE(reg->Commit(extRes, 700));

    TextureStreamingConfig config;
    config.residentCapOverrideBytes = 1000;
    TextureStreamingPolicy policy(config);
    policy.SetBudgetPool(pool);

    auto wanted = MakeTexture(82, 1024, 1024, 11, 0, 400, 0);
    wanted.instances.push_back(MakeInstance(1.0F / 1024.0F));

    // 700 external + 400 wanted = 1100 > 1000 -> must defer instead of over-admitting.
    auto plan = policy.Update({1, 0}, std::span(&wanted, 1), {});
    EXPECT_TRUE(plan.requests.empty());
    EXPECT_EQ(plan.stats.deferrals, 1u);

    // If 300 of the 700 bytes are already retiring on GPU, active committed = 400 -> 400 + 400 = 800 <= 1000 -> admits cleanly.
    plan = policy.Update({2, 300}, std::span(&wanted, 1), {});
    ASSERT_EQ(plan.requests.size(), 1u);
    EXPECT_EQ(plan.stats.retiringBytes, 300u);

    reg->Release(pool, 700);
    reg->ResetForTesting();
}

TEST(TextureStreamingPolicy, AuroraBudgetPoolStateRefCountsCoexistingRenderers)
{
    auto *reg = BudgetRegistry::Get();
    reg->ResetForTesting();

    auto pools1 = RegisterAuroraBudgetPools(1000, 100, 100);
    auto pools2 = RegisterAuroraBudgetPools(1000, 100, 50);
    ASSERT_NE(pools1.vramTextures, INVALID_BUDGET_POOL);
    EXPECT_EQ(pools1.vramTextures, pools2.vramTextures);
    EXPECT_EQ(AuroraBudgetPoolState::Get()->OwnerCount(), 2u);
    EXPECT_EQ(reg->GetSnapshot(pools1.vramTransient)->used, 150u);

    // Shutting down renderer 1 releases only its transient bytes and preserves pools for renderer 2.
    UnregisterAuroraBudgetPools(pools1);
    EXPECT_EQ(AuroraBudgetPoolState::Get()->OwnerCount(), 1u);
    EXPECT_EQ(reg->FindPool(AuroraBudgetNames::GPU_VRAM_TEXTURES), pools2.vramTextures);
    EXPECT_EQ(reg->GetSnapshot(pools2.vramTransient)->used, 50u);

    // Shutting down renderer 2 releases the remaining transient bytes and unregisters the shared pools.
    UnregisterAuroraBudgetPools(pools2);
    EXPECT_EQ(AuroraBudgetPoolState::Get()->OwnerCount(), 0u);
    EXPECT_EQ(reg->FindPool(AuroraBudgetNames::GPU_VRAM_TEXTURES), INVALID_BUDGET_POOL);
    reg->ResetForTesting();
}
