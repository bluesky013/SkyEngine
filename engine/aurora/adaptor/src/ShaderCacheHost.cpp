#include <aurora/adaptor/ShaderCacheHost.h>

#include <aurora/shader/ShaderCacheService.h>
#include <core/file/FileSystem.h>
#include <core/logger/Logger.h>
#include <framework/interface/IModule.h>
#include <framework/platform/PlatformBase.h>

#include <cstdlib>
#include <filesystem>
#include <string_view>

namespace sky::aurora {
    namespace {
        std::string ReadEnv(const char *name)
        {
            if (Platform::Get()->GetImpl() != nullptr) {
                return Platform::Get()->GetEnvVariable(name);
            }
            const char *value = std::getenv(name);
            return value != nullptr ? std::string(value) : std::string{};
        }

        bool IsDisableToken(std::string_view value)
        {
            return value == "0" || value == "false" || value == "FALSE" || value == "off" || value == "OFF";
        }
    } // namespace

    void ParseShaderCacheHostArgs(const sky::StartArguments &args, ShaderCacheHostConfig &out)
    {
        for (size_t i = 1; i < args.args.size(); ++i) {
            if (!args.args[i]) {
                continue;
            }
            const std::string_view arg(args.args[i]);
            if (arg == "--no-shader-cache") {
                out.disabled = true;
            } else if (arg == "--shader-cache" && i + 1 < args.args.size() && args.args[i + 1]) {
                out.overrideDir = args.args[++i];
            } else if (arg.starts_with("--shader-cache=")) {
                out.overrideDir = std::string(arg.substr(15));
            }
        }
    }

    std::string ResolveDevelopmentShaderCacheDir(const ShaderCacheHostConfig &config)
    {
        if (config.disabled) {
            return {};
        }
        if (!config.overrideDir.empty()) {
            return config.overrideDir;
        }
        const std::string envToggle = ReadEnv("SKY_SHADER_CACHE");
        if (!envToggle.empty() && IsDisableToken(envToggle)) {
            return {};
        }
        const std::string envDir = ReadEnv("SKY_SHADER_CACHE_DIR");
        if (!envDir.empty()) {
            return envDir;
        }
        if (Platform::Get()->GetImpl() == nullptr) {
            return {};
        }
        const std::string base = Platform::Get()->GetCachePath();
        if (base.empty()) {
            return {};
        }
        return (std::filesystem::path(base) / "shaders").string();
    }

    bool ConfigureHostDevelopmentShaderCache(const ShaderCacheHostConfig &config, ShaderCacheOptions options)
    {
        const std::string dir = ResolveDevelopmentShaderCacheDir(config);
        if (dir.empty()) {
            LOG_I("ShaderCache", "Development local shader disk cache is disabled");
            return false;
        }
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(dir), ec);
        if (ec) {
            LOG_W("ShaderCache", "Unable to create shader cache directory %s: %s", dir.c_str(), ec.message().c_str());
            return false;
        }
        FileSystemPtr root = new sky::NativeFileSystem(sky::FilePath(dir));
        ShaderCacheService::Get().ConfigureLocalCache(std::move(root), options);
        LOG_I("ShaderCache", "Development shader DDC active: %s (budget=%llu MiB)", dir.c_str(),
              static_cast<unsigned long long>(options.maxDiskBytes / (1024ull * 1024ull)));
        return true;
    }

    void LogShaderCacheSummary(const char *tag, const char *phase)
    {
        const auto stats = ShaderCacheService::Get().GetStats();
        LOG_I(tag, "Shader cache [%s]: memHits=%llu localHits=%llu offlineHits=%llu compiles=%llu inspects=%llu blobsWritten=%llu recoveries=%llu",
              phase,
              static_cast<unsigned long long>(stats.memoryHits),
              static_cast<unsigned long long>(stats.localHits),
              static_cast<unsigned long long>(stats.offlineHits),
              static_cast<unsigned long long>(stats.compiles),
              static_cast<unsigned long long>(stats.inspectCalls),
              static_cast<unsigned long long>(stats.blobsWritten),
              static_cast<unsigned long long>(stats.localRecoveries));
    }

} // namespace sky::aurora
