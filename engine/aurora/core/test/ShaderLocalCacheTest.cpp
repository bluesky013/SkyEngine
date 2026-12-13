#include <aurora/shader/ShaderCacheService.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <aurora/shader/ShaderLocalCache.h>
#include <aurora/shader/ShaderResolver.h>
#include <aurora/shader/ShaderTechnique.h>

#include "ShaderArtifactTest.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <thread>

using namespace sky;
using namespace sky::aurora;
using namespace sky::aurora::test;

namespace {
    class CountingCompiler final : public TestShaderCompiler {
    public:
        bool InspectVariants(const ShaderCompileDesc &desc, std::vector<ShaderVariantBinding> &bindings, std::string &error) override
        {
            ++inspectCount;
            return TestShaderCompiler::InspectVariants(desc, bindings, error);
        }
        bool Compile(const ShaderCompileDesc &desc, ShaderCompileResult &out) override
        {
            if (desc.preinspectedBindings != nullptr) {
                ++compileWithPreinspectedCount;
                lastPreinspectedBindings = *desc.preinspectedBindings;
            }
            const bool ok = TestShaderCompiler::Compile(desc, out);
            if (ok) {
                for (const auto &extra : extraObservedDeps) {
                    uint64_t hash = 0;
                    if (desc.fileSystem != nullptr && desc.fileSystem->FileHash(extra, hash)) {
                        out.depHashes.push_back({extra, hash});
                    }
                }
            }
            return ok;
        }

        uint32_t                          inspectCount                 = 0;
        uint32_t                          compileWithPreinspectedCount = 0;
        std::vector<ShaderVariantBinding> lastPreinspectedBindings;
        std::vector<std::string>          extraObservedDeps;
    };

    ShaderVariantSchema MakeNativeAndCompileSchema()
    {
        ShaderVariantSchema schema;
        schema.sources           = {{Name("material"), 0, 8}};
        schema.entries           = {{Name("MODE"), Name("material"), 0, 2, 0}, {Name("FLAG"), Name("material"), 2, 1, 0}};
        schema.entries[0].symbol = Name("kMode");
        schema.totalBits         = 8;
        return schema;
    }

    ShaderResolver::Request MakeRequest(const std::string         &path,
                                        const ShaderVariantSchema &schema,
                                        ShaderTarget               target   = ShaderTarget::SPIRV,
                                        ShaderPlatform             platform = ShaderPlatform::WINDOWS)
    {
        ShaderResolver::Request req;
        req.relativePath = path;
        req.entry        = "FSMain";
        req.stage        = ShaderStageFlagBit::FS;
        req.target       = static_cast<uint32_t>(target);
        req.schema       = &schema;
        req.schemaFp     = HashSchema(schema);
        req.environment  = DefaultShaderEnvironment(target, platform);
        return req;
    }
} // namespace

TEST(ShaderLocalCacheTest, WarmHitPerformsZeroInspectionsZeroCompilesAndZeroWrites)
{
    ShaderCacheService::Get().ResetForTesting();
    ShaderCacheDirectory directory("ddc-warm");
    auto                 ddc = std::make_shared<ShaderLocalCache>(directory.fs);

    ShaderFileSystem sources;
    sources.AddVirtualFile("aurora/test/Mat.slang", "// material shader");
    const auto schema  = MakeNativeAndCompileSchema();
    auto       request = MakeRequest("aurora/test/Mat.slang", schema, ShaderTarget::SPIRV, ShaderPlatform::WINDOWS);

    ShaderVariant variant;
    variant.entries = {{Name("MODE"), 0}, {Name("FLAG"), 1}};
    request.variant = &variant;

    CountingCompiler           compiler;
    const CompilerRegistration registration(&compiler);

    // Cold run populates DDC.
    {
        ShaderResolver      cold(nullptr, nullptr, sources, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
        ShaderCompileResult first;
        std::string         error;
        ASSERT_TRUE(cold.ResolveShader(request, first, &error)) << error;
        EXPECT_EQ(compiler.inspectCount, 1u);
        EXPECT_EQ(compiler.count, 1u);
        EXPECT_EQ(compiler.compileWithPreinspectedCount, 1u);
        EXPECT_EQ(ddc->BlobsWritten(), 1u);
        EXPECT_GE(ddc->EntriesWritten(), 2u); // artifact + meta
    }

    const uint64_t blobsAfterCold   = ddc->BlobsWritten();
    const uint64_t entriesAfterCold = ddc->EntriesWritten();

    // Simulate process restart by clearing L0 RAM cache.
    ShaderCacheService::Get().ClearMemoryCache();

    // Warm run must hit DDC with ZERO InspectVariants, ZERO Compile, ZERO writes.
    {
        ShaderResolver      warm(nullptr, nullptr, sources, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
        ShaderCompileResult second;
        std::string         error;
        ASSERT_TRUE(warm.ResolveShader(request, second, &error)) << error;
        EXPECT_EQ(compiler.inspectCount, 1u);
        EXPECT_EQ(compiler.count, 1u);
        EXPECT_EQ(ddc->BlobsWritten(), blobsAfterCold);
        EXPECT_EQ(ddc->EntriesWritten(), entriesAfterCold);
    }

    // New native-specialization selection reuses cached bytecode via meta/ with ZERO Slang calls and ZERO writes!
    ShaderCacheService::Get().ClearMemoryCache();
    variant.entries = {{Name("MODE"), 2}, {Name("FLAG"), 1}};
    {
        ShaderResolver      nativeReuse(nullptr, nullptr, sources, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
        ShaderCompileResult reused;
        std::string         error;
        ASSERT_TRUE(nativeReuse.ResolveShader(request, reused, &error)) << error;
        EXPECT_EQ(compiler.inspectCount, 1u);
        EXPECT_EQ(compiler.count, 1u);
        EXPECT_EQ(ddc->BlobsWritten(), blobsAfterCold);
        EXPECT_EQ(ddc->EntriesWritten(), entriesAfterCold);
    }

    ShaderCacheService::Get().ResetForTesting();
}

TEST(ShaderLocalCacheTest, CrossPlatformBucketsIsolateDesktopAndMobileTargets)
{
    ShaderCacheService::Get().ResetForTesting();
    ShaderCacheDirectory directory("ddc-cross-platform");
    auto                 ddc = std::make_shared<ShaderLocalCache>(directory.fs);

    ShaderFileSystem sources;
    sources.AddVirtualFile("aurora/test/Cross.slang", "// cross-platform shader");
    const ShaderVariantSchema  emptySchema;
    CountingCompiler           compiler;
    const CompilerRegistration registration(&compiler);

    struct TargetCase {
        ShaderTarget   target;
        ShaderPlatform platform;
        const char    *bucket;
    };
    const TargetCase cases[] = {
        {ShaderTarget::DXIL, ShaderPlatform::WINDOWS, "windows-d3d12"},
        {ShaderTarget::SPIRV, ShaderPlatform::WINDOWS, "windows-vulkan"},
        {ShaderTarget::SPIRV, ShaderPlatform::ANDROID_OS, "android-vulkan"},
        {ShaderTarget::MSL, ShaderPlatform::MACOS, "macos-metal"},
        {ShaderTarget::MSL, ShaderPlatform::IOS, "ios-metal"},
    };

    for (const auto &c : cases) {
        EXPECT_EQ(ShaderLocalCache::BucketName(c.platform, c.target), c.bucket);
        ShaderResolver      resolver(nullptr, nullptr, sources, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
        ShaderCompileResult out;
        std::string         error;
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("aurora/test/Cross.slang", emptySchema, c.target, c.platform), out, &error)) << error;
        EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(directory.path) / "v1" / c.bucket / "artifacts"));
        EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(directory.path) / "v1" / c.bucket / "blobs"));
    }
    EXPECT_EQ(compiler.count, 5u);

    // Clear L0 RAM and verify every single platform/target hits its own bucket with zero compiles.
    ShaderCacheService::Get().ClearMemoryCache();
    for (const auto &c : cases) {
        ShaderResolver      resolver(nullptr, nullptr, sources, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
        ShaderCompileResult out;
        std::string         error;
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("aurora/test/Cross.slang", emptySchema, c.target, c.platform), out, &error)) << error;
        EXPECT_EQ(out.identity.environment.platform, c.platform);
        EXPECT_EQ(out.identity.environment.target, c.target);
    }
    EXPECT_EQ(compiler.count, 5u);
    ShaderCacheService::Get().ResetForTesting();
}

TEST(ShaderLocalCacheTest, EditingSiblingBundleShaderDoesNotInvalidateUnrelatedShader)
{
    ShaderCacheService::Get().ResetForTesting();
    ShaderCacheDirectory directory("ddc-per-shader-deps");
    auto                 ddc = std::make_shared<ShaderLocalCache>(directory.fs);

    const auto makeFs = [](const std::string &sharedHeader, const std::string &shaderB) {
        auto               fs = std::make_unique<ShaderFileSystem>();
        ShaderSourceBundle bundle{"aurora",
                                  {},
                                  {{"aurora/Shared.slangh", sharedHeader},
                                   {"aurora/A.slang", "#include <aurora/Shared.slangh>\n// A"},
                                   {"aurora/A.slang.json", "{}"},
                                   {"aurora/B.slang", shaderB},
                                   {"aurora/B.slang.json", "{}"}}};
        EXPECT_TRUE(fs->AddBundles(std::span{&bundle, 1}));
        return fs;
    };

    const ShaderVariantSchema  emptySchema;
    CountingCompiler           compiler;
    const CompilerRegistration registration(&compiler);

    // Populate both A and B.
    {
        auto           fs = makeFs("// shared v1", "// B v1");
        ShaderResolver resolver(nullptr, nullptr, *fs, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
        ShaderCompileResult a, b;
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("aurora/A.slang", emptySchema), a));
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("aurora/B.slang", emptySchema), b));
        EXPECT_EQ(compiler.count, 2u);
    }

    // Edit ONLY B.slang -> A.slang MUST remain a cache hit!
    ShaderCacheService::Get().ClearMemoryCache();
    {
        auto           fs = makeFs("// shared v1", "// B v2 edited");
        ShaderResolver resolver(nullptr, nullptr, *fs, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
        ShaderCompileResult a, b;
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("aurora/A.slang", emptySchema), a));
        EXPECT_EQ(compiler.count, 2u); // A hit!
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("aurora/B.slang", emptySchema), b));
        EXPECT_EQ(compiler.count, 3u); // Only B recompiled!
    }

    // Edit Shared.slangh -> A.slang MUST miss, B.slang MUST stay hit!
    ShaderCacheService::Get().ClearMemoryCache();
    {
        auto           fs = makeFs("// shared v2 edited", "// B v2 edited");
        ShaderResolver resolver(nullptr, nullptr, *fs, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
        ShaderCompileResult a, b;
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("aurora/B.slang", emptySchema), b));
        EXPECT_EQ(compiler.count, 3u); // B hit!
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("aurora/A.slang", emptySchema), a));
        EXPECT_EQ(compiler.count, 4u); // A invalidated by Shared.slangh!
    }

    ShaderCacheService::Get().ResetForTesting();
}

TEST(ShaderLocalCacheTest, ObservedMacroDependencyEditInvalidatesCachedEntry)
{
    ShaderCacheService::Get().ResetForTesting();
    ShaderCacheDirectory directory("ddc-observed-dep");
    auto                 ddc = std::make_shared<ShaderLocalCache>(directory.fs);

    ShaderFileSystem sources;
    sources.AddVirtualFile("macro/Main.slang", "#define INC \"Hidden.slangh\"\n#include INC\n// body");
    sources.AddVirtualFile("macro/Hidden.slangh", "// hidden v1");

    const ShaderVariantSchema  emptySchema;
    CountingCompiler           compiler;
    compiler.extraObservedDeps = {"macro/Hidden.slangh"};
    const CompilerRegistration registration(&compiler);

    {
        ShaderResolver      resolver(nullptr, nullptr, sources, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
        ShaderCompileResult out;
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("macro/Main.slang", emptySchema), out));
        EXPECT_EQ(compiler.count, 1u);
    }

    // Warm hit when Hidden.slangh is unchanged.
    ShaderCacheService::Get().ClearMemoryCache();
    {
        ShaderResolver      resolver(nullptr, nullptr, sources, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
        ShaderCompileResult out;
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("macro/Main.slang", emptySchema), out));
        EXPECT_EQ(compiler.count, 1u);
    }

    // Edit Hidden.slangh without touching Main.slang -> observed depHashes verification MUST invalidate!
    sources.AddVirtualFile("macro/Hidden.slangh", "// hidden v2");
    ShaderCacheService::Get().ClearMemoryCache();
    {
        ShaderResolver      resolver(nullptr, nullptr, sources, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
        ShaderCompileResult out;
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("macro/Main.slang", emptySchema), out));
        EXPECT_EQ(compiler.count, 2u);
    }

    ShaderCacheService::Get().ResetForTesting();
}

TEST(ShaderLocalCacheTest, CorruptLocalArtifactOrBlobSelfHealsInDevelopment)
{
    ShaderCacheService::Get().ResetForTesting();
    ShaderCacheDirectory directory("ddc-self-heal");
    auto                 ddc = std::make_shared<ShaderLocalCache>(directory.fs);

    ShaderFileSystem sources;
    sources.AddVirtualFile("heal/Test.slang", "// heal source");
    const ShaderVariantSchema  emptySchema;
    CountingCompiler           compiler;
    const CompilerRegistration registration(&compiler);

    ShaderResolver      resolver(nullptr, nullptr, sources, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
    ShaderCompileResult first;
    ASSERT_TRUE(resolver.ResolveShader(MakeRequest("heal/Test.slang", emptySchema), first));
    EXPECT_EQ(compiler.count, 1u);

    // Corrupt every blob file on disk.
    const auto blobsDir = std::filesystem::path(directory.path) / "v1" / "windows-vulkan" / "blobs";
    size_t     corrupted = 0;
    for (const auto &entry : std::filesystem::directory_iterator(blobsDir)) {
        std::ofstream out(entry.path(), std::ios::binary | std::ios::trunc);
        out << "corrupt";
        ++corrupted;
    }
    ASSERT_EQ(corrupted, 1u);

    ShaderCacheService::Get().ClearMemoryCache();
    ShaderCompileResult healed;
    std::string         error;
    ASSERT_TRUE(resolver.ResolveShader(MakeRequest("heal/Test.slang", emptySchema), healed, &error)) << error;
    EXPECT_EQ(compiler.count, 2u);
    EXPECT_GE(ddc->RecoveryCount(), 1u);
    EXPECT_EQ(healed.artifactId, first.artifactId);

    // Subsequent warm lookup now succeeds cleanly without recompiling.
    ShaderCacheService::Get().ClearMemoryCache();
    ShaderCompileResult warm;
    ASSERT_TRUE(resolver.ResolveShader(MakeRequest("heal/Test.slang", emptySchema), warm, &error)) << error;
    EXPECT_EQ(compiler.count, 2u);
    ShaderCacheService::Get().ResetForTesting();
}

TEST(ShaderLocalCacheTest, ConcurrentVariantWritesAndBoundedGcSucceed)
{
    ShaderCacheService::Get().ResetForTesting();
    ShaderCacheDirectory directory("ddc-concurrent-gc");
    ShaderCacheOptions   options;
    options.maxDiskBytes = 4096; // small cap to trigger LRU pruning
    auto ddc             = std::make_shared<ShaderLocalCache>(directory.fs, options);

    ShaderFileSystem sources;
    sources.AddVirtualFile("conc/Shader.slang", "// concurrent");
    ShaderVariantSchema schema;
    schema.sources   = {{Name("material"), 0, 8}};
    schema.entries   = {{Name("VARIANT_ID"), Name("material"), 0, 4, 0}};
    schema.totalBits = 8;

    CountingCompiler           compiler;
    const CompilerRegistration registration(&compiler);

    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (uint32_t v = 0; v < 3; ++v) {
                ShaderResolver resolver(nullptr, nullptr, sources, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
                auto           req = MakeRequest("conc/Shader.slang", schema);
                ShaderVariant  var;
                var.entries = {{Name("VARIANT_ID"), t * 3 + v}};
                req.variant = &var;
                ShaderCompileResult out;
                std::string         err;
                EXPECT_TRUE(resolver.ResolveShader(req, out, &err)) << err;
            }
        });
    }
    for (auto &thread : threads) {
        thread.join();
    }

    // All 12 variants must be readable cleanly after concurrent publication.
    ShaderCacheService::Get().ClearMemoryCache();
    const uint32_t compilesBeforeRead = compiler.count;
    for (uint32_t i = 0; i < 12; ++i) {
        ShaderResolver resolver(nullptr, nullptr, sources, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, ddc);
        auto           req = MakeRequest("conc/Shader.slang", schema);
        ShaderVariant  var;
        var.entries = {{Name("VARIANT_ID"), i}};
        req.variant = &var;
        ShaderCompileResult out;
        ASSERT_TRUE(resolver.ResolveShader(req, out));
    }
    EXPECT_EQ(compiler.count, compilesBeforeRead);

    // Bounded GC removes oldest entries & orphan blobs cleanly.
    const size_t pruned = ddc->PruneIfNeeded(0);
    EXPECT_GT(pruned, 0u);
    ShaderCacheService::Get().ResetForTesting();
}

TEST(ShaderLocalCacheTest, DevelopmentModeWithOfflineSeedDoesNotBecomeStrictProducts)
{
    ShaderCacheService::Get().ResetForTesting();
    ShaderCacheDirectory productsDir("ddc-dev-seed-products");
    ShaderCacheDirectory ddcDir("ddc-dev-seed-local");

    ShaderFileSystem sources;
    sources.AddVirtualFile("seed/Cached.slang", "// cached");
    sources.AddVirtualFile("seed/Cached.slang.json", "{}");
    sources.AddVirtualFile("seed/NewOnly.slang", "// new");
    sources.AddVirtualFile("seed/NewOnly.slang.json", "{}");

    CountingCompiler           compiler;
    const CompilerRegistration registration(&compiler);

    // Cook ONLY Cached.slang into productsDir.
    {
        ShaderResolver      cook(nullptr, productsDir.fs.Get(), sources, 0, 0);
        ShaderCompileResult cooked;
        ShaderVariantSchema empty;
        ASSERT_TRUE(cook.ResolveShader(MakeRequest("seed/Cached.slang", empty), cooked));
        EXPECT_EQ(compiler.count, 1u);
    }

    // Run CompileShaderTechnique in DEVELOPMENT with BOTH products seed AND local DDC!
    ShaderResources resources;
    resources.mode       = ShaderResourceMode::DEVELOPMENT;
    resources.sources    = std::make_shared<ShaderFileSystem>();
    resources.sources->AddVirtualFile("seed/Cached.slang", "// cached");
    resources.sources->AddVirtualFile("seed/Cached.slang.json", "{}");
    resources.sources->AddVirtualFile("seed/NewOnly.slang", "// new");
    resources.sources->AddVirtualFile("seed/NewOnly.slang.json", "{}");
    resources.products   = productsDir.fs;
    resources.localCache = std::make_shared<ShaderLocalCache>(ddcDir.fs);

    // NewOnly.slang is absent from productsDir, yet DEVELOPMENT must compile it and persist to local DDC!
    ShaderTechnique newTech{.compute = {.relativePath = "seed/NewOnly.slang", .entry = "CSMain"}};
    auto            compiled = CompileShaderTechnique(resources, API::VULKAN, newTech);
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(compiled));
    EXPECT_EQ(compiler.count, 2u);
    EXPECT_EQ(resources.localCache->BlobsWritten(), 1u);

    // Warm restart hits local DDC with 0 compiles.
    ShaderCacheService::Get().ClearMemoryCache();
    auto warm = CompileShaderTechnique(resources, API::VULKAN, newTech);
    ASSERT_TRUE(std::holds_alternative<RenderTechniqueData>(warm));
    EXPECT_EQ(compiler.count, 2u);

    ShaderCacheService::Get().ResetForTesting();
}

TEST(ShaderLocalCacheTest, SymbolFreeSchemaSkipsInspectVariantsCall)
{
    ShaderCacheService::Get().ResetForTesting();

    ShaderFileSystem sources;
    sources.AddVirtualFile("fast/Lit.slang", "// lit");
    ShaderVariantSchema schema;
    schema.sources   = {{Name("shader"), 0, 2}};
    schema.entries   = {{Name("USE_NORMAL"), Name("shader"), 0, 1, 0},
                        {Name("USE_ALBEDO"), Name("shader"), 1, 1, 0}};
    schema.totalBits = 2;

    CountingCompiler           compiler;
    const CompilerRegistration registration(&compiler);

    ShaderResolver      resolver(nullptr, nullptr, sources, 0, 0);
    ShaderCompileResult out;
    ASSERT_TRUE(resolver.ResolveShader(MakeRequest("fast/Lit.slang", schema), out));
    EXPECT_EQ(compiler.inspectCount, 0u);
    EXPECT_EQ(compiler.count, 1u);
    EXPECT_EQ(compiler.compileWithPreinspectedCount, 1u);
    ASSERT_EQ(compiler.lastPreinspectedBindings.size(), 2u);
    EXPECT_EQ(compiler.lastPreinspectedBindings[0].key, "USE_ALBEDO");
    EXPECT_EQ(compiler.lastPreinspectedBindings[1].key, "USE_NORMAL");
    EXPECT_EQ(compiler.lastPreinspectedBindings[0].lowering, ShaderVariantLowering::COMPILE);
    EXPECT_EQ(compiler.lastPreinspectedBindings[1].lowering, ShaderVariantLowering::COMPILE);

    ShaderCacheService::Get().ResetForTesting();
}

TEST(ShaderLocalCacheTest, OptInMemoryOnlyCacheReusesArtifactsWithoutDiskDdc)
{
    ShaderCacheService::Get().ResetForTesting();
    EXPECT_FALSE(ShaderCacheService::Get().IsMemoryOnlyCacheEnabled());
    ShaderCacheService::Get().SetMemoryOnlyCacheEnabled(true);
    EXPECT_TRUE(ShaderCacheService::Get().IsMemoryOnlyCacheEnabled());

    ShaderFileSystem sources;
    sources.AddVirtualFile("mem/Main.slang", "// v1");
    sources.AddVirtualFile("mem/Inc.slangh", "// inc v1");
    const ShaderVariantSchema empty;

    CountingCompiler           compiler;
    compiler.extraObservedDeps = {"mem/Inc.slangh"};
    const CompilerRegistration registration(&compiler);

    {
        ShaderResolver      resolver(nullptr, nullptr, sources, 0, 0);
        ShaderCompileResult out;
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("mem/Main.slang", empty), out));
        EXPECT_EQ(compiler.count, 1u);
    }

    // ShutdownLocalCache must preserve the opt-in memory-only pool across host restarts.
    ShaderCacheService::Get().ShutdownLocalCache();
    {
        ShaderResolver      resolver(nullptr, nullptr, sources, 0, 0);
        ShaderCompileResult out;
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("mem/Main.slang", empty), out));
        EXPECT_EQ(compiler.count, 1u);
    }

    // Observed dependency edit invalidates the memory-only entry.
    sources.AddVirtualFile("mem/Inc.slangh", "// inc v2");
    {
        ShaderResolver      resolver(nullptr, nullptr, sources, 0, 0);
        ShaderCompileResult out;
        ASSERT_TRUE(resolver.ResolveShader(MakeRequest("mem/Main.slang", empty), out));
        EXPECT_EQ(compiler.count, 2u);
    }

    ShaderCacheService::Get().ResetForTesting();
    EXPECT_FALSE(ShaderCacheService::Get().IsMemoryOnlyCacheEnabled());
}
