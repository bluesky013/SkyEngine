#include <aurora/shader/ShaderCacheService.h>

#include <aurora/shader/ShaderFileSystem.h>

#include <filesystem>

namespace sky::aurora {
    namespace {
        constexpr const char *kDefaultMemoryRootKey = "mem:default";

        std::string RootIdentity(const sky::IFileSystem &root)
        {
            const auto path = root.GetPath().GetStr();
            if (!path.empty()) {
                return "path:" + path;
            }
            return "ptr:" + std::to_string(reinterpret_cast<uintptr_t>(&root));
        }

        uint64_t ProductMemoryKeyHash(const std::string                     &rootKey,
                                      const std::string                     &sourcePath,
                                      const ShaderPublishedRequest          &request,
                                      const std::vector<ShaderVariantValue> &selection)
        {
            uint64_t hash = HashMixBytes(kFnv1aBasis, rootKey);
            hash          = HashMixBytes(HashMixU64(hash, sourcePath.size()), sourcePath);
            hash          = HashMixU64(hash, ArtifactKey(request));
            hash          = HashMixU64(hash, HashShaderVariants(selection));
            return hash;
        }

        uint64_t ApproxArtifactBytes(const ShaderStageArtifact &artifact)
        {
            return artifact.data.size() + 1024u;
        }

        bool QueryIndexStamp(const sky::IFileSystem &root, const std::string &subDir, uint64_t &sizeOut, int64_t &mtimeOut)
        {
            const auto rootStr = root.GetPath().GetStr();
            if (rootStr.empty()) {
                return false;
            }
            const auto      indexPath = std::filesystem::path(rootStr) / (subDir.empty() ? "index.bin" : subDir + "/index.bin");
            std::error_code ec;
            const auto      size = std::filesystem::file_size(indexPath, ec);
            if (ec) {
                return false;
            }
            const auto mtime = std::filesystem::last_write_time(indexPath, ec);
            if (ec) {
                return false;
            }
            sizeOut  = size;
            mtimeOut = mtime.time_since_epoch().count();
            return true;
        }
    } // namespace

    ShaderCacheService &ShaderCacheService::Get()
    {
        return *Singleton<ShaderCacheService>::Get();
    }

    void ShaderCacheService::ConfigureLocalCache(FileSystemPtr localRoot, ShaderCacheOptions options)
    {
        if (!localRoot) {
            ShutdownLocalCache();
            return;
        }
        ConfigureLocalCache(std::make_shared<ShaderLocalCache>(std::move(localRoot), options));
    }

    void ShaderCacheService::ConfigureLocalCache(std::shared_ptr<ShaderLocalCache> localCache)
    {
        std::shared_ptr<ShaderLocalCache> configured;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mDefaultLocal = std::move(localCache);
            if (mDefaultLocal) {
                mOptions = mDefaultLocal->GetOptions();
            }
            configured = mDefaultLocal;
        }
        if (configured) {
            (void)configured->PruneIfNeeded();
        }
    }

    void ShaderCacheService::ShutdownLocalCache()
    {
        std::shared_ptr<ShaderLocalCache> previous;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            previous = std::move(mDefaultLocal);
            for (auto it = mDevLru.begin(); it != mDevLru.end();) {
                if (it->rootKey == kDefaultMemoryRootKey) {
                    ++it;
                    continue;
                }
                mDevBytes = mDevBytes > it->approxBytes ? mDevBytes - it->approxBytes : 0;
                mDevMap.erase(it->hash);
                it = mDevLru.erase(it);
            }
            mProductLru.clear();
            mProductMap.clear();
            mProductBytes = 0;
            for (auto it = mMetaMap.begin(); it != mMetaMap.end();) {
                if (it->second.rootKey == kDefaultMemoryRootKey) {
                    ++it;
                } else {
                    it = mMetaMap.erase(it);
                }
            }
            mProductIndices.clear();
        }
        if (previous) {
            (void)previous->PruneIfNeeded();
        }
    }

    std::shared_ptr<ShaderLocalCache> ShaderCacheService::GetDefaultLocalCache() const
    {
        std::lock_guard<std::mutex> lock(mMutex);
        return mDefaultLocal;
    }

    void ShaderCacheService::SetMemoryOnlyCacheEnabled(bool enabled)
    {
        mMemoryOnlyEnabled.store(enabled, std::memory_order_release);
    }

    bool ShaderCacheService::IsMemoryOnlyCacheEnabled() const noexcept
    {
        return mMemoryOnlyEnabled.load(std::memory_order_acquire);
    }

    bool ShaderCacheService::LookupMemoryByRoot(const std::string                &rootKey,
                                                const ShaderCacheKey             &key,
                                                ShaderFileSystem                 &sourceFs,
                                                ShaderCompileResult              &outResult,
                                                std::vector<ShaderSourceDepHash> *outDepHashes) const
    {
        const uint64_t                   hash = HashMixBytes(CompileHash(key), rootKey);
        ShaderStageArtifactPtr           artifact;
        std::vector<ShaderSourceDepHash> deps;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            const auto                  it = mDevMap.find(hash);
            if (it == mDevMap.end() || it->second->rootKey != rootKey || it->second->key != key) {
                return false;
            }
            mDevLru.splice(mDevLru.begin(), mDevLru, it->second);
            artifact = it->second->artifact;
            deps     = it->second->depHashes;
        }
        if (!artifact || !ShaderLocalCache::VerifyDependencies(sourceFs, deps)) {
            return false;
        }
        ShaderCompileResult loaded;
        static_cast<ShaderStageArtifact &>(loaded) = *artifact;
        loaded.depHashes                           = deps;
        if (outDepHashes != nullptr) {
            *outDepHashes = std::move(deps);
        }
        outResult = std::move(loaded);
        return true;
    }

    void ShaderCacheService::StoreMemoryByRoot(const std::string                      &rootKey,
                                               const ShaderCacheKey                   &key,
                                               const ShaderCompileResult              &result,
                                               const std::vector<ShaderSourceDepHash> &depHashes)
    {
        const uint64_t              hash     = HashMixBytes(CompileHash(key), rootKey);
        auto                        artifact = std::make_shared<const ShaderStageArtifact>(result);
        const uint64_t              bytes    = ApproxArtifactBytes(*artifact);
        std::lock_guard<std::mutex> lock(mMutex);
        if (const auto it = mDevMap.find(hash); it != mDevMap.end()) {
            mDevBytes = mDevBytes > it->second->approxBytes ? mDevBytes - it->second->approxBytes : 0;
            mDevLru.erase(it->second);
            mDevMap.erase(it);
        }
        mDevLru.push_front({hash, rootKey, key, std::move(artifact), depHashes, bytes});
        mDevMap[hash] = mDevLru.begin();
        mDevBytes += bytes;
        EvictDevLruLocked();
    }

    bool ShaderCacheService::LookupMemory(const sky::IFileSystem           &cacheRoot,
                                          const ShaderCacheKey             &key,
                                          ShaderFileSystem                 &sourceFs,
                                          ShaderCompileResult              &outResult,
                                          std::vector<ShaderSourceDepHash> *outDepHashes) const
    {
        return LookupMemoryByRoot(RootIdentity(cacheRoot), key, sourceFs, outResult, outDepHashes);
    }

    void ShaderCacheService::StoreMemory(const sky::IFileSystem                 &cacheRoot,
                                         const ShaderCacheKey                   &key,
                                         const ShaderCompileResult              &result,
                                         const std::vector<ShaderSourceDepHash> &depHashes)
    {
        StoreMemoryByRoot(RootIdentity(cacheRoot), key, result, depHashes);
    }

    bool ShaderCacheService::LookupMemoryDefault(const ShaderCacheKey             &key,
                                                 ShaderFileSystem                 &sourceFs,
                                                 ShaderCompileResult              &outResult,
                                                 std::vector<ShaderSourceDepHash> *outDepHashes) const
    {
        return LookupMemoryByRoot(kDefaultMemoryRootKey, key, sourceFs, outResult, outDepHashes);
    }

    void ShaderCacheService::StoreMemoryDefault(const ShaderCacheKey                   &key,
                                                const ShaderCompileResult              &result,
                                                const std::vector<ShaderSourceDepHash> &depHashes)
    {
        StoreMemoryByRoot(kDefaultMemoryRootKey, key, result, depHashes);
    }

    bool ShaderCacheService::LookupProductMemory(const sky::IFileSystem                &offlineRoot,
                                                 const std::string                     &sourcePath,
                                                 const ShaderPublishedRequest          &request,
                                                 const std::vector<ShaderVariantValue> &selection,
                                                 ShaderCompileResult                   &outResult) const
    {
        const std::string      rootKey = RootIdentity(offlineRoot);
        const uint64_t         hash    = ProductMemoryKeyHash(rootKey, sourcePath, request, selection);
        ShaderStageArtifactPtr artifact;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            const auto                  it = mProductMap.find(hash);
            if (it == mProductMap.end() || it->second->rootKey != rootKey || it->second->sourcePath != sourcePath ||
                it->second->request != request || it->second->selection != selection) {
                return false;
            }
            mProductLru.splice(mProductLru.begin(), mProductLru, it->second);
            artifact = it->second->artifact;
        }
        if (!artifact) {
            return false;
        }
        ShaderCompileResult loaded;
        static_cast<ShaderStageArtifact &>(loaded) = *artifact;
        loaded.selection                           = selection;
        outResult                                  = std::move(loaded);
        return true;
    }

    void ShaderCacheService::StoreProductMemory(const sky::IFileSystem                &offlineRoot,
                                                const std::string                     &sourcePath,
                                                const ShaderPublishedRequest          &request,
                                                const std::vector<ShaderVariantValue> &selection,
                                                const ShaderCompileResult             &result)
    {
        const std::string rootKey  = RootIdentity(offlineRoot);
        const uint64_t    hash     = ProductMemoryKeyHash(rootKey, sourcePath, request, selection);
        auto              artifact = std::make_shared<const ShaderStageArtifact>(result);
        const uint64_t    bytes    = ApproxArtifactBytes(*artifact);
        std::lock_guard<std::mutex> lock(mMutex);
        if (const auto it = mProductMap.find(hash); it != mProductMap.end()) {
            mProductBytes = mProductBytes > it->second->approxBytes ? mProductBytes - it->second->approxBytes : 0;
            mProductLru.erase(it->second);
            mProductMap.erase(it);
        }
        mProductLru.push_front({hash, rootKey, sourcePath, request, selection, std::move(artifact), bytes});
        mProductMap[hash] = mProductLru.begin();
        mProductBytes += bytes;
        EvictProductLruLocked();
    }

    bool ShaderCacheService::LookupMetaMemoryByRoot(const std::string                 &rootKey,
                                                    const ShaderLocalMetaKey          &key,
                                                    ShaderFileSystem                  &sourceFs,
                                                    std::vector<ShaderVariantBinding> &outBindings,
                                                    std::vector<ShaderSourceDepHash>  &outDepHashes) const
    {
        const uint64_t                    hash = HashMixBytes(ComputeLocalMetaKeyHash(key), rootKey);
        std::vector<ShaderVariantBinding> bindings;
        std::vector<ShaderSourceDepHash>  deps;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            const auto                  it = mMetaMap.find(hash);
            if (it == mMetaMap.end() || it->second.rootKey != rootKey || it->second.key != key) {
                return false;
            }
            bindings = it->second.bindings;
            deps     = it->second.depHashes;
        }
        if (!ShaderLocalCache::VerifyDependencies(sourceFs, deps)) {
            return false;
        }
        outBindings  = std::move(bindings);
        outDepHashes = std::move(deps);
        return true;
    }

    void ShaderCacheService::StoreMetaMemoryByRoot(const std::string                       &rootKey,
                                                   const ShaderLocalMetaKey                &key,
                                                   const std::vector<ShaderVariantBinding> &bindings,
                                                   const std::vector<ShaderSourceDepHash>  &depHashes)
    {
        const uint64_t              hash = HashMixBytes(ComputeLocalMetaKeyHash(key), rootKey);
        std::lock_guard<std::mutex> lock(mMutex);
        if (mMetaMap.size() >= mOptions.maxMemoryEntries * 2u) {
            mMetaMap.clear();
        }
        mMetaMap[hash] = {hash, rootKey, key, bindings, depHashes};
    }

    bool ShaderCacheService::LookupMetaMemory(const sky::IFileSystem            &cacheRoot,
                                              const ShaderLocalMetaKey          &key,
                                              ShaderFileSystem                  &sourceFs,
                                              std::vector<ShaderVariantBinding> &outBindings,
                                              std::vector<ShaderSourceDepHash>  &outDepHashes) const
    {
        return LookupMetaMemoryByRoot(RootIdentity(cacheRoot), key, sourceFs, outBindings, outDepHashes);
    }

    void ShaderCacheService::StoreMetaMemory(const sky::IFileSystem                  &cacheRoot,
                                             const ShaderLocalMetaKey                &key,
                                             const std::vector<ShaderVariantBinding> &bindings,
                                             const std::vector<ShaderSourceDepHash>  &depHashes)
    {
        StoreMetaMemoryByRoot(RootIdentity(cacheRoot), key, bindings, depHashes);
    }

    bool ShaderCacheService::LookupMetaMemoryDefault(const ShaderLocalMetaKey          &key,
                                                     ShaderFileSystem                  &sourceFs,
                                                     std::vector<ShaderVariantBinding> &outBindings,
                                                     std::vector<ShaderSourceDepHash>  &outDepHashes) const
    {
        return LookupMetaMemoryByRoot(kDefaultMemoryRootKey, key, sourceFs, outBindings, outDepHashes);
    }

    void ShaderCacheService::StoreMetaMemoryDefault(const ShaderLocalMetaKey                &key,
                                                    const std::vector<ShaderVariantBinding> &bindings,
                                                    const std::vector<ShaderSourceDepHash>  &depHashes)
    {
        StoreMetaMemoryByRoot(kDefaultMemoryRootKey, key, bindings, depHashes);
    }

    std::shared_ptr<const ShaderCacheIndexLookup> ShaderCacheService::GetOrLoadProductIndex(sky::IFileSystem &root, uint32_t target) const
    {
        const std::string targetDir = ShaderTargetDirName(target);
        const std::string cacheKey  = RootIdentity(root) + "|" + targetDir;
        uint64_t          fileSize  = 0;
        int64_t           mtimeTick = 0;
        const bool        hasStamp  = QueryIndexStamp(root, targetDir, fileSize, mtimeTick);
        const bool        cacheable = hasStamp || root.IsReadOnly();

        if (cacheable) {
            std::lock_guard<std::mutex> lock(mMutex);
            const auto                  it = mProductIndices.find(cacheKey);
            if (it != mProductIndices.end()) {
                if (!hasStamp && !it->second.hasStamp) {
                    return it->second.lookup;
                }
                if (hasStamp && it->second.hasStamp && it->second.fileSize == fileSize && it->second.mtimeTick == mtimeTick) {
                    return it->second.lookup;
                }
            }
        }

        ShaderCacheIndex index;
        if (!LoadIndex(root, targetDir, index)) {
            if (cacheable) {
                std::lock_guard<std::mutex> lock(mMutex);
                mProductIndices.erase(cacheKey);
            }
            return {};
        }
        auto lookup = ShaderCacheIndexLookup::Build(std::make_shared<const ShaderCacheIndex>(std::move(index)));
        if (cacheable) {
            std::lock_guard<std::mutex> lock(mMutex);
            mProductIndices[cacheKey] = {lookup, fileSize, mtimeTick, hasStamp};
        }
        return lookup;
    }

    ShaderCacheStats ShaderCacheService::GetStats() const
    {
        ShaderCacheStats stats;
        stats.memoryHits   = mMemoryHits.load(std::memory_order_relaxed);
        stats.offlineHits  = mOfflineHits.load(std::memory_order_relaxed);
        stats.localHits    = mLocalHits.load(std::memory_order_relaxed);
        stats.compiles     = mCompiles.load(std::memory_order_relaxed);
        stats.inspectCalls = mInspectCalls.load(std::memory_order_relaxed);
        const auto local   = GetDefaultLocalCache();
        if (local) {
            stats.localRecoveries = local->RecoveryCount();
            stats.blobsWritten    = local->BlobsWritten();
            stats.entriesWritten  = local->EntriesWritten();
        }
        return stats;
    }

    void ShaderCacheService::ResetStats()
    {
        mMemoryHits.store(0, std::memory_order_relaxed);
        mOfflineHits.store(0, std::memory_order_relaxed);
        mLocalHits.store(0, std::memory_order_relaxed);
        mCompiles.store(0, std::memory_order_relaxed);
        mInspectCalls.store(0, std::memory_order_relaxed);
    }

    void ShaderCacheService::ClearMemoryCache()
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mDevLru.clear();
        mDevMap.clear();
        mDevBytes = 0;
        mProductLru.clear();
        mProductMap.clear();
        mProductBytes = 0;
        mMetaMap.clear();
        mProductIndices.clear();
    }

    void ShaderCacheService::ResetForTesting()
    {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mDefaultLocal.reset();
            mOptions = {};
            mMemoryOnlyEnabled.store(false, std::memory_order_release);
        }
        ClearMemoryCache();
        ResetStats();
    }

    void ShaderCacheService::EvictDevLruLocked()
    {
        while (mDevLru.size() > mOptions.maxMemoryEntries || (mOptions.maxMemoryBytes > 0 && mDevBytes > mOptions.maxMemoryBytes && mDevLru.size() > 1)) {
            const auto &victim = mDevLru.back();
            mDevBytes          = mDevBytes > victim.approxBytes ? mDevBytes - victim.approxBytes : 0;
            mDevMap.erase(victim.hash);
            mDevLru.pop_back();
        }
    }

    void ShaderCacheService::EvictProductLruLocked()
    {
        while (mProductLru.size() > mOptions.maxMemoryEntries ||
               (mOptions.maxMemoryBytes > 0 && mProductBytes > mOptions.maxMemoryBytes && mProductLru.size() > 1)) {
            const auto &victim = mProductLru.back();
            mProductBytes      = mProductBytes > victim.approxBytes ? mProductBytes - victim.approxBytes : 0;
            mProductMap.erase(victim.hash);
            mProductLru.pop_back();
        }
    }

} // namespace sky::aurora
