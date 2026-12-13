// Target-specific shader usage and offline product verification.

#include <aurora/pipeline/GlobalVariantLayout.h>
#include <aurora/shader/ShaderCacheService.h>
#include <aurora/shader/ShaderCacheWriter.h>
#include <aurora/shader/ShaderCompilerSlang.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <aurora/shader/ShaderLocalCache.h>
#include <aurora/shader/ShaderResolver.h>
#include <aurora/shader/ShaderUsage.h>

#include <core/file/FileSystem.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

using namespace sky;
using namespace sky::aurora;

int main(int argc, char **argv)
{
    std::string              ddcDir;
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--ddc" && i + 1 < argc) {
            ddcDir = argv[++i];
        } else if (arg.starts_with("--ddc=")) {
            ddcDir = std::string(arg.substr(6));
        } else {
            positional.emplace_back(arg);
        }
    }
    if (positional.size() < 3 || positional.size() > 4) {
        std::cerr << "usage: ShaderCookTool [--ddc <ddcDir>] <usage.json> <sourceRoot> <cacheDir> [offlineCacheDir]\n";
        return 1;
    }

    if (ddcDir.empty()) {
        if (const char *env = std::getenv("SKY_SHADER_CACHE_DIR"); env != nullptr && env[0] != '\0') {
            ddcDir = env;
        }
    }

    const std::string &usagePath = positional[0];
    const std::string &sourceDir = positional[1];
    const std::string &cacheDir  = positional[2];

    // usage file
    FileSystemPtr     usageFs   = FileSystemPtr(new NativeFileSystem(FilePath(std::filesystem::path(usagePath).parent_path().string())));
    const std::string usageName = std::filesystem::path(usagePath).filename().string();

    std::string                   error;
    std::vector<ShaderUsageEntry> usage;
    if (!ShaderUsageCollector::Load(*usageFs, usageName, usage, &error)) {
        std::cerr << "failed to load usage: " << usagePath << ": " << error << "\n";
        return 1;
    }
    std::cout << "usage entries: " << usage.size() << "\n";

    ShaderFileSystem source;
    NativeFileSystem sourceRoot{FilePath(sourceDir)};
    if (!source.LoadBundles(sourceRoot, "", &error)) {
        std::cerr << error << "\n";
        return 1;
    }

    // Cook output PRODUCTS directory
    std::error_code directoryError;
    std::filesystem::create_directories(cacheDir, directoryError);
    if (directoryError) {
        std::cerr << "cache directory unavailable: " << directoryError.message() << "\n";
        return 1;
    }
    FileSystemPtr local = new NativeFileSystem(FilePath(cacheDir));

    // Optional read-only offline seed root
    FileSystemPtr offline;
    if (positional.size() == 4) {
        offline = new NativeFileSystem(FilePath(positional[3]));
    }

    // Optional cross-platform incremental DDC
    std::shared_ptr<ShaderLocalCache> localDdc;
    if (!ddcDir.empty()) {
        std::error_code ddcErr;
        std::filesystem::create_directories(ddcDir, ddcErr);
        if (!ddcErr) {
            localDdc = std::make_shared<ShaderLocalCache>(FileSystemPtr(new NativeFileSystem(FilePath(ddcDir))));
        }
    }

    ShaderCompilerSlang compiler;
    ShaderCompilerFactory::Get().Register(&compiler);

    GlobalVariantLayout        pipelineLayout;
    std::string                layoutError;
    const ShaderVariantSchema *pipelineSchema = nullptr;
    if (pipelineLayout.Load(source, "aurora/config/pipeline_variants.slang", &layoutError)) {
        pipelineSchema = &pipelineLayout.schema;
    }

    ShaderCacheWriter writer(local.Get());
    if (!writer.Start(&error)) {
        std::cerr << "cook writer start failed: " << error << "\n";
        return 1;
    }

    ShaderResolver resolver(offline.Get(), local.Get(), source, 0, 0, ShaderResolveMode::DEVELOPMENT, {}, localDdc);
    resolver.SetCacheWriter(&writer);

    if (!BuildUsageCache(resolver, usage, &error, pipelineSchema)) {
        (void)writer.Stop();
        std::cerr << "cook failed: " << error << "\n";
        return 1;
    }
    if (!writer.Flush(&error) || !writer.Stop(&error)) {
        std::cerr << "cook flush failed: " << error << "\n";
        return 1;
    }

    ShaderFileSystem emptySources;
    ShaderResolver   published(local.Get(), nullptr, emptySources, 0, 0, ShaderResolveMode::PRODUCTS);
    if (!BuildUsageCache(published, usage, &error, pipelineSchema)) {
        std::cerr << "published shader products are incomplete: " << error << "\n";
        return 1;
    }

    const auto stats = ShaderCacheService::Get().GetStats();
    std::cout << "cooked " << usage.size() << " shader entries into " << cacheDir << " (ddcHits=" << stats.localHits
              << " offlineHits=" << stats.offlineHits << " compiles=" << stats.compiles << ")\n";
    return 0;
}
