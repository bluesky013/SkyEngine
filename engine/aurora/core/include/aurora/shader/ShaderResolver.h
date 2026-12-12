// Resolves exact development inputs or published target artifacts without a compiler.

#pragma once

#include <aurora/shader/IShaderCompiler.h>
#include <aurora/shader/ShaderCacheStore.h>
#include <aurora/shader/ShaderCompanion.h>
#include <aurora/shader/ShaderCompileTask.h>
#include <aurora/shader/ShaderLocalCache.h>
#include <aurora/shader/ShaderVariant.h>
#include <core/file/FileSystem.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sky {
    class IFileSystem;
}

namespace sky::aurora {

    class ShaderFileSystem;
    class ShaderCacheWriter;
    struct ShaderCompilerLease;

    enum class ShaderResolveStatus : uint8_t {
        Ready,   // cache hit: result filled
        Compile, // cache miss: task ready to run (inline or async)
        Failed,  // no cache and no way to compile
        END,
    };

    enum class ShaderResolveMode : uint8_t { DEVELOPMENT, PRODUCTS, END };

    class ShaderResolver {
    public:
        ShaderResolver(sky::IFileSystem                          *offlineRoot,
                       sky::IFileSystem                          *localRoot,
                       ShaderFileSystem                          &sourceFs,
                       uint64_t                                   layoutFp,
                       uint64_t                                   toolchainFp,
                       ShaderResolveMode                          mode       = ShaderResolveMode::DEVELOPMENT,
                       std::shared_ptr<const ShaderCompilerLease> compiler   = {},
                       std::shared_ptr<ShaderLocalCache>          localCache = {});

        // Attach the decoupled content-addressed development / incremental-cook DDC.
        void SetLocalCache(std::shared_ptr<ShaderLocalCache> localCache)
        {
            mLocalCache = std::move(localCache);
        }

        // When set, Cook/product output index writes go through the dedicated writer
        // thread (async, batched) instead of inline synchronous writes.
        void SetCacheWriter(ShaderCacheWriter *writer)
        {
            mWriter = writer;
        }
        bool SetAsyncCacheOwners(FileSystemPtr local, std::shared_ptr<ShaderCacheWriter> writer = {});

        struct Request {
            std::string                relativePath;
            std::string                entry;
            ShaderStageFlagBit         stage         = ShaderStageFlagBit::FS;
            uint32_t                   target        = 0;
            uint64_t                   variantHash   = 0;
            uint64_t                   variantKey[2] = {0, 0}; // composed P|V|S key words
            std::string                variantDump;            // human-readable composed values
            const ShaderVariant       *variant        = nullptr;
            const ShaderVariantSchema *schema         = nullptr; // nullptr -> resolve
            const ShaderVariantSchema *pipelineSchema = nullptr; // external P-domain keys
            uint64_t                   schemaFp       = 0;
            std::vector<std::string>   depends; // extra companion deps
            ShaderTargetEnvironment    environment;
        };

        // schema priority: source companion > offline index > cook output index
        bool ResolveSchema(
            const std::string &relativePath, uint32_t target, ShaderVariantSchema &outSchema, uint64_t &outSchemaFp, std::string *error = nullptr);

        // Sync convenience: resolve a cache hit or compile inline on this thread.
        bool ResolveShader(const Request &req, ShaderCompileResult &out, std::string *error = nullptr);

        // Resolve up to the compile decision. On Ready fills `outResult`; on
        // Compile fills `outTask` (caller schedules it); on Failed sets `error`.
        ShaderResolveStatus
        PrepareShader(const Request &req, ShaderCompileResult &outResult, ShaderCompileTask &outTask, std::string *error = nullptr);

        // Persist a finished compile to L0, local DDC, and optional Cook output root.
        bool CommitCompile(const ShaderCompileTask &task, const ShaderCompileResult &result, std::string *error = nullptr);

        // Async misses require an owned compiler registration and owned cache endpoints.
        ShaderResolveStatus
        ResolveShaderAsync(const Request &req, ShaderCompileResult &outResult, ShaderCompileFuture &outFuture, std::string *error = nullptr);

        // FNV-1a hash of the root source + included / imported / declared deps.
        static bool HashSourceClosure(ShaderFileSystem               &fs,
                                      const std::string              &relativePath,
                                      const std::vector<std::string> &extraDeps,
                                      uint64_t                       &outHash,
                                      std::string                    &outSource);

    private:
        struct AsyncCacheOwners {
            FileSystemPtr                      root;
            std::shared_ptr<ShaderCacheWriter> writer;
            std::shared_ptr<ShaderLocalCache>  localCache;
        };
        std::shared_ptr<AsyncCacheOwners>          mAsyncCache;
        std::shared_ptr<const ShaderCompilerLease> mCompiler;
        std::shared_ptr<ShaderLocalCache>          mLocalCache;
        sky::IFileSystem                          *mOffline;
        sky::IFileSystem                          *mLocal;
        ShaderFileSystem                          &mSourceFs;
        ShaderCacheWriter                         *mWriter = nullptr;
        uint64_t                                   mLayoutFp;
        ShaderResolveMode                          mMode;
    };

} // namespace sky::aurora
