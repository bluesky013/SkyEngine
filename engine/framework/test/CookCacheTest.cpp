//
// Created on 2026/12/14.
//

#include <gtest/gtest.h>

#include <core/file/FileSystem.h>
#include <framework/asset/AssetBuilder.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetDependencyProvider.h>
#include <framework/asset/AssetManager.h>
#include <framework/asset/CookCache.h>
#include <framework/asset/ProductCodec.h>
#include <framework/asset/ProductIndex.h>
#include <framework/ipc/FrameChannel.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace sky;

namespace {

    std::filesystem::path MakeTempDir(const char *prefix)
    {
        std::error_code ec;
        const auto      dir = std::filesystem::temp_directory_path(ec) / (std::string(prefix) + "-" + Uuid::Create().ToString());
        std::filesystem::create_directories(dir, ec);
        return dir;
    }

    bool WriteValidSprdV2Product(const FileSystemPtr &bundleFs, const Uuid &uuid, std::string_view payloadText)
    {
        std::vector<uint8_t> encoded;
        const auto           payload = std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(payloadText.data()), payloadText.size());
        if (!ProductCodec::EncodePayload(uuid, "TestAsset", {}, payload, {}, false, CompressionMethod::LZ4, encoded)) {
            return false;
        }
        const auto path = ProductFilePath(uuid);
        const auto tmp  = FilePath(path.GetStr() + ".tmp");
        return static_cast<bool>(bundleFs->WriteFileExclusive(tmp, encoded)) && static_cast<bool>(bundleFs->ReplaceFileAtomic(tmp, path));
    }

} // namespace

TEST(CookCacheTest, CookKeySensitivityAndPortableInvariance)
{
    const std::string srcA = "source-bytes-a";
    const std::string srcB = "source-bytes-b";
    const Uuid        dep1 = Uuid::Create();

    CookKeyInput base;
    base.sourceUuid          = Uuid::Create();
    base.builderId           = ".mesh";
    base.builderVersion      = 1;
    base.isPlatformDependent = false;
    base.target              = "windows";
    base.effectiveSettings   = {{"optimize", "true"}};
    base.sourceBytes         = {reinterpret_cast<const uint8_t *>(srcA.data()), srcA.size()};
    base.directDepCookKeys   = {{dep1, "dep-key-1"}};

    const auto keyPortableWin = CookCache::ComputeCookKey(base);
    EXPECT_EQ(keyPortableWin.size(), 64U);

    // Portable builder ignores target name.
    auto samePortableAndroid   = base;
    samePortableAndroid.target = "android";
    EXPECT_EQ(CookCache::ComputeCookKey(samePortableAndroid), keyPortableWin);

    // Platform-dependent builder distinguishes targets.
    auto depWin                = base;
    depWin.isPlatformDependent = true;
    auto depAndroid            = depWin;
    depAndroid.target          = "android";
    EXPECT_NE(CookCache::ComputeCookKey(depWin), CookCache::ComputeCookKey(depAndroid));

    // Changing source UUID, source bytes, settings, version, or dep key must invalidate CookKey.
    auto diffUuid       = base;
    diffUuid.sourceUuid = Uuid::Create();
    EXPECT_NE(CookCache::ComputeCookKey(diffUuid), keyPortableWin);

    auto diffSrc        = base;
    diffSrc.sourceBytes = {reinterpret_cast<const uint8_t *>(srcB.data()), srcB.size()};
    EXPECT_NE(CookCache::ComputeCookKey(diffSrc), keyPortableWin);

    auto diffVer           = base;
    diffVer.builderVersion = 2;
    EXPECT_NE(CookCache::ComputeCookKey(diffVer), keyPortableWin);

    auto diffSettings                      = base;
    diffSettings.effectiveSettings["mips"] = "false";
    EXPECT_NE(CookCache::ComputeCookKey(diffSettings), keyPortableWin);

    auto diffDep              = base;
    diffDep.directDepCookKeys = {{dep1, "dep-key-2"}};
    EXPECT_NE(CookCache::ComputeCookKey(diffDep), keyPortableWin);
}

TEST(CookCacheTest, StatePersistenceSkipPortableReuseAndOrphanGC)
{
    const auto          root      = MakeTempDir("sky-cook-cache");
    NativeFileSystemPtr workspace = new NativeFileSystem(FilePath(root));
    FileSystemPtr       winBundle = workspace->CreateSubSystem("products/win", true);
    FileSystemPtr       andBundle = workspace->CreateSubSystem("products/android", true);

    const Uuid srcId    = Uuid::Create();
    const Uuid childId  = Uuid::Create();
    const Uuid orphanId = Uuid::Create();

    ASSERT_TRUE(WriteValidSprdV2Product(winBundle, srcId, "main-payload"));
    ASSERT_TRUE(WriteValidSprdV2Product(winBundle, childId, "child-payload"));
    ASSERT_TRUE(WriteValidSprdV2Product(winBundle, orphanId, "orphan-payload"));

    ProductIndex winIdx;
    winIdx.Upsert("meshes/hero.gltf", srcId);
    winIdx.Upsert("meshes/deleted.gltf", orphanId);
    ASSERT_TRUE(ProductIndex::SaveAtomic(winBundle, winIdx));

    CookCache         cache(workspace);
    const std::string cookKey = CookCache::Sha256Hex({reinterpret_cast<const uint8_t *>("k1"), 2});
    cache.PutEntry("windows", "win", {srcId, cookKey, {srcId, childId}});
    ASSERT_TRUE(cache.SaveState("windows", "win"));

    // Reload from disk in a fresh CookCache instance.
    CookCache reloaded(workspace);
    ASSERT_TRUE(reloaded.LoadState("windows", "win"));
    EXPECT_TRUE(reloaded.CanSkip("windows", "win", srcId, cookKey, winBundle));
    EXPECT_FALSE(reloaded.CanSkip("windows", "win", srcId, "different-key", winBundle));

    // Store portable objects and reuse into android bundle without running any builder.
    ASSERT_TRUE(reloaded.StorePortableObjects(cookKey, {srcId, childId}, winBundle));
    std::vector<Uuid> reusedProducts;
    ASSERT_TRUE(reloaded.TryReusePortableObjects(cookKey, andBundle, reusedProducts, "meshes/hero.gltf", srcId));
    EXPECT_EQ(reusedProducts.size(), 2U);
    EXPECT_TRUE(andBundle->FileExist(ProductFilePath(srcId)));
    EXPECT_TRUE(andBundle->FileExist(ProductFilePath(childId)));

    ProductIndex andIdx;
    ASSERT_TRUE(ProductIndex::Load(andBundle, andIdx));
    EXPECT_EQ(andIdx.Find("meshes/hero.gltf"), srcId);

    // Corrupting a product must prevent skipping.
    const auto corruptTmp = FilePath(ProductFilePath(childId).GetStr() + ".corrupt");
    const std::vector<uint8_t> garbage(80, 0xFF);
    ASSERT_TRUE(winBundle->WriteFileExclusive(corruptTmp, garbage));
    ASSERT_TRUE(winBundle->ReplaceFileAtomic(corruptTmp, ProductFilePath(childId)));
    EXPECT_FALSE(reloaded.CanSkip("windows", "win", srcId, cookKey, winBundle));

    // Orphan GC removes orphanId .bin and prunes meshes/deleted.gltf from product.idx.
    const std::unordered_set<Uuid> active{srcId, childId};
    const auto                     gc = CookCache::ReclaimOrphanProducts(winBundle, active);
    EXPECT_TRUE(gc.succeeded);
    EXPECT_EQ(gc.removedProductFiles, 1U);
    EXPECT_EQ(gc.removedIndexEntries, 1U);
    EXPECT_FALSE(winBundle->FileExist(ProductFilePath(orphanId)));
    EXPECT_TRUE(winBundle->FileExist(ProductFilePath(srcId)));

    ProductIndex afterGc;
    ASSERT_TRUE(ProductIndex::Load(winBundle, afterGc));
    EXPECT_EQ(afterGc.Find("meshes/hero.gltf"), srcId);
    EXPECT_FALSE(afterGc.Find("meshes/deleted.gltf"));

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

TEST(AssetDependencyGraphTest, TopologicalWavesCycleDetectionAndConcurrentDependents)
{
    AssetDependencyGraph graph;
    const Uuid           a = Uuid::Create();
    const Uuid           b = Uuid::Create();
    const Uuid           c = Uuid::Create();
    const Uuid           d = Uuid::Create();

    // c depends on a and b (with duplicate + self-loop); d depends on c.
    graph.Add(a, {});
    graph.Add(b, {});
    graph.Add(c, {a, b, a, c});
    graph.Add(d, {c});

    EXPECT_EQ(graph.Dependencies(c).size(), 2U);

    // Concurrent reverse-dependent queries must not race.
    std::vector<std::thread> threads;
    std::atomic<uint32_t>    okCount{0};
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&]() {
            const auto depsOfA = graph.Dependents(a);
            if (depsOfA.size() == 1U && depsOfA[0] == c) {
                okCount.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (auto &th : threads) {
        th.join();
    }
    EXPECT_EQ(okCount.load(), 4U);

    std::vector<std::vector<Uuid>> waves;
    std::vector<Uuid>              cycles;
    ASSERT_TRUE(graph.TopologicalWaves(waves, cycles));
    EXPECT_TRUE(cycles.empty());
    ASSERT_EQ(waves.size(), 3U);
    EXPECT_EQ(waves[0].size(), 2U); // a, b
    EXPECT_EQ(waves[1].size(), 1U); // c
    EXPECT_EQ(waves[1][0], c);
    EXPECT_EQ(waves[2].size(), 1U); // d
    EXPECT_EQ(waves[2][0], d);

    // Introduce a cycle: a -> d -> c -> a.
    graph.Add(a, {d});
    EXPECT_FALSE(graph.TopologicalWaves(waves, cycles));
    EXPECT_EQ(cycles.size(), 3U);
}

TEST(AssetDataBaseStage2Test, CowMoveGhostPruningCookJsonValidationAndProductCleanup)
{
    const auto          root      = MakeTempDir("sky-db-stage2");
    NativeFileSystemPtr workspace = new NativeFileSystem(FilePath(root / "assets"));
    NativeFileSystemPtr products  = new NativeFileSystem(FilePath(root / "products"));

    std::ofstream(root / "assets" / "one.world") << "{}";
    std::ofstream(root / "assets" / "ghost.world") << "{}";

    AssetDataBase db;
    db.SetWorkSpaceFs(workspace);
    ASSERT_TRUE(db.RebuildCacheFromScan().Complete());

    const auto one   = db.FindAsset(FilePath("one.world"));
    const auto ghost = db.FindAsset(FilePath("ghost.world"));
    ASSERT_NE(one, nullptr);
    ASSERT_NE(ghost, nullptr);

    // Reject malformed and non-object cook JSON.
    EXPECT_FALSE(db.SetCookJson(one->uuid, "{not-valid-json"));
    EXPECT_FALSE(db.SetCookJson(one->uuid, "[1,2,3]"));
    EXPECT_TRUE(db.SetCookJson(one->uuid, R"({"targets":["common"]})"));

    // Register a writable bundle with products for `one` and `ghost`.
    auto *am = AssetManager::Get();
    am->AddAssetProductBundle(new AssetProductBundle(products, "stage2-db-test"));
    ASSERT_TRUE(WriteValidSprdV2Product(products, one->uuid, "one-product"));
    ASSERT_TRUE(WriteValidSprdV2Product(products, ghost->uuid, "ghost-product"));
    ProductIndex idx;
    idx.Upsert("one.world", one->uuid);
    idx.Upsert("ghost.world", ghost->uuid);
    ASSERT_TRUE(ProductIndex::SaveAtomic(products, idx));

    // COW MoveAsset: old AssetSourcePtr stays immutable while new lookup sees new path + ext;
    // stale path is removed from product.idx.
    const auto oldPtr = db.FindAsset(one->uuid);
    ASSERT_TRUE(db.MoveAsset(FilePath("one.world"), FilePath("renamed.scene")));
    EXPECT_EQ(oldPtr->path, FilePath("one.world"));
    EXPECT_EQ(oldPtr->ext, ".world");
    const auto newPtr = db.FindAsset(one->uuid);
    ASSERT_NE(newPtr, nullptr);
    EXPECT_NE(newPtr.Get(), oldPtr.Get());
    EXPECT_EQ(newPtr->path, FilePath("renamed.scene"));
    EXPECT_EQ(newPtr->ext, ".scene");

    ProductIndex afterMove;
    ASSERT_TRUE(ProductIndex::Load(products, afterMove));
    EXPECT_FALSE(afterMove.Find("one.world"));

    // DeleteAsset removes cooked product file and product.idx entry.
    ASSERT_TRUE(db.DeleteAsset(ghost->uuid));
    EXPECT_FALSE(products->FileExist(ProductFilePath(ghost->uuid)));
    ProductIndex afterDelete;
    ASSERT_TRUE(ProductIndex::Load(products, afterDelete));
    EXPECT_FALSE(afterDelete.Find("ghost.world"));

    // Externally deleting a source file must prune it on RebuildCacheFromScan.
    std::error_code ec;
    ASSERT_TRUE(std::filesystem::remove(root / "assets" / "renamed.scene", ec));
    ASSERT_FALSE(ec);
    ASSERT_TRUE(db.RebuildCacheFromScan().Succeeded());
    EXPECT_EQ(db.FindAsset(one->uuid), nullptr);

    am->ResetRuntimeState();
    db.Reset();
    std::filesystem::remove_all(root, ec);
}

TEST(FrameChannelTest, CleanEofClearsRunningFlag)
{
    std::atomic<bool> done{false};
    FrameChannel      channel(
        [&](uint8_t *, size_t, bool &eof) -> size_t {
            eof = true;
            done.store(true);
            return 0;
        },
        [](const uint8_t *, size_t) { return true; });
    channel.Start();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (channel.IsRunning() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(done.load());
    EXPECT_FALSE(channel.IsRunning());
    EXPECT_FALSE(channel.IsFailed());
    channel.Stop();
}
