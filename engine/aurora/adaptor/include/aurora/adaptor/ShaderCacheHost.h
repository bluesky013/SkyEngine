#pragma once

#include <aurora/shader/ShaderLocalCache.h>

#include <string>

namespace sky {
    struct StartArguments;
}

namespace sky::aurora {

    struct ShaderCacheHostConfig {
        std::string overrideDir;
        bool        disabled = false;
    };

    // Parses `--shader-cache <dir>`, `--shader-cache=<dir>`, and `--no-shader-cache`.
    void ParseShaderCacheHostArgs(const sky::StartArguments &args, ShaderCacheHostConfig &out);

    // Resolution order: CLI override > SKY_SHADER_CACHE=0 / SKY_SHADER_CACHE_DIR > <Platform::GetCachePath()>/shaders.
    // Returns empty string when disabled or platform cache path is unavailable.
    std::string ResolveDevelopmentShaderCacheDir(const ShaderCacheHostConfig &config = {});

    // Configures process-wide ShaderCacheService with a verified writable local DDC root.
    // Returns true when disk persistence was activated.
    bool ConfigureHostDevelopmentShaderCache(const ShaderCacheHostConfig &config = {}, ShaderCacheOptions options = {});

    void LogShaderCacheSummary(const char *tag, const char *phase);

} // namespace sky::aurora
