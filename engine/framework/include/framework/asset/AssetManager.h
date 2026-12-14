//
// Created by blues on 2024/6/16.
//

#pragma once

#include <core/environment/Singleton.h>
#include <core/file/FileSystem.h>
#include <core/util/ImmutableBytes.h>

#include <framework/asset/Asset.h>
#include <framework/asset/AssetExecutor.h>
#include <framework/asset/AssetProduct.h>
#include <framework/asset/AssetProductBundle.h>
#include <framework/asset/ProductCodec.h>
#include <framework/asset/ProductIndex.h>
#include <framework/compression/Compressor.h>

#include <atomic>
#include <deque>
#include <future>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace sky {

    struct AssetBuildResult;
    class AssetDependencyGraph;
    class ICookRunner;
    class ISourceCatalog;
    enum class AssetLoadPolicy { AllowCook, ProductsOnly };

    struct AssetProductData {
        Uuid                 uuid;
        std::string          type;
        std::vector<Uuid>    dependencies;
        std::vector<uint8_t> payload;
    };

    class AssetLoadRequest {
    public:
        bool IsResolved() const
        {
            return resolved.load(std::memory_order_acquire);
        }
        AssetPtr GetAsset() const
        {
            return IsResolved() ? asset : nullptr;
        }

    private:
        friend class AssetManager;
        AssetPtr          asset;
        std::atomic<bool> resolved{false};
    };

    class AssetManager : public Singleton<AssetManager> {
    public:
        AssetManager();
        ~AssetManager() override = default;

        void SetWorkFileSystem(const FileSystemPtr &fs);
        // The host must drain loads/callbacks first; metadata handlers and their code leases survive sessions.
        bool     ResetRuntimeState();
        uint64_t GetProductChangeSerial() const
        {
            return productChangeSerial.load(std::memory_order_acquire);
        }
        // Returns true if incremental changes since lastSerial fit in the ring buffer (populating outChanged
        // and advancing lastSerial); returns false if caller fell behind and must perform a full refresh.
        bool ConsumeProductChanges(uint64_t &lastSerial, std::vector<Uuid> &outChanged) const;
        void SetSourceCatalog(ISourceCatalog *catalog)
        {
            sourceCatalog = catalog;
        }
        // Select the cook backend. Null keeps the built-in inline in-process path.
        void SetCookRunner(ICookRunner *runner);
        // Re-read every bundle's product.idx without evicting unrelated cached assets.
        void RefreshProductIndex();
        // Compress product headers with the given codec (see CompressionManager). Off by default.
        void SetProductCompression(CompressionMethod method)
        {
            compressionMethod = method;
            compressProducts  = true;
        }
        void DisableProductCompression()
        {
            compressProducts = false;
        }
        void AddAssetProductBundle(AssetProductBundle *bundle);
        // Reuses one tool bundle; an existing key must have the same writable native directory.
        ProductStatus EnsureAssetProductBundle(const NativeFileSystemPtr &directory, const ProductBundleKey &key);
        // Look up the filesystem for a named product bundle (empty key returns first bundle).
        FileSystemPtr GetBundleFileSystem(const ProductBundleKey &key) const;
        // Remove cooked product files and product.idx entries across all writable bundles and notify consumers.
        void RemoveProductsFromWritableBundles(std::span<const Uuid> uuids);
        // Remove a stale logical path mapping from product.idx across all writable bundles.
        void RemoveProductPathFromWritableBundles(std::string_view logicalPath);
        // Whether a product for the uuid exists in a specific bundle.
        bool HasProduct(const Uuid &uuid, const ProductBundleKey &bundle) const;
        // Offline inspection validates prefix, header, and full bulk checksum without mutating cache.
        ProductStatus InspectProduct(const Uuid &uuid, const ProductBundleKey &bundle, AssetProductInspection &out) const;

        AssetPtr FindAsset(const Uuid &uuid) const;
        AssetPtr FindOrCreateAsset(const Uuid &uuid, const Name &type);

        AssetPtr LoadAsset(const Uuid &uuid, AssetLoadPolicy policy = AssetLoadPolicy::AllowCook);
        // Non-blocking async load: runs header I/O on ioPool with zero calling-thread disk I/O.
        std::shared_ptr<AssetLoadRequest> LoadAssetAsync(const Uuid &uuid, AssetLoadPolicy policy = AssetLoadPolicy::ProductsOnly);
        ProductStatus
        SaveAsset(const AssetPtr &asset, const ProductBundleKey &bundleKey, const std::shared_ptr<const AssetPublicationGuard> &publication = {});
        ProductStatus SaveProducts(std::span<const AssetPtr>                           products,
                                   const ProductBundleKey                             &bundleKey,
                                   const std::shared_ptr<const AssetPublicationGuard> &publication = {});
        // The producer validates its codec payload without requiring a runtime handler.
        ProductStatus SaveProductData(std::span<const AssetProductData>                   products,
                                      const ProductBundleKey                             &bundleKey,
                                      const std::shared_ptr<const AssetPublicationGuard> &publication = {});
        AssetPtr      CreateBuildAsset(const Uuid &uuid, const Name &type) const;
        // The caller exclusively owns fresh build inputs and keeps handler registrations stable for this synchronous call.
        // Returned ready copies never enter the global cache or publish load events.
        ProductStatus
        AdmitTransientProducts(std::span<const AssetPtr> products, std::vector<AssetPtr> &out, AssetAdmissionStats *stats = nullptr) const;
        // Copies and validates fresh owned bytes; an exact handler-owned metadata proof permits later bulk-only reuse.
        ProductStatus SealTransientBulk(const AssetPtr &freshProduct, std::shared_ptr<const ImmutableAssetBulk> &out) const;
        // Caller serializes access to the ready source; metadata/dependencies remain independent and streamed bulk is rejected.
        // Reusing the UUID is only for an unchanged version; modified metadata or dependencies require a new UUID.
        ProductStatus CloneBuildAsset(const AssetPtr &readyProduct, const Uuid &newId, AssetPtr &out) const;

        // Paths normalize lexically; invalid, missing or conflicting logical identities return an invalid UUID.
        Uuid ResolveProductPath(std::string_view path);
        // Also queries the editor catalog when allowed; resolution never starts a cook or load.
        Uuid     ResolveAssetPath(std::string_view path, AssetLoadPolicy policy = AssetLoadPolicy::AllowCook);
        AssetPtr LoadAssetFromPath(const std::string &path, AssetLoadPolicy policy = AssetLoadPolicy::AllowCook);

        const FileSystemPtr &GetWorkSpaceFS() const
        {
            return workSpace;
        }

        template <typename T>
        std::shared_ptr<Asset<T>> LoadAssetFromPath(const std::string &path, AssetLoadPolicy policy = AssetLoadPolicy::AllowCook)
        {
            const auto asset = LoadAssetFromPath(path, policy);
            return asset && asset->GetType() == Name(std::string(AssetTraits<T>::ASSET_TYPE).c_str()) ? std::static_pointer_cast<Asset<T>>(asset)
                                                                                                      : nullptr;
        }

        template <typename T>
        std::shared_ptr<Asset<T>> LoadAsset(const Uuid &uuid, AssetLoadPolicy policy = AssetLoadPolicy::AllowCook)
        {
            const auto asset = LoadAsset(uuid, policy);
            return asset && asset->GetType() == Name(std::string(AssetTraits<T>::ASSET_TYPE).c_str()) ? std::static_pointer_cast<Asset<T>>(asset)
                                                                                                      : nullptr;
        }

        template <typename T>
        std::shared_ptr<Asset<T>> FindAsset(const Uuid &uuid)
        {
            const auto asset = FindAsset(uuid);
            return asset && asset->GetType() == Name(std::string(AssetTraits<T>::ASSET_TYPE).c_str()) ? std::static_pointer_cast<Asset<T>>(asset)
                                                                                                      : nullptr;
        }

        template <typename T>
        std::shared_ptr<Asset<T>> FindOrCreateAsset(const Uuid &uuid)
        {
            return std::static_pointer_cast<Asset<T>>(FindOrCreateAsset(uuid, Name(std::string(AssetTraits<T>::ASSET_TYPE).c_str())));
        }

        FilePtr OpenFile(const Uuid &uuid) const;

        // Build the runtime dependency graph from loaded product assets.
        void BuildDependencyGraph(AssetDependencyGraph &graph) const;

        void RegisterAssetHandler(const std::string_view &type, AssetHandlerBase *handler);
        template <class T>
        void RegisterAssetHandler()
        {
            RegisterAssetHandler(AssetTraits<T>::ASSET_TYPE, new AssetHandler<T>());
        }

    private:
        struct TransientAdmissionBatch;
        struct InFlightLoad {
            std::mutex mutex;
        };
        struct ProductChangeEntry {
            uint64_t          serial = 0;
            std::vector<Uuid> uuids;
        };

        ProductStatus        ValidateTransientBatch(std::span<const AssetPtr> products, TransientAdmissionBatch &batch) const;
        static ProductStatus TopologicalTransientAdmission(TransientAdmissionBatch &batch);
        static void          PublishTransientAdmission(TransientAdmissionBatch &batch, std::vector<AssetPtr> &out, AssetAdmissionStats *stats);

        Uuid FindProductPath(std::string_view canonical, bool &ambiguous);
        bool HasCycleLocked(const Uuid &from, std::span<const Uuid> deps) const;
        void RegisterLoadedDepsLocked(const Uuid &id, std::span<const Uuid> deps);
        void ClearInFlightDeps(const Uuid &id);
        void SweepExpiredAssetsLocked();
        void PinActiveBulkBeforeReplace(std::span<const Uuid> uuids);
        void NotifyProductsChanged(std::span<const Uuid> products, const FileSystemPtr &changedBundleFs = {});

        std::shared_ptr<InFlightLoad> AcquireLoadSlot(const Uuid &uuid);
        void                          ReleaseLoadSlot(const Uuid &uuid, const std::shared_ptr<InFlightLoad> &slot);

        void     OnCookFinished(const AssetBuildResult &result);
        void     CompleteCookMember(const AssetBuildResult &result);
        AssetPtr LoadAssetOnDemand(const Uuid &uuid);
        bool     DeserializeProduct(const Uuid &uuid, const AssetPtr &destination, const TaskNodePtr &completion);
        bool     LoadInto(const AssetPtr &asset, const IStreamArchivePtr &payload);
        void     CompleteLoad(const AssetPtr &asset, bool success);

        FileSystemPtr GetBundleFs(const ProductBundleKey &key) const;
        ProductStatus EncodeProduct(const AssetPtr &asset, std::vector<uint8_t> &out) const;

        struct EncodedProduct {
            Uuid                 uuid;
            std::vector<uint8_t> bytes;
        };
        ProductStatus PublishProducts(std::span<const EncodedProduct>                     products,
                                      const ProductBundleKey                             &bundleKey,
                                      const std::shared_ptr<const AssetPublicationGuard> &publication);
        void          InvalidateProducts(std::span<const Uuid> products);

        std::atomic<uint64_t> productChangeSerial{0};
        FileSystemPtr         workSpace;
        ISourceCatalog       *sourceCatalog     = nullptr;
        bool                  compressProducts  = false;
        CompressionMethod     compressionMethod = CompressionMethod::LZ4;
        ICookRunner          *cookRunner        = nullptr;

        mutable std::shared_mutex                                   handlerMutex;
        std::unordered_map<Name, std::unique_ptr<AssetHandlerBase>> assetHandlers;

        mutable std::shared_mutex                                  bundleMutex;
        std::vector<std::unique_ptr<AssetProductBundle>>           bundles;
        std::unordered_map<ProductBundleKey, AssetProductBundle *> toolBundles;

        // Per-bundle binary SPDI v1 product.idx cache (internally thread-safe).
        ProductIndexCache productIndices;

        struct PendingCook {
            std::unordered_set<std::string> targets;
            std::string                     path;
            TaskNodePtr                     completion;
            Uuid                            owner;
            AssetPtr                        placeholder;
            Uuid                            requestId;
        };

        // L5 short-lived mutex: NEVER held across disk I/O, thread joins, or callbacks.
        mutable std::mutex                                              slotMutex;
        std::unordered_map<Uuid, std::weak_ptr<AssetBase>>              assets;
        std::unordered_map<Uuid, std::weak_ptr<InFlightLoad>>           inflightSlots;
        std::unordered_map<Uuid, std::vector<Uuid>>                     inFlightDepEdges;
        std::unordered_map<Uuid, std::unordered_set<Uuid>>              reverseDeps;
        std::unordered_map<Uuid, PendingCook>                           pendingJobs;
        std::unordered_map<std::string, Uuid>                           pendingOwners;
        std::deque<ProductChangeEntry>                                  changeFeed;
        static constexpr size_t                                         MAX_CHANGE_FEED = 256;
    };

} // namespace sky
