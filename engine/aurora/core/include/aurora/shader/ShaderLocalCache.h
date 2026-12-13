#pragma once

#include <aurora/shader/ShaderCacheStore.h>
#include <core/file/FileSystem.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sky::aurora {

    class ShaderFileSystem;

    struct ShaderCacheOptions {
#if defined(SKY_MOBILE)
        uint64_t maxDiskBytes = 128ull * 1024ull * 1024ull;
#else
        uint64_t maxDiskBytes = 512ull * 1024ull * 1024ull;
#endif
        size_t   maxMemoryEntries = 1024;
        uint64_t maxMemoryBytes   = 64ull * 1024ull * 1024ull;
        bool     enableGc         = true;
    };

    struct ShaderLocalMetaKey {
        std::string             sourcePath;
        std::string             sourceEntry;
        ShaderStageFlagBit      stage      = ShaderStageFlagBit::VS;
        uint64_t                sourceHash = 0;
        uint64_t                schemaFp   = 0;
        ShaderTargetEnvironment environment;
        ShaderProducerIdentity  producer;
        bool                    operator==(const ShaderLocalMetaKey &) const = default;
    };

    struct ShaderLocalMetaRecord {
        static constexpr uint32_t         kFormatVersion = 1;
        ShaderLocalMetaKey                key;
        std::vector<ShaderSourceDepHash>  depHashes;
        std::vector<ShaderVariantBinding> variantBindings;
    };

    struct ShaderLocalArtifactRecord {
        static constexpr uint32_t        kFormatVersion = 2;
        uint64_t                         artifactId     = 0;
        ShaderCacheKey                   key;
        std::vector<ShaderSourceDepHash> depHashes;
    };

    uint64_t             ComputeLocalMetaKeyHash(const ShaderLocalMetaKey &key);
    uint64_t             ComputeLocalArtifactKeyHash(const ShaderCacheKey &key);
    std::vector<uint8_t> EncodeLocalMeta(const ShaderLocalMetaRecord &record);
    bool                 DecodeLocalMeta(const std::vector<uint8_t> &bytes, ShaderLocalMetaRecord &out);
    std::vector<uint8_t> EncodeLocalArtifact(const ShaderLocalArtifactRecord &record);
    bool                 DecodeLocalArtifact(const std::vector<uint8_t> &bytes, ShaderLocalArtifactRecord &out);

    // Content-addressed development / incremental-cook DDC decoupled from PRODUCTS index.bin.
    // Storage layout: <root>/v1/<platform>-<target>/{meta,artifacts,blobs}/<hash>.bin
    class ShaderLocalCache {
    public:
        explicit ShaderLocalCache(FileSystemPtr root, ShaderCacheOptions options = {});

        sky::IFileSystem *GetRoot() const
        {
            return mRoot.Get();
        }
        const FileSystemPtr &GetRootPtr() const
        {
            return mRoot;
        }
        const ShaderCacheOptions &GetOptions() const
        {
            return mOptions;
        }

        static std::string BucketName(ShaderPlatform platform, ShaderTarget target);
        static bool        VerifyDependencies(ShaderFileSystem &sourceFs, const std::vector<ShaderSourceDepHash> &depHashes);

        bool LoadMeta(const ShaderLocalMetaKey          &key,
                      ShaderFileSystem                  &sourceFs,
                      std::vector<ShaderVariantBinding> &outBindings,
                      std::vector<ShaderSourceDepHash>  &outDepHashes) const;
        bool StoreMeta(const ShaderLocalMetaKey                &key,
                       const std::vector<ShaderVariantBinding> &bindings,
                       const std::vector<ShaderSourceDepHash>  &depHashes) const;

        bool LoadArtifact(const ShaderCacheKey             &key,
                          ShaderFileSystem                 &sourceFs,
                          ShaderCompileResult              &outResult,
                          std::vector<ShaderSourceDepHash> *outDepHashes = nullptr) const;
        bool StoreArtifact(const ShaderCacheKey                   &key,
                           const ShaderCompileResult              &result,
                           const std::vector<ShaderSourceDepHash> &depHashes,
                           std::string                            *error = nullptr) const;

        // Evicts oldest artifact manifests and unreferenced blobs when total disk usage exceeds maxDiskBytes.
        size_t PruneIfNeeded(uint32_t minAgeSeconds = 60) const;

        uint64_t RecoveryCount() const
        {
            return mRecoveries.load(std::memory_order_relaxed);
        }
        uint64_t BlobsWritten() const
        {
            return mBlobsWritten.load(std::memory_order_relaxed);
        }
        uint64_t EntriesWritten() const
        {
            return mEntriesWritten.load(std::memory_order_relaxed);
        }

    private:
        std::string MetaPath(const ShaderLocalMetaKey &key) const;
        std::string ArtifactPath(const ShaderCacheKey &key) const;
        std::string BlobPath(ShaderPlatform platform, ShaderTarget target, uint64_t artifactId) const;
        void        TouchIfStale(const std::string &relativePath) const;

        FileSystemPtr                 mRoot;
        ShaderCacheOptions            mOptions;
        mutable std::atomic<uint64_t> mRecoveries{0};
        mutable std::atomic<uint64_t> mBlobsWritten{0};
        mutable std::atomic<uint64_t> mEntriesWritten{0};
    };

} // namespace sky::aurora
