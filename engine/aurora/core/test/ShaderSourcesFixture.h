#pragma once

#include <aurora/shader/ShaderFileSystem.h>
#include <cstdlib>
#include <gtest/gtest.h>
#include <mutex>
#include <string>

namespace sky::aurora {
    inline bool LoadTestShaderSources(ShaderFileSystem &files)
    {
        const char      *overrideRoot = std::getenv("SKY_SHADER_TEST_SOURCE_ROOT");
        NativeFileSystem root{FilePath(overrideRoot ? overrideRoot : SHADER_TEST_SOURCE_ROOT)};
        std::string      error;
        const bool       loaded = files.LoadBundles(root, "", &error);
        EXPECT_TRUE(loaded) << error;
        return loaded;
    }
    inline std::shared_ptr<ShaderFileSystem> TestShaderSources()
    {
        const char       *overrideRoot = std::getenv("SKY_SHADER_TEST_SOURCE_ROOT");
        const std::string rootKey      = overrideRoot ? overrideRoot : SHADER_TEST_SOURCE_ROOT;
        static std::mutex                        mutex;
        static std::string                       cachedRoot;
        static std::shared_ptr<ShaderFileSystem> cachedBase;
        std::lock_guard                          lock(mutex);
        if (!cachedBase || cachedRoot != rootKey) {
            auto files = std::make_shared<ShaderFileSystem>();
            if (!LoadTestShaderSources(*files)) {
                return nullptr;
            }
            cachedRoot = rootKey;
            cachedBase = std::move(files);
        }
        return cachedBase->SnapshotProgram({});
    }
} // namespace sky::aurora
