#include <aurora/renderer/AuroraBudgetNames.h>
#include <aurora/renderer/streaming/WholeTextureResidencyBackend.h>
#include <core/budget/BudgetRegistry.h>

#include <array>
#include <atomic>
#include <chrono>
#include <core/async/ThreadPool.h>
#include <functional>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace sky;
using namespace sky::aurora;

namespace {

    // Minimal async scheduler so backend tests exercise off-thread reads.
    class TestScheduler final : public IStreamingReadScheduler {
    public:
        bool Submit(uint32_t, std::function<void()> task) override
        {
            auto holder = std::make_shared<std::function<void()>>(std::move(task));
            pool.Schedule([holder](ThreadContext &) { (*holder)(); });
            return true;
        }
        void WaitAll() override
        {
            pool.WaitIdle();
        }

    private:
        ThreadPool pool{2};
    };

    RenderResourcePayload MakePayload(const RenderResourceKey &key)
    {
        RenderResourcePayload payload;
        payload.resource       = key;
        payload.format         = Name("test-image");
        payload.metadata.image = RenderImageLayout{.width = 4, .height = 4, .mipLevels = 1, .arrayLayers = 1, .format = PixelFormat::RGBA8_UNORM};
        payload.bytes.resize(64);
        return payload;
    }

    StreamingTextureSource MakeSource(const Uuid &id, std::atomic<uint32_t> &reads, bool fail = false)
    {
        StreamingTextureSource info;
        info.texture   = id;
        info.key       = RenderResourceKey{id, 1, 3, 1, ResidencyLevel::FULL};
        info.width     = 4;
        info.height    = 4;
        info.mipLevels = 1;
        info.fullBytes = 64;
        info.read      = [id, &reads, fail](ResidencyLevel level, uint64_t revision) -> std::variant<RendererError, RenderResourcePayload> {
            ++reads;
            if (fail) {
                return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "forced read failure"};
            }
            if (revision != 1) {
                return RendererError{.code = RendererErrorCode::STALE_HANDLE, .message = "stale revision"};
            }
            return MakePayload(RenderResourceKey{id, revision, 3, 1, level});
        };
        return info;
    }

    void DrainUntil(WholeTextureResidencyBackend       &backend,
                    std::vector<RenderResourcePayload> &payloads,
                    std::vector<RenderResourceKey>     &releases,
                    std::vector<std::string>           &errors,
                    bool                                wantPayloads)
    {
        for (int i = 0; i < 500; ++i) {
            backend.Drain(payloads, releases, errors);
            if ((wantPayloads && !payloads.empty()) || (!wantPayloads && !errors.empty())) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

} // namespace

TEST(WholeTextureResidencyBackend, RequestsReadsOnceAndPublishesResident)
{
    TestScheduler                               scheduler;
    WholeTextureResidencyBackend                backend{{}, &scheduler};
    std::atomic<uint32_t>                       reads{0};
    const auto                                  source = MakeSource(Uuid::CreateWithSeed(1), reads);
    const std::array<StreamingTextureSource, 1> sources{source};
    backend.SetSources(sources);

    const ResidencyRequest request{.key = source.key, .requiredMip = 0, .priority = 1};
    EXPECT_TRUE(backend.Request(request));
    EXPECT_TRUE(backend.Request(request));
    EXPECT_TRUE(backend.IsPending(source.key));

    std::vector<RenderResourcePayload> payloads;
    std::vector<RenderResourceKey>     releases;
    std::vector<std::string>           errors;
    DrainUntil(backend, payloads, releases, errors, true);

    ASSERT_EQ(payloads.size(), 1u);
    EXPECT_EQ(reads.load(), 1u);
    EXPECT_EQ(payloads.front().resource.residency, ResidencyLevel::FULL);
    EXPECT_FALSE(backend.IsPending(source.key));

    ResidencyLevel level;
    uint64_t       bytes = 0;
    uint32_t       mip   = 0;
    EXPECT_TRUE(backend.QueryResidency(source.key, level, bytes, mip));
    EXPECT_EQ(level, ResidencyLevel::FULL);
    EXPECT_EQ(bytes, 64u);
    EXPECT_EQ(mip, 0u);
}

TEST(WholeTextureResidencyBackend, UnknownSourceIsRejected)
{
    WholeTextureResidencyBackend backend;
    const RenderResourceKey      key{Uuid::CreateWithSeed(2), 1, 3, 1, ResidencyLevel::FULL};
    EXPECT_FALSE(backend.Request({.key = key, .requiredMip = 0, .priority = 1}));
}

TEST(WholeTextureResidencyBackend, ReadFailureIsReported)
{
    TestScheduler                               scheduler;
    WholeTextureResidencyBackend                backend{{}, &scheduler};
    std::atomic<uint32_t>                       reads{0};
    const auto                                  source = MakeSource(Uuid::CreateWithSeed(3), reads, true);
    const std::array<StreamingTextureSource, 1> sources{source};
    backend.SetSources(sources);

    EXPECT_TRUE(backend.Request({.key = source.key, .requiredMip = 0, .priority = 1}));

    std::vector<RenderResourcePayload> payloads;
    std::vector<RenderResourceKey>     releases;
    std::vector<std::string>           errors;
    DrainUntil(backend, payloads, releases, errors, false);

    EXPECT_TRUE(payloads.empty());
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_EQ(errors.front(), "forced read failure");
    EXPECT_FALSE(backend.IsPending(source.key));
}

TEST(WholeTextureResidencyBackend, ReleaseDrainsAndClearsResidency)
{
    TestScheduler                               scheduler;
    WholeTextureResidencyBackend                backend{{}, &scheduler};
    std::atomic<uint32_t>                       reads{0};
    const auto                                  source = MakeSource(Uuid::CreateWithSeed(4), reads);
    const std::array<StreamingTextureSource, 1> sources{source};
    backend.SetSources(sources);
    ASSERT_TRUE(backend.Request({.key = source.key, .requiredMip = 0, .priority = 1}));

    std::vector<RenderResourcePayload> payloads;
    std::vector<RenderResourceKey>     releases;
    std::vector<std::string>           errors;
    DrainUntil(backend, payloads, releases, errors, true);
    ASSERT_EQ(payloads.size(), 1u);

    backend.Release(source.key);
    payloads.clear();
    releases.clear();
    backend.Drain(payloads, releases, errors);
    ASSERT_EQ(releases.size(), 1u);
    EXPECT_EQ(releases.front(), source.key);

    ResidencyLevel level;
    uint64_t       bytes = 0;
    uint32_t       mip   = 0;
    EXPECT_FALSE(backend.QueryResidency(source.key, level, bytes, mip));
    EXPECT_EQ(level, ResidencyLevel::UNLOADED);
}

TEST(WholeTextureResidencyBackend, FallbackReadsTailThenFullUpgradeReleasesIt)
{
    TestScheduler                scheduler;
    WholeTextureResidencyBackend backend{{}, &scheduler};
    std::atomic<uint32_t>        reads{0};
    const Uuid                   id = Uuid::CreateWithSeed(5);
    StreamingTextureSource       source;
    source.texture       = id;
    source.key           = RenderResourceKey{id, 1, 3, 1, ResidencyLevel::FULL};
    source.width         = 8;
    source.height        = 8;
    source.mipLevels     = 4;
    source.fallbackMip   = 2;
    source.fullBytes     = 64;
    source.fallbackBytes = 20;
    source.read          = [id, &reads](ResidencyLevel level, uint64_t revision) -> std::variant<RendererError, RenderResourcePayload> {
        ++reads;
        RenderResourcePayload payload;
        payload.resource = RenderResourceKey{id, revision, 3, 1, level};
        payload.format   = Name("material-image");
        payload.metadata.image =
            level == ResidencyLevel::FALLBACK
                         ? RenderImageLayout{.width = 2, .height = 2, .mipLevels = 2, .arrayLayers = 1, .format = PixelFormat::RGBA8_UNORM}
                         : RenderImageLayout{.width = 8, .height = 8, .mipLevels = 4, .arrayLayers = 1, .format = PixelFormat::RGBA8_UNORM};
        payload.bytes.resize(level == ResidencyLevel::FALLBACK ? 20 : 64);
        return payload;
    };
    const std::array<StreamingTextureSource, 1> sources{source};
    backend.SetSources(sources);

    const auto fallbackKey = RenderResourceKey{id, 1, 3, 1, ResidencyLevel::FALLBACK};
    ASSERT_TRUE(backend.Request({.key = fallbackKey, .requiredMip = 2, .priority = 1}));
    std::vector<RenderResourcePayload> payloads;
    std::vector<RenderResourceKey>     releases;
    std::vector<std::string>           errors;
    DrainUntil(backend, payloads, releases, errors, true);
    ASSERT_EQ(payloads.size(), 1u);
    EXPECT_EQ(payloads.front().resource.residency, ResidencyLevel::FALLBACK);
    EXPECT_EQ(payloads.front().bytes.size(), 20u);

    ResidencyLevel level;
    uint64_t       bytes = 0;
    uint32_t       mip   = 0;
    EXPECT_TRUE(backend.QueryResidency(source.key, level, bytes, mip));
    EXPECT_EQ(level, ResidencyLevel::FALLBACK);
    EXPECT_EQ(mip, 2u);
    EXPECT_EQ(bytes, 20u);

    payloads.clear();
    releases.clear();
    ASSERT_TRUE(backend.Request({.key = source.key, .requiredMip = 0, .priority = 1}));
    DrainUntil(backend, payloads, releases, errors, true);
    ASSERT_EQ(payloads.size(), 1u);
    EXPECT_EQ(payloads.front().resource.residency, ResidencyLevel::FULL);
    ASSERT_EQ(releases.size(), 1u);
    EXPECT_EQ(releases.front().residency, ResidencyLevel::FALLBACK);
    EXPECT_TRUE(backend.QueryResidency(source.key, level, bytes, mip));
    EXPECT_EQ(level, ResidencyLevel::FULL);
    EXPECT_EQ(mip, 0u);
}

TEST(WholeTextureResidencyBackend, AdoptConfirmationKeepsFallbackUntilFullGpuAdoptedAndCommitsBudget)
{
    auto *reg = BudgetRegistry::Get();
    reg->ResetForTesting();
    const auto pool = reg->RegisterPool(AuroraBudgetNames::GPU_VRAM_TEXTURES, BudgetKind::CAPACITY, {.softCap = 200, .hardCap = 256});
    ASSERT_NE(pool, INVALID_BUDGET_POOL);

    TestScheduler                scheduler;
    WholeTextureResidencyBackend backend{{}, &scheduler};
    backend.SetBudgetPool(pool);
    backend.SetRequireAdoptConfirmation(true);

    std::atomic<uint32_t>  reads{0};
    const Uuid             id = Uuid::CreateWithSeed(41);
    StreamingTextureSource source;
    source.texture       = id;
    source.key           = RenderResourceKey{id, 1, 3, 1, ResidencyLevel::FULL};
    source.width         = 8;
    source.height        = 8;
    source.mipLevels     = 4;
    source.fallbackMip   = 2;
    source.fullBytes     = 64;
    source.fallbackBytes = 20;
    source.read          = [id, &reads](ResidencyLevel level, uint64_t revision) -> std::variant<RendererError, RenderResourcePayload> {
        ++reads;
        RenderResourcePayload payload;
        payload.resource = RenderResourceKey{id, revision, 3, 1, level};
        payload.format   = Name("material-image");
        payload.metadata.image =
            level == ResidencyLevel::FALLBACK
                ? RenderImageLayout{.width = 2, .height = 2, .mipLevels = 2, .arrayLayers = 1, .format = PixelFormat::RGBA8_UNORM}
                : RenderImageLayout{.width = 8, .height = 8, .mipLevels = 4, .arrayLayers = 1, .format = PixelFormat::RGBA8_UNORM};
        payload.bytes.resize(level == ResidencyLevel::FALLBACK ? 20 : 64);
        return payload;
    };
    const std::array<StreamingTextureSource, 1> sources{source};
    backend.SetSources(sources);

    // 1. Request and adopt FALLBACK.
    const auto fallbackKey = RenderResourceKey{id, 1, 3, 1, ResidencyLevel::FALLBACK};
    ASSERT_TRUE(backend.Request({.key = fallbackKey, .requiredMip = 2, .priority = 1}));
    std::vector<RenderResourcePayload> payloads;
    std::vector<RenderResourceKey>     releases;
    std::vector<std::string>           errors;
    DrainUntil(backend, payloads, releases, errors, true);
    ASSERT_EQ(payloads.size(), 1u);
    EXPECT_EQ(reg->GetSnapshot(pool)->used, 0u);
    EXPECT_EQ(reg->GetSnapshot(pool)->reserved, 20u);

    backend.ConfirmAdopted(fallbackKey);
    EXPECT_EQ(reg->GetSnapshot(pool)->used, 20u);
    EXPECT_EQ(reg->GetSnapshot(pool)->reserved, 0u);

    // 2. Request FULL and drain CPU payload -> FALLBACK MUST remain resident and NOT released while FULL uploads!
    payloads.clear();
    releases.clear();
    ASSERT_TRUE(backend.Request({.key = source.key, .requiredMip = 0, .priority = 1}));
    DrainUntil(backend, payloads, releases, errors, true);
    ASSERT_EQ(payloads.size(), 1u);
    EXPECT_TRUE(releases.empty());
    EXPECT_EQ(backend.GetStats().pendingUploads, 1u);
    EXPECT_EQ(backend.PendingBytes(source.key), 64u);
    EXPECT_EQ(reg->GetSnapshot(pool)->used, 20u);
    EXPECT_EQ(reg->GetSnapshot(pool)->reserved, 64u);

    ResidencyLevel level = ResidencyLevel::UNLOADED;
    uint64_t       bytes = 0;
    uint32_t       mip   = 0;
    EXPECT_TRUE(backend.QueryResidency(source.key, level, bytes, mip));
    EXPECT_EQ(level, ResidencyLevel::FALLBACK);

    // 3. GPU adopt completes -> FULL commits, FALLBACK moves to retiring_ until GPU retirement confirms!
    backend.ConfirmAdopted(source.key);
    EXPECT_EQ(reg->GetSnapshot(pool)->used, 84u);
    EXPECT_EQ(reg->GetSnapshot(pool)->reserved, 0u);
    EXPECT_EQ(backend.TotalRetiringBytes(), 20u);
    EXPECT_TRUE(backend.QueryResidency(source.key, level, bytes, mip));
    EXPECT_EQ(level, ResidencyLevel::FULL);

    payloads.clear();
    releases.clear();
    backend.Drain(payloads, releases, errors);
    ASSERT_EQ(releases.size(), 1u);
    EXPECT_EQ(releases.front().residency, ResidencyLevel::FALLBACK);

    // 4. ConfirmRetired releases FALLBACK bytes in BudgetRegistry only after ResourceCatalog prunes its GPU backing.
    backend.ConfirmRetired(fallbackKey);
    EXPECT_EQ(reg->GetSnapshot(pool)->used, 64u);
    EXPECT_EQ(backend.TotalRetiringBytes(), 0u);

    // 5. Evicting FULL holds its VRAM bytes in retiring_ until ConfirmRetired, and defers re-requests while retiring.
    backend.Release(source.key);
    EXPECT_FALSE(backend.QueryResidency(source.key, level, bytes, mip));
    EXPECT_EQ(reg->GetSnapshot(pool)->used, 64u);
    EXPECT_EQ(backend.TotalRetiringBytes(), 64u);
    EXPECT_FALSE(backend.Request({.key = source.key, .requiredMip = 0, .priority = 1}));

    backend.ConfirmRetired(source.key);
    EXPECT_EQ(reg->GetSnapshot(pool)->used, 0u);
    EXPECT_EQ(backend.TotalRetiringBytes(), 0u);
    EXPECT_TRUE(backend.Request({.key = source.key, .requiredMip = 0, .priority = 1}));
    reg->ResetForTesting();
}

TEST(WholeTextureResidencyBackend, UploadFailureCancelsReservationAndPreservesFallback)
{
    auto *reg = BudgetRegistry::Get();
    reg->ResetForTesting();
    const auto pool = reg->RegisterPool(AuroraBudgetNames::GPU_VRAM_TEXTURES, BudgetKind::CAPACITY, {.softCap = 200, .hardCap = 256});

    WholeTextureResidencyBackend backend;
    backend.SetBudgetPool(pool);
    backend.SetRequireAdoptConfirmation(true);

    const Uuid             id = Uuid::CreateWithSeed(42);
    StreamingTextureSource source;
    source.texture       = id;
    source.key           = RenderResourceKey{id, 1, 3, 1, ResidencyLevel::FULL};
    source.width         = 8;
    source.height        = 8;
    source.mipLevels     = 4;
    source.fallbackMip   = 2;
    source.fullBytes     = 64;
    source.fallbackBytes = 20;
    source.read          = [id](ResidencyLevel level, uint64_t revision) -> std::variant<RendererError, RenderResourcePayload> {
        RenderResourcePayload payload;
        payload.resource = RenderResourceKey{id, revision, 3, 1, level};
        payload.format   = Name("material-image");
        payload.bytes.resize(level == ResidencyLevel::FALLBACK ? 20 : 64);
        return payload;
    };
    const std::array<StreamingTextureSource, 1> sources{source};
    backend.SetSources(sources);

    const auto fallbackKey = RenderResourceKey{id, 1, 3, 1, ResidencyLevel::FALLBACK};
    ASSERT_TRUE(backend.Request({.key = fallbackKey, .requiredMip = 2, .priority = 1}));
    std::vector<RenderResourcePayload> payloads;
    std::vector<RenderResourceKey>     releases;
    std::vector<std::string>           errors;
    backend.Drain(payloads, releases, errors);
    backend.ConfirmAdopted(fallbackKey);

    ASSERT_TRUE(backend.Request({.key = source.key, .requiredMip = 0, .priority = 1}));
    payloads.clear();
    backend.Drain(payloads, releases, errors);
    EXPECT_EQ(reg->GetSnapshot(pool)->reserved, 64u);

    backend.NotifyUploadFailed(source.key);
    EXPECT_EQ(reg->GetSnapshot(pool)->reserved, 0u);
    EXPECT_EQ(reg->GetSnapshot(pool)->used, 20u);

    ResidencyLevel level = ResidencyLevel::UNLOADED;
    uint64_t       bytes = 0;
    uint32_t       mip   = 0;
    EXPECT_TRUE(backend.QueryResidency(source.key, level, bytes, mip));
    EXPECT_EQ(level, ResidencyLevel::FALLBACK);
    reg->ResetForTesting();
}

TEST(WholeTextureResidencyBackend, ClearSourcesPrunesStaleRevisionsCleanly)
{
    WholeTextureResidencyBackend backend;
    std::atomic<uint32_t>        reads{0};
    const auto                   s1 = MakeSource(Uuid::CreateWithSeed(50), reads);
    const std::array             first{s1};
    backend.SetSources(first);
    EXPECT_EQ(backend.SourceCount(), 1u);

    backend.ClearSources();
    EXPECT_EQ(backend.SourceCount(), 0u);
    EXPECT_FALSE(backend.Request({.key = s1.key, .requiredMip = 0, .priority = 1}));

    const auto       s2 = MakeSource(Uuid::CreateWithSeed(51), reads);
    const std::array second{s2};
    backend.SetSources(second);
    EXPECT_EQ(backend.SourceCount(), 1u);
    EXPECT_TRUE(backend.Request({.key = s2.key, .requiredMip = 0, .priority = 1}));
}

TEST(WholeTextureResidencyBackend, SetSourcesReplacesOlderRevisionWithoutWipingSiblingTextures)
{
    WholeTextureResidencyBackend backend;
    std::atomic<uint32_t>        reads{0};
    const auto                   idA = Uuid::CreateWithSeed(60);
    const auto                   idB = Uuid::CreateWithSeed(61);
    auto                         sA1 = MakeSource(idA, reads);
    auto                         sB1 = MakeSource(idB, reads);
    const std::array             initial{sA1, sB1};
    backend.SetSources(initial);
    EXPECT_EQ(backend.SourceCount(), 2u);
    EXPECT_TRUE(backend.HasSource(sA1.key));
    EXPECT_TRUE(backend.HasSource(sB1.key));

    auto sA2         = MakeSource(idA, reads);
    sA2.key.revision = 2;
    const std::array updated{sA2};
    backend.SetSources(updated);
    EXPECT_EQ(backend.SourceCount(), 2u);
    EXPECT_FALSE(backend.HasSource(sA1.key));
    EXPECT_TRUE(backend.HasSource(sA2.key));
    EXPECT_TRUE(backend.HasSource(sB1.key));
}
