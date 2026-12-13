#pragma once

#include <aurora/shader/ShaderCacheStore.h>
#include <aurora/shader/ShaderLocalCache.h>
#include <core/environment/Singleton.h>

#include <atomic>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky::aurora {

    class ShaderFileSystem;

    struct ShaderCacheStats {
        uint64_t memoryHits      = 0;
        uint64_t offlineHits     = 0;
        uint64_t localHits       = 0;
        uint64_t compiles        = 0;
        uint64_t inspectCalls    = 0;
        uint64_t localRecoveries = 0;
        uint64_t blobsWritten    = 0;
        uint64_t entriesWritten  = 0;
    };

    // Process-wide (cross-DLL) layered shader cache coordinator.
    // Remains independent of Framework/Platform; hosts configure the local DDC root explicitly.
    class ShaderCacheService : public Singleton<ShaderCacheService> {
    public:
        static ShaderCacheService &Get();

        void                              ConfigureLocalCache(FileSystemPtr localRoot, ShaderCacheOptions options = {});
        void                              ConfigureLocalCache(std::shared_ptr<ShaderLocalCache> localCache);
        void                              ShutdownLocalCache();
        std::shared_ptr<ShaderLocalCache> GetDefaultLocalCache() const;
        void                              SetMemoryOnlyCacheEnabled(bool enabled);
        bool                              IsMemoryOnlyCacheEnabled() const noexcept;

        bool LookupMemory(const sky::IFileSystem         &cacheRoot,
                          const ShaderCacheKey           &key,
                          ShaderFileSystem               &sourceFs,
                          ShaderCompileResult            &outResult,
                          std::vector<ShaderSourceDepHash> *outDepHashes = nullptr) const;
        void StoreMemory(const sky::IFileSystem                 &cacheRoot,
                         const ShaderCacheKey                   &key,
                         const ShaderCompileResult              &result,
                         const std::vector<ShaderSourceDepHash> &depHashes);
        bool LookupMemoryDefault(const ShaderCacheKey             &key,
                                 ShaderFileSystem                 &sourceFs,
                                 ShaderCompileResult              &outResult,
                                 std::vector<ShaderSourceDepHash> *outDepHashes = nullptr) const;
        void StoreMemoryDefault(const ShaderCacheKey                   &key,
                                const ShaderCompileResult              &result,
                                const std::vector<ShaderSourceDepHash> &depHashes);

        bool LookupProductMemory(const sky::IFileSystem                &offlineRoot,
                                 const std::string                     &sourcePath,
                                 const ShaderPublishedRequest          &request,
                                 const std::vector<ShaderVariantValue> &selection,
                                 ShaderCompileResult                   &outResult) const;
        void StoreProductMemory(const sky::IFileSystem                &offlineRoot,
                                const std::string                     &sourcePath,
                                const ShaderPublishedRequest          &request,
                                const std::vector<ShaderVariantValue> &selection,
                                const ShaderCompileResult             &result);

        bool LookupMetaMemory(const sky::IFileSystem            &cacheRoot,
                              const ShaderLocalMetaKey          &key,
                              ShaderFileSystem                  &sourceFs,
                              std::vector<ShaderVariantBinding> &outBindings,
                              std::vector<ShaderSourceDepHash>  &outDepHashes) const;
        void StoreMetaMemory(const sky::IFileSystem                  &cacheRoot,
                             const ShaderLocalMetaKey                &key,
                             const std::vector<ShaderVariantBinding> &bindings,
                             const std::vector<ShaderSourceDepHash>  &depHashes);
        bool LookupMetaMemoryDefault(const ShaderLocalMetaKey          &key,
                                     ShaderFileSystem                  &sourceFs,
                                     std::vector<ShaderVariantBinding> &outBindings,
                                     std::vector<ShaderSourceDepHash>  &outDepHashes) const;
        void StoreMetaMemoryDefault(const ShaderLocalMetaKey                &key,
                                    const std::vector<ShaderVariantBinding> &bindings,
                                    const std::vector<ShaderSourceDepHash>  &depHashes);

        // Decodes and caches a read-only PRODUCTS index once per (root, target), refreshing if disk stamp changes.
        std::shared_ptr<const ShaderCacheIndexLookup> GetOrLoadProductIndex(sky::IFileSystem &root, uint32_t target) const;

        void RecordMemoryHit()
        {
            mMemoryHits.fetch_add(1, std::memory_order_relaxed);
        }
        void RecordOfflineHit()
        {
            mOfflineHits.fetch_add(1, std::memory_order_relaxed);
        }
        void RecordLocalHit()
        {
            mLocalHits.fetch_add(1, std::memory_order_relaxed);
        }
        void RecordCompile()
        {
            mCompiles.fetch_add(1, std::memory_order_relaxed);
        }
        void RecordInspectCall()
        {
            mInspectCalls.fetch_add(1, std::memory_order_relaxed);
        }

        ShaderCacheStats GetStats() const;
        void             ResetStats();
        void             ClearMemoryCache();
        void             ResetForTesting();

    private:
        friend class Singleton<ShaderCacheService>;
        ShaderCacheService() = default;

        struct DevArtifactEntry {
            uint64_t                         hash = 0;
            std::string                      rootKey;
            ShaderCacheKey                   key;
            ShaderStageArtifactPtr           artifact;
            std::vector<ShaderSourceDepHash> depHashes;
            uint64_t                         approxBytes = 0;
        };

        struct ProductArtifactEntry {
            uint64_t                        hash = 0;
            std::string                     rootKey;
            std::string                     sourcePath;
            ShaderPublishedRequest          request;
            std::vector<ShaderVariantValue> selection;
            ShaderStageArtifactPtr          artifact;
            uint64_t                        approxBytes = 0;
        };

        struct MetaEntry {
            uint64_t                          hash = 0;
            std::string                       rootKey;
            ShaderLocalMetaKey                key;
            std::vector<ShaderVariantBinding> bindings;
            std::vector<ShaderSourceDepHash>  depHashes;
        };

        struct CachedProductIndex {
            std::shared_ptr<const ShaderCacheIndexLookup> lookup;
            uint64_t                                      fileSize  = 0;
            int64_t                                       mtimeTick = 0;
            bool                                          hasStamp  = false;
        };

        bool LookupMemoryByRoot(const std::string                &rootKey,
                                const ShaderCacheKey             &key,
                                ShaderFileSystem                 &sourceFs,
                                ShaderCompileResult              &outResult,
                                std::vector<ShaderSourceDepHash> *outDepHashes) const;
        void StoreMemoryByRoot(const std::string                      &rootKey,
                               const ShaderCacheKey                   &key,
                               const ShaderCompileResult              &result,
                               const std::vector<ShaderSourceDepHash> &depHashes);
        bool LookupMetaMemoryByRoot(const std::string                 &rootKey,
                                    const ShaderLocalMetaKey          &key,
                                    ShaderFileSystem                  &sourceFs,
                                    std::vector<ShaderVariantBinding> &outBindings,
                                    std::vector<ShaderSourceDepHash>  &outDepHashes) const;
        void StoreMetaMemoryByRoot(const std::string                       &rootKey,
                                   const ShaderLocalMetaKey                &key,
                                   const std::vector<ShaderVariantBinding> &bindings,
                                   const std::vector<ShaderSourceDepHash>  &depHashes);
        void EvictDevLruLocked();
        void EvictProductLruLocked();

        mutable std::mutex                                                                mMutex;
        std::shared_ptr<ShaderLocalCache>                                                 mDefaultLocal;
        ShaderCacheOptions                                                                mOptions;
        std::atomic<bool>                                                                 mMemoryOnlyEnabled{false};
        mutable std::list<DevArtifactEntry>                                               mDevLru;
        mutable std::unordered_map<uint64_t, std::list<DevArtifactEntry>::iterator>       mDevMap;
        mutable uint64_t                                                                  mDevBytes = 0;
        mutable std::list<ProductArtifactEntry>                                           mProductLru;
        mutable std::unordered_map<uint64_t, std::list<ProductArtifactEntry>::iterator>   mProductMap;
        mutable uint64_t                                                                  mProductBytes = 0;
        mutable std::unordered_map<uint64_t, MetaEntry>                                   mMetaMap;
        mutable std::unordered_map<std::string, CachedProductIndex>                       mProductIndices;

        std::atomic<uint64_t> mMemoryHits{0};
        std::atomic<uint64_t> mOfflineHits{0};
        std::atomic<uint64_t> mLocalHits{0};
        std::atomic<uint64_t> mCompiles{0};
        std::atomic<uint64_t> mInspectCalls{0};
    };

} // namespace sky::aurora
