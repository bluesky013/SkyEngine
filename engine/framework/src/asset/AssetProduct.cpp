#include <framework/asset/AssetManager.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <core/archive/MemoryStreamArchive.h>
#include <core/thread/ThreadDispatcher.h>
#include <framework/asset/AssetEvent.h>
#include <framework/asset/ISourceCatalog.h>
#include <queue>
#include <thread>
#include <unordered_set>

namespace sky {
    namespace {
        ProductStatus FileStatus(const FileOperationStatus &status)
        {
            return status ? ProductStatus{}
                          : ProductStatus{status.error == FileOperationError::Unsupported ? ProductError::Unsupported
                                          : status.error == FileOperationError::Busy      ? ProductError::Busy
                                                                                          : ProductError::IOError,
                                          status.message};
        }

        FileOperationStatus AcquireProductLockWithRetry(const FileSystemPtr &fs, const FilePath &lockPath, FileLockPtr &out)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
            uint32_t   sleepMs  = 2;
            for (;;) {
                const auto status = fs->AcquireFileLock(lockPath, out);
                if (status || status.error != FileOperationError::Busy) {
                    return status;
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    return status;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
                sleepMs = std::min<uint32_t>(sleepMs * 2u, 25u);
            }
        }
    } // namespace

    std::string
    DescribeAssetOperation(std::string_view message, AssetCommitState state, std::string_view stage, std::span<const AssetRecoveryIssue> recovery)
    {
        std::string result(message);
        if (state == AssetCommitState::CommittedNeedsRepair) {
            result += "; committed, repair required";
        } else if (state == AssetCommitState::RollbackFailed) {
            result += "; rollback failed";
        }
        if (!stage.empty()) {
            result += "; stage: " + std::string(stage);
        }
        for (const auto &issue : recovery) {
            result += "; " + issue.stage + " at " + issue.path.GetStr() + ": " + issue.status.message;
        }
        return result;
    }

    FilePath ProductFilePath(const Uuid &uuid)
    {
        const auto name = uuid.ToString();
        return FilePath(name.substr(0, 2) + "/" + name + ".bin");
    }

    AssetPtr AssetManager::CreateBuildAsset(const Uuid &uuid, const Name &type) const
    {
        std::shared_lock<std::shared_mutex> hLock(handlerMutex);
        const auto                          handler = assetHandlers.find(type);
        if (!uuid || handler == assetHandlers.end() || !handler->second) {
            return {};
        }
        auto asset = handler->second->CreateAsset();
        if (!asset) {
            return {};
        }
        asset->constructionOwner = handler->second->constructionOwner;
        asset->SetUuid(uuid);
        asset->SetType(type);
        return asset;
    }

    ProductStatus AssetManager::EncodeProduct(const AssetPtr &asset, std::vector<uint8_t> &out) const
    {
        if (!asset || !asset->GetUuid() || asset->GetStatus() != AssetBase::Status::INITIAL) {
            return {ProductError::InvalidData, "product publication requires a fresh build asset"};
        }
        OMemoryArchive header;
        {
            std::shared_lock<std::shared_mutex> hLock(handlerMutex);
            const auto                          handler = assetHandlers.find(asset->GetType());
            if (handler == assetHandlers.end() || !handler->second) {
                return {ProductError::InvalidData, "product handler is unavailable"};
            }
            if (!handler->second->SaveChecked(header, asset) || header.Size() == 0 || header.Size() > ProductCodec::MAX_HEADER_BYTES) {
                return {ProductError::InvalidData, "product handler failed checked serialization"};
            }
            IMemoryArchive validationInput(header.Data(), header.Size());
            const auto     validationAsset = handler->second->CreateAsset();
            if (!validationAsset || !handler->second->Load(validationInput, validationAsset)) {
                return {ProductError::InvalidData, "encoded product failed handler validation"};
            }
        }
        return ProductCodec::EncodePayload(asset->uuid, asset->type.GetStr(), asset->dependencies,
                                           {reinterpret_cast<const uint8_t *>(header.Data()), header.Size()}, asset->GetBuildBulk(),
                                           compressProducts, compressionMethod, out);
    }

    void AssetManager::PinActiveBulkBeforeReplace(std::span<const Uuid> uuids)
    {
        std::vector<AssetPtr> toPin;
        {
            std::lock_guard<std::mutex> lock(slotMutex);
            for (const auto &id : uuids) {
                const auto found = assets.find(id);
                if (found != assets.end()) {
                    if (auto alive = found->second.lock(); alive && alive->HasBulk()) {
                        toPin.push_back(std::move(alive));
                    }
                }
            }
        }
        // Perform bulk pinning outside slotMutex so I/O never blocks table lookups.
        for (const auto &asset : toPin) {
            asset->PinBulkForReload();
        }
    }

    void AssetManager::NotifyProductsChanged(std::span<const Uuid> products, const FileSystemPtr &changedBundleFs)
    {
        if (changedBundleFs) {
            productIndices.Invalidate(changedBundleFs);
            (void)productIndices.Get(changedBundleFs);
        }
        std::vector<Uuid> affected;
        {
            std::lock_guard<std::mutex> lock(slotMutex);
            std::unordered_set<Uuid>    visited;
            std::queue<Uuid>            pending;
            for (const auto &id : products) {
                if (id && visited.insert(id).second) {
                    pending.push(id);
                }
            }
            while (!pending.empty()) {
                const Uuid current = pending.front();
                pending.pop();
                affected.push_back(current);
                if (!pendingJobs.contains(current)) {
                    assets.erase(current);
                }
                if (const auto rev = reverseDeps.find(current); rev != reverseDeps.end()) {
                    for (const auto &dependent : rev->second) {
                        if (visited.insert(dependent).second) {
                            pending.push(dependent);
                        }
                    }
                }
            }
            const uint64_t nextSerial = productChangeSerial.fetch_add(1, std::memory_order_acq_rel) + 1;
            changeFeed.push_back({nextSerial, affected});
            if (changeFeed.size() > MAX_CHANGE_FEED) {
                changeFeed.pop_front();
            }
        }
        if (!affected.empty()) {
            ThreadDispatcher::Get()->PostToMain([ids = std::move(affected)]() {
                for (const auto &id : ids) {
                    AsseEvent::BroadCast(id, &IAssetEvent::OnAssetReload);
                }
            });
        }
    }

    void AssetManager::InvalidateProducts(std::span<const Uuid> products)
    {
        NotifyProductsChanged(products);
    }

    ProductStatus
    AssetManager::SaveAsset(const AssetPtr &asset, const ProductBundleKey &bundle, const std::shared_ptr<const AssetPublicationGuard> &publication)
    {
        return SaveProducts(std::array<AssetPtr, 1>{asset}, bundle, publication);
    }

    ProductStatus AssetManager::SaveProducts(std::span<const AssetPtr>                           products,
                                             const ProductBundleKey                             &bundle,
                                             const std::shared_ptr<const AssetPublicationGuard> &publication)
    {
        if (products.empty() || products.size() > 4096) {
            return {ProductError::InvalidData, "product publication requires products within the batch limit"};
        }
        // Encode outside all file/slot locks.
        std::vector<EncodedProduct> encoded;
        encoded.reserve(products.size());
        for (const auto &product : products) {
            if (!product) {
                return {ProductError::InvalidData, "missing product"};
            }
            EncodedProduct output;
            output.uuid = product->GetUuid();
            if (const auto status = EncodeProduct(product, output.bytes); !status) {
                return status;
            }
            encoded.emplace_back(std::move(output));
        }
        return PublishProducts(encoded, bundle, publication);
    }

    ProductStatus AssetManager::SaveProductData(std::span<const AssetProductData>                   products,
                                                const ProductBundleKey                             &bundle,
                                                const std::shared_ptr<const AssetPublicationGuard> &publication)
    {
        if (products.empty() || products.size() > 4096) {
            return {ProductError::InvalidData, "product publication requires products within the batch limit"};
        }
        std::vector<EncodedProduct> encoded;
        encoded.reserve(products.size());
        for (const auto &product : products) {
            EncodedProduct output;
            output.uuid = product.uuid;
            if (const auto status = ProductCodec::EncodePayload(product.uuid, product.type, product.dependencies, product.payload, {},
                                                                compressProducts, compressionMethod, output.bytes);
                !status) {
                return status;
            }
            encoded.emplace_back(std::move(output));
        }
        return PublishProducts(encoded, bundle, publication);
    }

    ProductStatus AssetManager::PublishProducts(std::span<const EncodedProduct>                     products,
                                                const ProductBundleKey                             &bundleKey,
                                                const std::shared_ptr<const AssetPublicationGuard> &publication)
    {
        const auto filesystem = GetBundleFs(bundleKey);
        if (!filesystem) {
            return {ProductError::NotFound, "product bundle is unavailable"};
        }
        if (filesystem->IsReadOnly()) {
            return {ProductError::Unsupported, "product bundle filesystem is read-only"};
        }

        struct Output {
            const EncodedProduct *product = nullptr;
            FilePath              staging;
            bool                  owned = false;
        };
        std::unordered_set<Uuid> unique;
        std::vector<Output>      outputs;
        std::vector<Uuid>        published;
        outputs.reserve(products.size());
        published.reserve(products.size());
        for (const auto &product : products) {
            if (!product.uuid || product.bytes.empty() || !unique.insert(product.uuid).second) {
                return {ProductError::InvalidData, "product publication requires unique valid products"};
            }
            Output output;
            output.product = &product;
            output.staging = FilePath(ProductFilePath(product.uuid).GetStr() + "." + Uuid::Create().ToString() + ".tmp");
            outputs.emplace_back(std::move(output));
            published.emplace_back(product.uuid);
        }

        const auto cleanup = [&](ProductStatus status, bool invalidate) {
            for (auto &output : outputs) {
                const auto remove = [&](const FilePath &path) {
                    if (const auto removed = filesystem->RemoveFile(path); !removed) {
                        status.error = ProductError::IOError;
                        status.message += "; cleanup failed: " + removed.message;
                        status.recovery.push_back({"remove-product-file", filesystem->GetPath() / path, removed});
                        if (invalidate) {
                            status.state = AssetCommitState::RollbackFailed;
                        }
                    }
                };
                if (output.owned) {
                    remove(output.staging);
                    output.owned = false;
                }
                if (invalidate) {
                    remove(ProductFilePath(output.product->uuid));
                }
            }
            if (invalidate) {
                InvalidateProducts(published);
            }
            return status;
        };

        // Stage all temporary product files OUTSIDE product.lock and publicationGuard so large disk I/O
        // does not serialize unrelated cooks or time out directory locks.
        for (auto &output : outputs) {
            if (const auto status = filesystem->WriteFileExclusive(output.staging, output.product->bytes); !status) {
                auto failed  = FileStatus(status);
                failed.stage = "stage-product";
                if (status.error != FileOperationError::AlreadyExists && filesystem->FileExist(output.staging)) {
                    failed.recovery.push_back({"stage-product", filesystem->GetPath() / output.staging, status});
                }
                return cleanup(std::move(failed), false);
            }
            output.owned            = true;
            const auto stagedFile   = filesystem->OpenFile(output.staging);
            uint64_t   stagedLength = 0;
            if (!stagedFile || !stagedFile->GetSize(stagedLength) || stagedLength != output.product->bytes.size()) {
                return cleanup({ProductError::IOError, "staged product size differs from encoded bytes"}, false);
            }
        }

        // Pin any retained loaded bulk handles for replaced UUIDs before taking file locks / atomic replace.
        PinActiveBulkBeforeReplace(published);

        // Short critical section: guard check -> product.lock -> atomic renames -> binary product.idx update.
        std::unique_ptr<AssetPublicationScope> sourceScope;
        if (publication) {
            if (const auto status = publication->Acquire(sourceScope); !status) {
                return cleanup(status, false);
            }
        }
        FileLockPtr lock;
        if (const auto locked = AcquireProductLockWithRetry(filesystem, FilePath("product.lock"), lock); !locked) {
            return cleanup(FileStatus(locked), false);
        }

        struct PathSelection {
            std::string canonical;
            Uuid        product;
            Uuid        selected;
            Uuid        observed;
            bool        resolved = false;
            bool        known    = false;
        };
        std::vector<PathSelection> selections;
        if (sourceCatalog) {
            productIndices.Invalidate(filesystem);
            const auto initial = productIndices.Get(filesystem);
            for (const auto &product : products) {
                std::string sourcePath;
                if (!sourceCatalog->GetSourcePath(product.uuid, sourcePath)) {
                    continue;
                }
                std::string canonical;
                if (!NormalizeLogicalPath(sourcePath, canonical)) {
                    continue;
                }
                PathSelection selection{canonical, product.uuid, {}, initial->Find(canonical), false, false};
                selection.resolved = sourceCatalog->ResolvePath(canonical, selection.selected);
                selection.known    = !selection.observed || sourceCatalog->Exists(selection.observed);
                selections.emplace_back(std::move(selection));
            }
        }

        uint32_t replaced = 0;
        for (auto &output : outputs) {
            if (const auto status = filesystem->ReplaceFileAtomic(output.staging, ProductFilePath(output.product->uuid)); !status) {
                auto failed  = FileStatus(status);
                failed.stage = "replace-product";
                failed.state = replaced ? AssetCommitState::CommittedNeedsRepair : AssetCommitState::NotCommitted;
                return cleanup(std::move(failed), replaced != 0);
            }
            // Staging file was atomically moved to final destination; no longer owned for cleanup.
            output.owned = false;
            ++replaced;
        }

        if (sourceCatalog) {
            productIndices.Invalidate(filesystem);
            ProductIndex index;
            bool         indexExisted = false;
            if (!ProductIndex::Load(filesystem, index, &indexExisted) && indexExisted) {
                InvalidateProducts(published);
                return cleanup({ProductError::IOError, "Products committed; existing product index is unreadable or corrupt",
                                AssetCommitState::CommittedNeedsRepair, "load-product-index", {}},
                               false);
            }
            for (const auto &selection : selections) {
                const auto currentId = index.Find(selection.canonical);
                // A newer worker may have published an overlay outside this catalog's snapshot.
                if (currentId != selection.observed || !selection.known) {
                    continue;
                }
                if (selection.resolved && selection.selected == selection.product) {
                    index.Upsert(selection.canonical, selection.product);
                } else if (currentId && (!selection.resolved || currentId != selection.selected)) {
                    index.RemovePath(selection.canonical);
                }
            }
            if (const auto saved = productIndices.Save(filesystem, index); !saved) {
                InvalidateProducts(published);
                return cleanup({ProductError::IOError, "Products committed; product index requires repair: " + saved.status.message,
                                AssetCommitState::CommittedNeedsRepair, "publish-product-index", saved.recovery},
                               false);
            }
        }

        lock.reset();
        sourceScope.reset();
        NotifyProductsChanged(published);
        return {ProductError::None, {}, AssetCommitState::Committed};
    }

    FileSystemPtr AssetManager::GetBundleFileSystem(const ProductBundleKey &key) const
    {
        return GetBundleFs(key);
    }

    void AssetManager::RemoveProductsFromWritableBundles(std::span<const Uuid> uuids)
    {
        if (uuids.empty()) {
            return;
        }
        std::vector<FileSystemPtr> writableBundles;
        {
            std::shared_lock<std::shared_mutex> lock(bundleMutex);
            for (const auto &bundle : bundles) {
                if (bundle && !bundle->IsReadOnly() && bundle->GetFileSystem()) {
                    writableBundles.push_back(bundle->GetFileSystem());
                }
            }
        }
        if (writableBundles.empty()) {
            return;
        }

        PinActiveBulkBeforeReplace(uuids);
        for (const auto &fs : writableBundles) {
            FileLockPtr lock;
            if (!AcquireProductLockWithRetry(fs, FilePath("product.lock"), lock)) {
                continue;
            }
            for (const auto &id : uuids) {
                if (id) {
                    const auto path = ProductFilePath(id);
                    if (fs->FileExist(path)) {
                        fs->RemoveFile(path);
                    }
                }
            }
            productIndices.Invalidate(fs);
            ProductIndex index;
            bool         existed = false;
            if (ProductIndex::Load(fs, index, &existed) && existed) {
                bool changed = false;
                for (const auto &id : uuids) {
                    if (id && index.RemoveUuid(id)) {
                        changed = true;
                    }
                }
                if (changed) {
                    productIndices.Save(fs, index);
                }
            }
        }
        NotifyProductsChanged(uuids);
    }

    void AssetManager::RemoveProductPathFromWritableBundles(std::string_view logicalPath)
    {
        std::string canonical;
        if (!NormalizeLogicalPath(logicalPath, canonical)) {
            return;
        }
        std::vector<FileSystemPtr> writableBundles;
        {
            std::shared_lock<std::shared_mutex> lock(bundleMutex);
            for (const auto &bundle : bundles) {
                if (bundle && !bundle->IsReadOnly() && bundle->GetFileSystem()) {
                    writableBundles.push_back(bundle->GetFileSystem());
                }
            }
        }
        for (const auto &fs : writableBundles) {
            FileLockPtr lock;
            if (!AcquireProductLockWithRetry(fs, FilePath("product.lock"), lock)) {
                continue;
            }
            productIndices.Invalidate(fs);
            ProductIndex index;
            bool         existed = false;
            if (ProductIndex::Load(fs, index, &existed) && existed) {
                if (index.RemovePath(canonical)) {
                    productIndices.Save(fs, index);
                }
            }
        }
    }

} // namespace sky
