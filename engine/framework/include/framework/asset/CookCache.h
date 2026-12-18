//
// Created on 2026/12/14.
//

#pragma once

#include <core/file/FileSystem.h>
#include <core/util/Uuid.h>

#include <cstdint>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sky {

    struct CookKeyInput {
        Uuid                                             sourceUuid;
        std::string                                      builderId;
        uint32_t                                         builderVersion      = 1;
        bool                                             isPlatformDependent = false;
        std::string                                      target;
        std::map<std::string, std::string>               effectiveSettings;
        std::span<const uint8_t>                         sourceBytes;
        std::vector<std::pair<std::string, std::string>> extraInputSha256;
        std::vector<std::pair<Uuid, std::string>>        directDepCookKeys;
    };

    struct CookStateEntry {
        Uuid              sourceUuid;
        std::string       cookKey;
        std::vector<Uuid> productUuids;
    };

    struct OrphanReclaimReport {
        uint32_t removedProductFiles = 0;
        uint32_t removedIndexEntries = 0;
        bool     succeeded           = true;
    };

    enum class CookCacheHitTier : uint8_t {
        NONE = 0,
        LOCAL,
        SHARED,
        END
    };

    struct CachePruneReport {
        uint32_t removedEntries = 0;
        uint64_t reclaimedBytes = 0;
        uint64_t remainingBytes = 0;
        bool     succeeded      = true;
    };

    // Versioned SHA-256 incremental cook cache with tiered local/shared DDC, LRU pruning, and orphan GC.
    class CookCache {
    public:
        explicit CookCache(NativeFileSystemPtr workspaceRoot = {}, NativeFileSystemPtr sharedDdcRoot = {});

        void                SetWorkspaceRoot(NativeFileSystemPtr workspaceRoot);
        void                SetSharedDdcRoot(NativeFileSystemPtr sharedDdcRoot);
        NativeFileSystemPtr GetSharedDdcRoot() const;

        static std::string Sha256Hex(std::span<const uint8_t> bytes);
        static std::string ComputeCookKey(const CookKeyInput &input);

        // Load/save per-(target, bundle) state at <workspace>/cache/cook_state/<target>_<bundle>.cookstate.
        bool LoadState(const std::string &target, const std::string &bundle);
        bool SaveState(const std::string &target, const std::string &bundle) const;

        bool GetEntry(const std::string &target, const std::string &bundle, const Uuid &sourceUuid, CookStateEntry &out) const;
        void PutEntry(const std::string &target, const std::string &bundle, CookStateEntry entry);
        void RemoveEntry(const std::string &target, const std::string &bundle, const Uuid &sourceUuid);

        // Returns true when recorded cookKey matches and all recorded products pass fast SPRD v2 header checks.
        bool CanSkip(const std::string   &target,
                     const std::string   &bundle,
                     const Uuid          &sourceUuid,
                     const std::string   &cookKey,
                     const FileSystemPtr &destBundleFs) const;

        // Store cooked products (portable or platform-dependent; target is hashed into cookKey) into local DDC and best-effort shared DDC.
        bool StoreObjects(const std::string &cookKey, const std::vector<Uuid> &productUuids, const FileSystemPtr &sourceBundleFs) const;

        // Reuse cooked products from local DDC, falling back to shared DDC (with read-through write-back to local DDC).
        // When deferredIndexBatch is non-null, appends (canonicalPath, primaryUuid) instead of rewriting product.idx per item.
        bool TryReuseObjects(const std::string                           &cookKey,
                             const FileSystemPtr                         &destBundleFs,
                             std::vector<Uuid>                           &outProductUuids,
                             std::string_view                             logicalPath        = {},
                             const Uuid                                  &primaryUuid        = {},
                             CookCacheHitTier                            *outHitTier         = nullptr,
                             std::vector<std::pair<std::string, Uuid>>   *deferredIndexBatch = nullptr) const;

        // Backward-compatible aliases for portable object reuse.
        bool StorePortableObjects(const std::string &cookKey, const std::vector<Uuid> &productUuids, const FileSystemPtr &sourceBundleFs) const;
        bool TryReusePortableObjects(const std::string   &cookKey,
                                     const FileSystemPtr &destBundleFs,
                                     std::vector<Uuid>   &outProductUuids,
                                     std::string_view     logicalPath = {},
                                     const Uuid          &primaryUuid = {}) const;

        // Atomically commits a batch of (canonicalPath, uuid) entries into destBundleFs/product.idx under one bundle lock.
        static bool CommitIndexBatch(const FileSystemPtr &destBundleFs, std::span<const std::pair<std::string, Uuid>> entries);

        // Evicts oldest DDC entries (by manifest last-write-time) when cache size exceeds maxBytes.
        CachePruneReport        PruneLocalCacheLru(uint64_t maxBytes) const;
        static CachePruneReport PruneObjectStoreLru(const NativeFileSystemPtr &rootFs, const FilePath &objectsDirRel, uint64_t maxBytes);

        // Remove unreferenced <xx>/<uuid>.bin files and prune product.idx entries in destBundleFs.
        static OrphanReclaimReport ReclaimOrphanProducts(const FileSystemPtr &destBundleFs, const std::unordered_set<Uuid> &activeProductUuids);

    private:
        static std::string StateKey(const std::string &target, const std::string &bundle);
        static std::string SanitizeToken(std::string_view token);
        static FilePath    StateRelPath(const std::string &target, const std::string &bundle);
        static FilePath    PortableManifestRelPath(const std::string &cookKey);
        static FilePath    PortableObjectRelPath(const std::string &cookKey, const Uuid &productUuid);
        static FilePath    ManifestRelPath(std::string_view objectsDir, const std::string &cookKey);
        static FilePath    ObjectRelPath(std::string_view objectsDir, const std::string &cookKey, const Uuid &productUuid);
        static bool        StoreObjectsInRoot(const NativeFileSystemPtr &rootFs,
                                              std::string_view           objectsDir,
                                              const std::string         &cookKey,
                                              const std::vector<Uuid>   &sortedProducts,
                                              const FileSystemPtr       &sourceBundleFs);
        static bool        TryReuseObjectsFromRoot(const NativeFileSystemPtr                 &rootFs,
                                                   std::string_view                           objectsDir,
                                                   const std::string                         &cookKey,
                                                   const FileSystemPtr                       &destBundleFs,
                                                   std::vector<Uuid>                         &outProductUuids,
                                                   std::string_view                           logicalPath,
                                                   const Uuid                                &primaryUuid,
                                                   std::vector<std::pair<std::string, Uuid>> *deferredIndexBatch);
        static bool        VerifyProductFast(const FileSystemPtr &bundleFs, const Uuid &productUuid);
        static bool        SaveTextAtomic(const FileSystemPtr &fs, const FilePath &relPath, std::string_view content);
        static bool        InstallObjectIntoBundle(const NativeFileSystemPtr &workspaceFs,
                                                   const FilePath            &srcRelPath,
                                                   const FileSystemPtr       &destBundleFs,
                                                   const FilePath            &destRelPath);

        mutable std::mutex                                                        mutex;
        NativeFileSystemPtr                                                       workspace;
        NativeFileSystemPtr                                                       sharedDdc;
        std::unordered_map<std::string, std::unordered_map<Uuid, CookStateEntry>> states;
    };

} // namespace sky
