//
// Created by blues on 2024/6/16.
//

#include <framework/asset/AssetManager.h>

#include <algorithm>
#include <core/archive/MemoryStreamArchive.h>
#include <core/logger/Logger.h>
#include <core/profile/Profiler.h>
#include <core/thread/ThreadDispatcher.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDependencyProvider.h>
#include <framework/asset/AssetEvent.h>
#include <framework/asset/ICookRunner.h>
#include <framework/asset/ISourceCatalog.h>
#include <framework/platform/PlatformBase.h>
#include <framework/serialization/SerializationContext.h>
#include <limits>
#include <queue>

static const char *TAG = "AssetManager";

namespace sky {

    namespace {
        std::string NormalizeLogicalProductPath(std::string_view input)
        {
            if (input.empty() || input.find(':') != std::string_view::npos || input.find('\0') != std::string_view::npos) {
                return {};
            }
            if (input.front() == '/' || input.front() == '\\') {
                return {};
            }
            std::vector<std::string_view> segments;
            size_t                        position = 0;
            while (position < input.size()) {
                const size_t           separator = input.find_first_of("/\\", position);
                const size_t           end       = separator == std::string_view::npos ? input.size() : separator;
                const std::string_view segment   = input.substr(position, end - position);
                if (segment == "..") {
                    if (segments.empty()) {
                        return {};
                    }
                    segments.pop_back();
                } else if (!segment.empty() && segment != ".") {
                    segments.push_back(segment);
                }
                if (separator == std::string_view::npos) {
                    break;
                }
                position = separator + 1;
            }
            std::string normalized;
            for (const auto segment : segments) {
                if (!normalized.empty()) {
                    normalized.push_back('/');
                }
                normalized.append(segment);
            }
            return normalized;
        }
    } // namespace

    AssetManager::AssetManager() = default;

    void AssetManager::SetWorkFileSystem(const FileSystemPtr &fs)
    {
        workSpace = fs;
    }

    bool AssetManager::ResetRuntimeState()
    {
        {
            std::lock_guard<std::mutex> lock(slotMutex);
            if (!pendingJobs.empty() || !pendingOwners.empty()) {
                return false;
            }
            assets.clear();
            inflightSlots.clear();
            inFlightDepEdges.clear();
            reverseDeps.clear();
            changeFeed.clear();
        }
        {
            std::unique_lock<std::shared_mutex> bLock(bundleMutex);
            toolBundles.clear();
            bundles.clear();
        }
        productIndices.Clear();
        workSpace.Reset(nullptr);
        sourceCatalog     = nullptr;
        cookRunner        = nullptr;
        compressProducts  = false;
        compressionMethod = CompressionMethod::LZ4;
        productChangeSerial.fetch_add(1, std::memory_order_release);
        return true;
    }

    bool AssetManager::ConsumeProductChanges(uint64_t &lastSerial, std::vector<Uuid> &outChanged) const
    {
        outChanged.clear();
        if (lastSerial == productChangeSerial.load(std::memory_order_acquire)) {
            return true;
        }
        std::lock_guard<std::mutex> lock(slotMutex);
        const uint64_t              current = productChangeSerial.load(std::memory_order_acquire);
        if (lastSerial == current) {
            return true;
        }
        if (changeFeed.empty() || lastSerial + 1 < changeFeed.front().serial) {
            lastSerial = current;
            return false;
        }
        std::unordered_set<Uuid> unique;
        for (const auto &entry : changeFeed) {
            if (entry.serial > lastSerial) {
                for (const auto &id : entry.uuids) {
                    if (unique.insert(id).second) {
                        outChanged.push_back(id);
                    }
                }
            }
        }
        lastSerial = current;
        return true;
    }

    void AssetManager::SetCookRunner(ICookRunner *runner)
    {
        cookRunner = runner;
        if (cookRunner != nullptr) {
            cookRunner->SetCompletion([this](const AssetBuildResult &result) { OnCookFinished(result); });
        }
    }

    void AssetManager::RefreshProductIndex()
    {
        std::vector<FileSystemPtr> bundleFsList;
        {
            std::shared_lock<std::shared_mutex> bLock(bundleMutex);
            bundleFsList.reserve(bundles.size());
            for (const auto &bundle : bundles) {
                bundleFsList.push_back(bundle->GetFileSystem());
            }
        }
        for (const auto &bundleFs : bundleFsList) {
            productIndices.Invalidate(bundleFs);
            (void)productIndices.Get(bundleFs);
        }
    }

    void AssetManager::OnCookFinished(const AssetBuildResult &result)
    {
        if (result.retCode == AssetBuildRetCode::SUCCESS) {
            RefreshProductIndex();
        }
        std::vector<Uuid> members;
        {
            std::lock_guard<std::mutex> lock(slotMutex);
            const auto                  pending = pendingOwners.find(result.uuid.ToString() + "#" + result.target);
            if (pending == pendingOwners.end() || pending->second != result.requestId) {
                return;
            }
            pendingOwners.erase(pending);
            for (const auto &[id, job] : pendingJobs) {
                if (job.owner == result.uuid && job.targets.contains(result.target)) {
                    members.push_back(id);
                }
            }
        }
        if (sourceCatalog) {
            sourceCatalog->RefreshOwner(result.uuid);
        }
        if (result.retCode == AssetBuildRetCode::SUCCESS) {
            std::vector<Uuid> changed = members;
            changed.push_back(result.uuid);
            NotifyProductsChanged(changed);
        }
        for (const auto &member : members) {
            auto completed = result;
            completed.uuid = member;
            CompleteCookMember(completed);
        }
    }

    void AssetManager::CompleteCookMember(const AssetBuildResult &result)
    {
        const bool produced = result.retCode == AssetBuildRetCode::SUCCESS && (!sourceCatalog || sourceCatalog->Exists(result.uuid)) &&
                              OpenFile(result.uuid) != nullptr;

        TaskNodePtr completion;
        AssetPtr    placeholder;
        Uuid        owner;
        {
            std::lock_guard<std::mutex> lock(slotMutex);
            const auto                  iter = pendingJobs.find(result.uuid);
            if (iter == pendingJobs.end()) {
                return;
            }
            if (iter->second.requestId != result.requestId || !iter->second.targets.erase(result.target)) {
                return;
            }
            if (!(produced || iter->second.targets.empty())) {
                return;
            }
            owner       = iter->second.owner;
            completion  = iter->second.completion;
            placeholder = iter->second.placeholder;
        }

        const bool scheduled = produced && DeserializeProduct(result.uuid, placeholder, completion);
        if (!scheduled) {
            CompleteLoad(placeholder, false);
        } else {
            completion = nullptr;
        }

        {
            std::lock_guard<std::mutex> lock(slotMutex);
            pendingJobs.erase(result.uuid);
        }
        if (completion) {
            AssetExecutor::Get()->CompleteLoadBarrier(completion);
        }
        if (owner != result.uuid) {
            auto childResult = result;
            if (!scheduled) {
                childResult.retCode = AssetBuildRetCode::FAILED;
                childResult.error   = "owner cook did not produce a readable child product";
            }
            ThreadDispatcher::Get()->PostToMain(
                [childResult]() { AsseEvent::BroadCast(childResult.uuid, &IAssetEvent::OnAssetBuildFinished, childResult); });
        }
    }

    void AssetManager::AddAssetProductBundle(AssetProductBundle *bundle)
    {
        if (!bundle) {
            return;
        }
        FileSystemPtr fs = bundle->GetFileSystem();
        {
            std::unique_lock<std::shared_mutex> bLock(bundleMutex);
            bundles.emplace_back(bundle);
        }
        (void)productIndices.Get(fs);
    }

    ProductStatus AssetManager::EnsureAssetProductBundle(const NativeFileSystemPtr &directory, const ProductBundleKey &key)
    {
        if (!directory || key.empty() || directory->GetPath().GetStr().empty() || directory->IsReadOnly()) {
            return {ProductError::InvalidData, "Tool product bundle requires a key and writable directory"};
        }
        {
            std::unique_lock<std::shared_mutex> bLock(bundleMutex);
            bool                                reused = false;
            for (const auto &bundle : bundles) {
                if (bundle->GetKey() != key) {
                    continue;
                }
                const auto owned = toolBundles.find(key);
                if (reused || owned == toolBundles.end() || owned->second != bundle.get() || bundle->GetFileSystem()->IsReadOnly() ||
                    bundle->GetFileSystem()->GetPath() != directory->GetPath()) {
                    return {ProductError::OwnerConflict, "Product bundle key already belongs to a different directory or layout"};
                }
                reused = true;
            }
            if (reused) {
                return {};
            }
            bundles.emplace_back(std::make_unique<AssetProductBundle>(directory, key));
            toolBundles.emplace(key, bundles.back().get());
        }
        (void)productIndices.Get(directory);
        return {};
    }

    AssetPtr AssetManager::FindAsset(const Uuid &uuid) const
    {
        std::lock_guard<std::mutex> lock(slotMutex);
        const auto                  iter = assets.find(uuid);
        if (iter != assets.end()) {
            if (auto res = iter->second.lock(); res) {
                return res;
            }
        }
        return {};
    }

    AssetPtr AssetManager::FindOrCreateAsset(const Uuid &uuid, const Name &type)
    {
        AssetPtr created;
        {
            std::shared_lock<std::shared_mutex> hLock(handlerMutex);
            const auto                          hIter = assetHandlers.find(type);
            if (hIter == assetHandlers.end() || !hIter->second) {
                LOG_E(TAG, "Asset handler not registered asset %s", uuid.ToString().c_str());
                return {};
            }
            created = hIter->second->CreateAsset();
            if (!created) {
                return {};
            }
            created->constructionOwner = hIter->second->constructionOwner;
        }
        // Initialize identity and type completely BEFORE publishing into assets cache.
        created->SetUuid(uuid);
        created->SetType(type);

        std::lock_guard<std::mutex> lock(slotMutex);
        auto                       &ref = assets[uuid];
        if (auto existing = ref.lock(); existing) {
            return existing->GetType() == type ? existing : AssetPtr{};
        }
        ref = created;
        return created;
    }

    ProductStatus AssetManager::InspectProduct(const Uuid &uuid, const ProductBundleKey &bundle, AssetProductInspection &out) const
    {
        const auto bundleFs = GetBundleFs(bundle);
        if (!uuid || !bundleFs) {
            return {ProductError::NotFound, "product bundle unavailable"};
        }
        const auto file = bundleFs->OpenFile(ProductFilePath(uuid));
        if (!file) {
            return {ProductError::NotFound, "product file unavailable"};
        }
        return ProductCodec::VerifyFullProduct(file, uuid, out);
    }

    struct AssetManager::TransientAdmissionBatch {
        std::vector<AssetPtr>            candidate;
        std::vector<std::vector<size_t>> dependencies;
        std::vector<std::vector<size_t>> users;
        std::vector<size_t>              ordered;
        AssetAdmissionStats              measured;
    };

    ProductStatus
    AssetManager::AdmitTransientProducts(std::span<const AssetPtr> products, std::vector<AssetPtr> &out, AssetAdmissionStats *stats) const
    {
        TransientAdmissionBatch batch;
        if (const auto status = ValidateTransientBatch(products, batch); !status) {
            return status;
        }
        if (const auto status = TopologicalTransientAdmission(batch); !status) {
            return status;
        }
        PublishTransientAdmission(batch, out, stats);
        return {};
    }

    ProductStatus AssetManager::ValidateTransientBatch(std::span<const AssetPtr> products, TransientAdmissionBatch &batch) const
    {
        std::shared_lock<std::shared_mutex> hLock(handlerMutex);
        auto                               &measured   = batch.measured;
        constexpr uint64_t                  MAX_HEADER = 256ULL * 1024 * 1024;
        constexpr uint64_t                  MAX_BULK   = 512ULL * 1024 * 1024;
        constexpr uint64_t                  MAX_TOTAL  = 1024ULL * 1024 * 1024;
        if (products.empty() || products.size() > 4096) {
            return {ProductError::InvalidData, "Transient admission requires between 1 and 4096 products"};
        }

        std::unordered_map<Uuid, size_t> positions;
        uint64_t                         retainedBytes = 0;
        for (size_t i = 0; i < products.size(); ++i) {
            const auto &product = products[i];
            if (!product || !product->uuid || !product->revision || product->type.GetStr().empty() || product->type.GetStr().size() > 4096 ||
                product->status.load() != AssetBase::Status::INITIAL || product->bulkFile != nullptr || product->ownedBulk != nullptr ||
                !product->depAssets.empty() || product->GetAsyncNode() || product->GetWaitHandle().valid() || !positions.emplace(product->uuid, i).second) {
                return {ProductError::InvalidData, "Transient admission requires unique, fresh build assets"};
            }
            const auto handler = assetHandlers.find(product->type);
            if (handler == assetHandlers.end() || product->constructionOwner != handler->second->constructionOwner) {
                return {ProductError::OwnerConflict, "Transient asset was not created by its current registered handler"};
            }
            const auto bulk = product->GetBuildBulk();
            if ((!product->bulk.empty() && product->immutableBulk) || bulk.size() > MAX_BULK || bulk.size() > MAX_TOTAL - retainedBytes ||
                product->dependencies.size() > 4096) {
                return {ProductError::InvalidData, "Transient product bulk or dependency count exceeds its budget"};
            }
            retainedBytes += bulk.size();
        }

        auto &candidate    = batch.candidate;
        auto &dependencies = batch.dependencies;
        auto &users        = batch.users;
        candidate.reserve(products.size());
        dependencies.resize(products.size());
        users.resize(products.size());
        for (size_t i = 0; i < products.size(); ++i) {
            const auto &product  = products[i];
            const auto &handler  = assetHandlers.at(product->type);
            const auto  validate = [&](const AssetPtr &asset, std::vector<AssetProductReference> &references) -> ProductStatus {
                const auto   &sealed = product->immutableBulk;
                ProductStatus validation;
                bool          reused = false;
                if (sealed && sealed->validationOwner == handler->constructionOwner) {
                    std::vector<uint8_t> key;
                    const auto           status = handler->TransientBulkKey(asset, key);
                    if (status && key == sealed->validationKey) {
                        validation = handler->ValidateTransientMetadata(asset, sealed->Bytes().size(), references);
                        reused     = true;
                    } else if (!status && status.error != ProductError::Unsupported) {
                        return status;
                    }
                }
                if (!reused) {
                    if (!product->GetBuildBulk().empty()) {
                        ++measured.fullBulkValidations;
                    }
                    validation = handler->ValidateTransient(asset, product->GetBuildBulk(), references);
                }
                if (!validation) {
                    validation.message = product->uuid.ToString() + ": " + validation.message;
                    return validation;
                }
                if (references.size() > 4096) {
                    return {ProductError::InvalidData, "Transient asset reference count exceeds its budget"};
                }
                return {};
            };
            std::vector<AssetProductReference> references;
            if (const auto status = validate(product, references); !status) {
                return status;
            }

            OMemoryArchive header;
            if (!handler->SaveChecked(header, product) || !header.Size() || header.Size() > MAX_HEADER || header.Size() > MAX_TOTAL - retainedBytes) {
                return {ProductError::InvalidData, "Transient asset failed checked serialization or exceeded its payload budget"};
            }
            retainedBytes += header.Size();
            const auto ready = handler->CreateAsset();
            if (!ready || ready == product || ready.use_count() != 1 || ready->GetStatus() != AssetBase::Status::INITIAL ||
                ready->constructionOwner || ready->bulkFile != nullptr || ready->ownedBulk != nullptr || ready->immutableBulk ||
                !ready->bulk.empty() || !ready->dependencies.empty() || !ready->depAssets.empty() || ready->GetAsyncNode() ||
                ready->GetWaitHandle().valid()) {
                return {ProductError::OwnerConflict, "Transient handler did not create a fresh independent destination"};
            }
            ready->constructionOwner = handler->constructionOwner;
            ready->uuid              = product->uuid;
            ready->type              = product->type;
            IMemoryArchive payload(header.Data(), header.Size());
            if (!handler->Load(payload, ready) || payload.GetStream().tellg() != static_cast<std::streamoff>(header.Size())) {
                return {ProductError::InvalidData, "Transient encoded payload failed complete handler validation"};
            }
            if (ready->GetStatus() != AssetBase::Status::INITIAL || ready->GetAsyncNode() || ready->GetWaitHandle().valid() ||
                ready->uuid != product->uuid || ready->type != product->type || ready->constructionOwner != handler->constructionOwner ||
                ready->immutableBulk || ready->bulkFile != nullptr || ready->ownedBulk != nullptr || !ready->bulk.empty() ||
                !ready->dependencies.empty() || !ready->depAssets.empty()) {
                return {ProductError::InvalidData, "Transient handler load modified task, dependency or readiness state"};
            }
            std::vector<AssetProductReference> decodedReferences;
            if (const auto status = validate(ready, decodedReferences); !status) {
                return status;
            }

            const auto collect = [&](const std::vector<AssetProductReference> &source, std::unordered_map<Uuid, std::string> &result) {
                for (const auto &reference : source) {
                    if (!reference.uuid || reference.uuid == product->uuid || reference.type.empty() || reference.type.size() > 4096 ||
                        reference.type.find('\0') != std::string::npos) {
                        return false;
                    }
                    const auto [entry, inserted] = result.emplace(reference.uuid, reference.type);
                    if (!inserted && entry->second != reference.type) {
                        return false;
                    }
                }
                return true;
            };
            std::unordered_map<Uuid, std::string> before, after;
            if (!collect(references, before) || !collect(decodedReferences, after) || before != after) {
                return {ProductError::InvalidData, "Transient asset references are invalid or changed during serialization"};
            }
            std::unordered_set<Uuid> declared;
            for (const auto &dependency : product->dependencies) {
                const auto actual = after.find(dependency);
                const auto target = positions.find(dependency);
                if (!dependency || dependency == product->uuid || !declared.insert(dependency).second || actual == after.end() ||
                    target == positions.end() || products[target->second]->type.GetStr() != actual->second) {
                    return {ProductError::InvalidData, "Transient dependency is missing, duplicated, mistyped or not used by its asset"};
                }
                dependencies[i].push_back(target->second);
                users[target->second].push_back(i);
            }
            if (declared.size() != after.size()) {
                return {ProductError::InvalidData, "Transient asset has undeclared product references"};
            }
            ready->revision     = product->revision;
            ready->dependencies = product->dependencies;
            if (product->immutableBulk) {
                ready->immutableBulk = product->immutableBulk;
            } else if (!product->bulk.empty()) {
                auto sealed   = std::shared_ptr<ImmutableAssetBulk>(new ImmutableAssetBulk());
                sealed->bytes = product->bulk;
                measured.copiedBulkBytes += product->bulk.size();
                ready->immutableBulk = std::move(sealed);
            }
            candidate.push_back(ready);
        }

        return {};
    }

    ProductStatus AssetManager::TopologicalTransientAdmission(TransientAdmissionBatch &batch)
    {
        std::vector<size_t> remaining(batch.candidate.size());
        auto               &ordered = batch.ordered;
        ordered.reserve(batch.candidate.size());
        for (size_t i = 0; i < batch.candidate.size(); ++i) {
            remaining[i] = batch.dependencies[i].size();
            if (!remaining[i]) {
                ordered.push_back(i);
            }
        }
        for (size_t cursor = 0; cursor < ordered.size(); ++cursor) {
            for (const auto user : batch.users[ordered[cursor]]) {
                if (--remaining[user] == 0) {
                    ordered.push_back(user);
                }
            }
        }
        if (ordered.size() != batch.candidate.size()) {
            return {ProductError::InvalidData, "Transient dependency graph contains a cycle"};
        }
        return {};
    }

    void AssetManager::PublishTransientAdmission(TransientAdmissionBatch &batch, std::vector<AssetPtr> &out, AssetAdmissionStats *stats)
    {
        for (const auto index : batch.ordered) {
            for (const auto dependency : batch.dependencies[index]) {
                batch.candidate[index]->depAssets.push_back(batch.candidate[dependency]);
            }
            batch.candidate[index]->status.store(AssetBase::Status::LOADED);
        }
        out = std::move(batch.candidate);
        if (stats) {
            *stats = batch.measured;
        }
    }

    ProductStatus AssetManager::SealTransientBulk(const AssetPtr &product, std::shared_ptr<const ImmutableAssetBulk> &out) const
    {
        std::shared_lock<std::shared_mutex> hLock(handlerMutex);
        if (!product || !product->uuid || product->GetStatus() != AssetBase::Status::INITIAL || product->bulkFile != nullptr ||
            product->ownedBulk != nullptr || product->immutableBulk || product->GetAsyncNode() || product->GetWaitHandle().valid() ||
            !product->depAssets.empty() || product->bulk.empty() || product->bulk.size() > 512ULL * 1024 * 1024) {
            return {ProductError::InvalidData, "Bulk sealing requires an exclusively owned fresh build payload within budget"};
        }
        const auto handler = assetHandlers.find(product->type);
        if (handler == assetHandlers.end() || product->constructionOwner != handler->second->constructionOwner) {
            return {ProductError::OwnerConflict, "Bulk sealing requires the current registered construction owner"};
        }
        auto                               candidate = std::shared_ptr<ImmutableAssetBulk>(new ImmutableAssetBulk());
        candidate->bytes                             = product->bulk;
        std::vector<AssetProductReference> references;
        if (const auto status = handler->second->ValidateTransient(product, candidate->Bytes(), references); !status) {
            return status;
        }
        std::vector<uint8_t> key;
        const auto           status = handler->second->TransientBulkKey(product, key);
        if (!status && status.error != ProductError::Unsupported) {
            return status;
        }
        if (status) {
            if (key.empty() || key.size() > 1024 * 1024) {
                return {ProductError::InvalidData, "Bulk validation key exceeds its exact metadata budget"};
            }
            std::vector<AssetProductReference> metadataReferences;
            if (const auto checked = handler->second->ValidateTransientMetadata(product, candidate->Bytes().size(), metadataReferences); !checked) {
                return checked;
            }
            if (references.size() != metadataReferences.size() ||
                !std::equal(references.begin(), references.end(), metadataReferences.begin(),
                            [](const auto &a, const auto &b) { return a.uuid == b.uuid && a.type == b.type; })) {
                return {ProductError::InvalidData, "Metadata and complete bulk validation report different references"};
            }
            candidate->validationKey   = std::move(key);
            candidate->validationOwner = handler->second->constructionOwner;
        }
        out = std::move(candidate);
        return {};
    }

    ProductStatus AssetManager::CloneBuildAsset(const AssetPtr &product, const Uuid &id, AssetPtr &out) const
    {
        std::shared_lock<std::shared_mutex> hLock(handlerMutex);
        if (!product || !id || !product->revision || product->GetStatus() != AssetBase::Status::LOADED || !product->bulk.empty() ||
            ((product->bulkFile != nullptr || product->ownedBulk != nullptr) && !product->immutableBulk)) {
            return {ProductError::InvalidData, "Transient clone requires a ready product with an immutable in-memory bulk"};
        }
        const auto handler = assetHandlers.find(product->type);
        if (handler == assetHandlers.end() || product->constructionOwner != handler->second->constructionOwner) {
            return {ProductError::OwnerConflict, "Transient clone requires the current registered construction owner"};
        }
        OMemoryArchive header;
        if (!handler->second->SaveChecked(header, product) || !header.Size() || header.Size() > 256ULL * 1024 * 1024) {
            return {ProductError::InvalidData, "Transient clone metadata cannot be encoded within budget"};
        }
        const auto candidate = handler->second->CreateAsset();
        if (!candidate || candidate == product || candidate.use_count() != 1 || candidate->GetStatus() != AssetBase::Status::INITIAL ||
            candidate->immutableBulk || candidate->bulkFile != nullptr || candidate->ownedBulk != nullptr || !candidate->bulk.empty() ||
            !candidate->dependencies.empty() || !candidate->depAssets.empty() || candidate->GetAsyncNode() || candidate->GetWaitHandle().valid()) {
            return {ProductError::OwnerConflict, "Transient clone handler returned a non-fresh destination"};
        }
        candidate->constructionOwner = handler->second->constructionOwner;
        candidate->SetUuid(id);
        candidate->SetType(product->type);
        IMemoryArchive payload(header.Data(), header.Size());
        if (!handler->second->Load(payload, candidate) || payload.GetStream().tellg() != static_cast<std::streamoff>(header.Size()) ||
            candidate->GetStatus() != AssetBase::Status::INITIAL || candidate->GetAsyncNode() || candidate->GetWaitHandle().valid() ||
            candidate->uuid != id || candidate->type != product->type || candidate->constructionOwner != handler->second->constructionOwner ||
            candidate->immutableBulk || candidate->bulkFile != nullptr || candidate->ownedBulk != nullptr || !candidate->bulk.empty() ||
            !candidate->dependencies.empty() || !candidate->depAssets.empty()) {
            return {ProductError::InvalidData, "Transient clone failed complete metadata decoding"};
        }
        candidate->dependencies  = product->dependencies;
        candidate->immutableBulk = product->immutableBulk;
        if (id == product->uuid) {
            candidate->revision = product->revision;
        }
        out = candidate;
        return {};
    }

    bool AssetManager::HasCycleLocked(const Uuid &from, std::span<const Uuid> deps) const
    {
        std::unordered_set<Uuid> visited;
        std::queue<Uuid>         pending;
        for (const auto &dep : deps) {
            if (dep == from) {
                return true;
            }
            if (visited.insert(dep).second) {
                pending.push(dep);
            }
        }
        while (!pending.empty()) {
            const Uuid current = pending.front();
            pending.pop();
            const auto found = inFlightDepEdges.find(current);
            if (found == inFlightDepEdges.end()) {
                continue;
            }
            for (const auto &next : found->second) {
                if (next == from) {
                    return true;
                }
                if (visited.insert(next).second) {
                    pending.push(next);
                }
            }
        }
        return false;
    }

    void AssetManager::RegisterLoadedDepsLocked(const Uuid &id, std::span<const Uuid> deps)
    {
        for (const auto &dep : deps) {
            reverseDeps[dep].insert(id);
        }
    }

    void AssetManager::ClearInFlightDeps(const Uuid &id)
    {
        std::lock_guard<std::mutex> lock(slotMutex);
        inFlightDepEdges.erase(id);
    }

    void AssetManager::SweepExpiredAssetsLocked()
    {
        if (assets.size() < 256) {
            return;
        }
        std::erase_if(assets, [](const auto &entry) { return entry.second.expired(); });
    }

    std::shared_ptr<AssetManager::InFlightLoad> AssetManager::AcquireLoadSlot(const Uuid &uuid)
    {
        std::lock_guard<std::mutex> lock(slotMutex);
        auto                       &weak = inflightSlots[uuid];
        auto                        slot = weak.lock();
        if (!slot) {
            slot = std::make_shared<InFlightLoad>();
            weak = slot;
        }
        return slot;
    }

    void AssetManager::ReleaseLoadSlot(const Uuid &uuid, const std::shared_ptr<InFlightLoad> &slot)
    {
        std::lock_guard<std::mutex> lock(slotMutex);
        const auto                  found = inflightSlots.find(uuid);
        if (found != inflightSlots.end()) {
            if (const auto locked = found->second.lock(); !locked || locked == slot) {
                if (slot.use_count() <= 2) {
                    inflightSlots.erase(found);
                }
            }
        }
    }

    std::shared_ptr<AssetLoadRequest> AssetManager::LoadAssetAsync(const Uuid &uuid, AssetLoadPolicy policy)
    {
        auto request = std::make_shared<AssetLoadRequest>();
        // Runs on ioPool so calling thread performs zero disk I/O and multiple async loads run in parallel.
        AssetExecutor::Get()->SubmitIoTask([this, request, uuid, policy]() {
            request->asset = LoadAsset(uuid, policy);
            request->resolved.store(true, std::memory_order_release);
        });
        return request;
    }

    AssetPtr AssetManager::LoadAsset(const Uuid &uuid, AssetLoadPolicy policy) // NOLINT
    {
        if (!uuid) {
            return {};
        }

        if (policy == AssetLoadPolicy::AllowCook && sourceCatalog) {
            GeneratedAssetRecord generated;
            if (sourceCatalog->GetGenerated(uuid, generated) && !generated.active) {
                return {};
            }
        }

        // Fast path: cache hit without touching disk or per-UUID slot mutex.
        if (auto cached = FindAsset(uuid); cached && (cached->IsLoaded() || cached->GetStatus() == AssetBase::Status::LOADING)) {
            return cached;
        }

        // Coalesce concurrent header reads for the same UUID only; different UUIDs run I/O in parallel.
        auto              slot = AcquireLoadSlot(uuid);
        AssetPtr          asset;
        IStreamArchivePtr payload;
        TaskNodePtr       barrierNode;
        std::vector<Uuid> depIds;
        bool              triggerOnDemandCook = false;

        {
            struct SlotReleaseGuard {
                AssetManager              *manager;
                const Uuid                &uuid;
                std::shared_ptr<InFlightLoad> &slot;
                ~SlotReleaseGuard()
                {
                    if (slot) {
                        manager->ReleaseLoadSlot(uuid, slot);
                    }
                }
            } slotRelease{this, uuid, slot};

            std::unique_lock<std::mutex> slotLock(slot->mutex);

            if (auto cached = FindAsset(uuid); cached && (cached->IsLoaded() || cached->GetStatus() == AssetBase::Status::LOADING)) {
                return cached;
            }

            const auto file = OpenFile(uuid);
            if (!file) {
                if (policy == AssetLoadPolicy::AllowCook) {
                    triggerOnDemandCook = true;
                } else {
                    return {};
                }
            }

            if (!triggerOnDemandCook) {
                // Read ONLY 64B prefix + header section via positional ReadRange (zero bulk scan/copy).
                AssetProductInspection header;
                if (!ProductCodec::ReadPrefixAndHeader(file, uuid, header)) {
                    return {};
                }

                asset = CreateBuildAsset(uuid, Name(header.type.c_str()));
                if (!asset) {
                    return {};
                }
                asset->dependencies = header.dependencies;
                asset->revision     = GetProductChangeSerial() + 1;
                asset->BindProductBulk(file, header.bulkOffset, header.bulkSize);

                payload = std::move(header.payload);
                depIds  = asset->dependencies;

                auto barrier = AssetExecutor::Get()->CreateLoadBarrier();
                barrierNode  = barrier.first;
                asset->status.store(AssetBase::Status::LOADING);
                asset->SetAsyncTask(barrier.first, barrier.second);

                bool hasCycle = false;
                {
                    std::lock_guard<std::mutex> tableLock(slotMutex);
                    hasCycle = HasCycleLocked(uuid, depIds);
                    if (!hasCycle) {
                        inFlightDepEdges[uuid] = depIds;
                        RegisterLoadedDepsLocked(uuid, depIds);
                        assets[uuid] = asset;
                        SweepExpiredAssetsLocked();
                    }
                }
                if (hasCycle) {
                    LOG_E(TAG, "Cyclic asset dependency detected while loading %s", uuid.ToString().c_str());
                    CompleteLoad(asset, false);
                    AssetExecutor::Get()->CompleteLoadBarrier(barrierNode);
                    return asset;
                }
            }
        }
        // Per-UUID slot mutex & table entry are now released before on-demand cook or recursive dependency loads.
        if (triggerOnDemandCook) {
            return LoadAssetOnDemand(uuid);
        }

        std::vector<AssetPtr>    holder;
        std::vector<TaskNodePtr> asyncTasks;
        holder.reserve(depIds.size());
        asyncTasks.reserve(depIds.size());

        for (const auto &dep : depIds) {
            auto depAsset = LoadAsset(dep, policy);
            if (!depAsset || depAsset->GetStatus() == AssetBase::Status::FAILED) {
                ClearInFlightDeps(uuid);
                CompleteLoad(asset, false);
                AssetExecutor::Get()->CompleteLoadBarrier(barrierNode);
                return asset;
            }
            holder.emplace_back(depAsset);
            if (auto node = depAsset->GetAsyncNode(); node) {
                asyncTasks.emplace_back(std::move(node));
            }
        }

        AssetExecutor::Get()->DependentAsync(
            [this, weakAsset = std::weak_ptr<AssetBase>(asset), payload = std::move(payload), deps = std::move(holder), barrierNode, uuid]() mutable {
                const auto target = weakAsset.lock();
                if (!target) {
                    ClearInFlightDeps(uuid);
                    AssetExecutor::Get()->CompleteLoadBarrier(barrierNode);
                    return;
                }
                target->depAssets.swap(deps);
                bool success = true;
                for (const auto &dep : target->depAssets) {
                    success &= dep->IsLoaded();
                }
                if (!success) {
                    ClearInFlightDeps(uuid);
                    CompleteLoad(target, false);
                    AssetExecutor::Get()->CompleteLoadBarrier(barrierNode);
                    return;
                }
                SKY_PROFILE_NAME("LoadAsset")
                LoadInto(target, payload);
                ClearInFlightDeps(uuid);
                AssetExecutor::Get()->CompleteLoadBarrier(barrierNode);
            },
            asyncTasks);

        return asset;
    }

    AssetPtr AssetManager::LoadAssetOnDemand(const Uuid &uuid)
    {
        if (sourceCatalog == nullptr || !sourceCatalog->Exists(uuid)) {
            LOG_E(TAG, "Asset file missing %s", uuid.ToString().c_str());
            return {};
        }

        std::string type;
        if (!sourceCatalog->GetType(uuid, type)) {
            LOG_E(TAG, "No handler type for asset %s", uuid.ToString().c_str());
            return {};
        }

        std::string target;
        (void)sourceCatalog->GetTarget(uuid, target);
        Uuid owner;
        if (!sourceCatalog->GetOwner(uuid, owner)) {
            return {};
        }
        bool schedule = false;
        Uuid requestId;

        AssetPtr loading = CreateBuildAsset(uuid, Name(type.c_str()));
        if (!loading) {
            return {};
        }

        {
            std::lock_guard<std::mutex> lock(slotMutex);

            auto existingIter = assets.find(uuid);
            if (existingIter != assets.end()) {
                if (auto existing = existingIter->second.lock();
                    existing && (existing->GetStatus() == AssetBase::Status::LOADED || pendingJobs.contains(uuid))) {
                    return existing;
                }
            }

            loading->status.store(AssetBase::Status::LOADING);
            auto completion = AssetExecutor::Get()->CreateLoadBarrier();
            loading->SetAsyncTask(completion.first, completion.second);
            assets[uuid] = loading;

            const auto [pending, inserted] = pendingOwners.try_emplace(owner.ToString() + "#" + target, Uuid::Create());
            requestId                      = pending->second;
            schedule                       = inserted;
            pendingJobs[uuid]              = PendingCook{{target}, {}, completion.first, owner, loading, requestId};
        }

        if (!schedule) {
            return loading;
        }
        if (cookRunner != nullptr) {
            std::string sourcePath;
            (void)sourceCatalog->GetSourcePath(owner, sourcePath);
            if (!cookRunner->Request(CookJob{owner, target, sourcePath, requestId})) {
                OnCookFinished({owner, target, AssetBuildRetCode::FAILED, "cook runner rejected request", requestId});
            }
        } else {
            AssetBuilderManager::Get()->BuildRequest(owner, target, [this, requestId](const AssetBuildResult &value) {
                auto result      = value;
                result.requestId = requestId;
                OnCookFinished(result);
            });
        }

        return loading;
    }

    bool AssetManager::LoadInto(const AssetPtr &asset, const IStreamArchivePtr &payload)
    {
        asset->status.store(AssetBase::Status::LOADING);
        bool success = false;
        {
            std::shared_lock<std::shared_mutex> hLock(handlerMutex);
            const auto                          found = assetHandlers.find(asset->type);
            if (found != assetHandlers.end() && found->second) {
                success = found->second->Load(*payload, asset);
            }
        }
        CompleteLoad(asset, success);
        return success;
    }

    void AssetManager::CompleteLoad(const AssetPtr &asset, bool success)
    {
        asset->status.store(success ? AssetBase::Status::LOADED : AssetBase::Status::FAILED);
        const Uuid uuid = asset->uuid;
        ThreadDispatcher::Get()->PostToMain([uuid]() { AsseEvent::BroadCast(uuid, &IAssetEvent::OnAssetLoaded); });
    }

    bool AssetManager::DeserializeProduct(const Uuid &uuid, const AssetPtr &destination, const TaskNodePtr &completion)
    {
        const auto file = OpenFile(uuid);
        if (!file || !destination) {
            return false;
        }

        AssetProductInspection header;
        if (!ProductCodec::ReadPrefixAndHeader(file, uuid, header)) {
            return false;
        }
        if (destination->GetType() != Name(header.type.c_str())) {
            return false;
        }

        destination->revision = GetProductChangeSerial() + 1;
        destination->BindProductBulk(file, header.bulkOffset, header.bulkSize);

        std::vector<Uuid> depIds = header.dependencies;
        {
            std::lock_guard<std::mutex> lock(slotMutex);
            if (HasCycleLocked(uuid, depIds)) {
                LOG_E(TAG, "Cyclic asset dependency detected during on-demand deserialize of %s", uuid.ToString().c_str());
                return false;
            }
            destination->dependencies = depIds;
            inFlightDepEdges[uuid]    = depIds;
            RegisterLoadedDepsLocked(uuid, depIds);
        }

        std::vector<AssetPtr>    deps;
        std::vector<TaskNodePtr> tasks;
        deps.reserve(depIds.size());
        tasks.reserve(depIds.size());

        for (const auto &dep : depIds) {
            const auto depAsset = LoadAsset(dep);
            if (!depAsset || depAsset->GetStatus() == AssetBase::Status::FAILED) {
                ClearInFlightDeps(uuid);
                return false;
            }
            if (auto node = depAsset->GetAsyncNode(); node) {
                tasks.push_back(std::move(node));
            }
            deps.emplace_back(depAsset);
        }

        destination->depAssets.swap(deps);
        AssetExecutor::Get()->DependentAsync(
            [this, weak = std::weak_ptr<AssetBase>(destination), payload = std::move(header.payload), completion, uuid]() mutable {
                const auto value = weak.lock();
                if (!value) {
                    ClearInFlightDeps(uuid);
                    AssetExecutor::Get()->CompleteLoadBarrier(completion);
                    return;
                }
                for (const auto &dependency : value->depAssets) {
                    if (!dependency->IsLoaded()) {
                        ClearInFlightDeps(uuid);
                        CompleteLoad(value, false);
                        AssetExecutor::Get()->CompleteLoadBarrier(completion);
                        return;
                    }
                }
                LoadInto(value, payload);
                ClearInFlightDeps(uuid);
                AssetExecutor::Get()->CompleteLoadBarrier(completion);
            },
            tasks);
        return true;
    }

    FileSystemPtr AssetManager::GetBundleFs(const ProductBundleKey &target) const
    {
        std::shared_lock<std::shared_mutex> bLock(bundleMutex);
        if (bundles.empty()) {
            return {};
        }
        if (target.empty()) {
            return bundles[0]->GetFileSystem();
        }
        for (const auto &bundle : bundles) {
            if (bundle->GetKey() == target) {
                return bundle->GetFileSystem();
            }
        }
        return {};
    }

    bool AssetManager::HasProduct(const Uuid &uuid, const ProductBundleKey &bundle) const
    {
        const auto bundleFs = GetBundleFs(bundle);
        return bundleFs != nullptr && uuid && bundleFs->OpenFile(ProductFilePath(uuid)) != nullptr;
    }

    Uuid AssetManager::FindProductPath(std::string_view canonical, bool &ambiguous)
    {
        ambiguous = false;
        std::vector<FileSystemPtr> bundleFsList;
        {
            std::shared_lock<std::shared_mutex> bLock(bundleMutex);
            bundleFsList.reserve(bundles.size());
            for (const auto &bundle : bundles) {
                bundleFsList.push_back(bundle->GetFileSystem());
            }
        }
        Uuid resolved;
        for (const auto &bundleFs : bundleFsList) {
            const auto snapshot = productIndices.Get(bundleFs);
            const auto id       = snapshot->Find(canonical);
            if (!id) {
                continue;
            }
            if (resolved && resolved != id) {
                ambiguous = true;
                return {};
            }
            resolved = id;
        }
        return resolved;
    }

    Uuid AssetManager::ResolveProductPath(std::string_view path)
    {
        const auto canonical = NormalizeLogicalProductPath(path);
        if (canonical.empty()) {
            return {};
        }
        bool ambiguous = false;
        return FindProductPath(canonical, ambiguous);
    }

    Uuid AssetManager::ResolveAssetPath(std::string_view path, AssetLoadPolicy policy)
    {
        const auto canonical = NormalizeLogicalProductPath(path);
        if (canonical.empty()) {
            return {};
        }
        if (policy == AssetLoadPolicy::AllowCook && sourceCatalog) {
            Uuid resolved;
            if (sourceCatalog->ResolvePath(canonical, resolved)) {
                return resolved;
            }
        }
        bool ambiguous = false;
        return FindProductPath(canonical, ambiguous);
    }

    AssetPtr AssetManager::LoadAssetFromPath(const std::string &path, AssetLoadPolicy policy)
    {
        const auto id = ResolveAssetPath(path, policy);
        return id ? LoadAsset(id, policy) : AssetPtr{};
    }

    FilePtr AssetManager::OpenFile(const Uuid &uuid) const
    {
        if (!uuid) {
            return {};
        }
        std::vector<FileSystemPtr> bundleFsList;
        {
            std::shared_lock<std::shared_mutex> bLock(bundleMutex);
            bundleFsList.reserve(bundles.size());
            for (const auto &bundle : bundles) {
                bundleFsList.push_back(bundle->GetFileSystem());
            }
        }
        const auto relPath = ProductFilePath(uuid);
        for (const auto &bundleFs : bundleFsList) {
            if (auto file = bundleFs->OpenFile(relPath); file) {
                return file;
            }
        }
        return {};
    }

    void AssetManager::BuildDependencyGraph(AssetDependencyGraph &graph) const
    {
        graph.Clear();

        std::lock_guard<std::mutex> lock(slotMutex);
        for (const auto &[id, weak] : assets) {
            if (auto asset = weak.lock()) {
                graph.Add(id, asset->dependencies);
            }
        }
    }

    void AssetManager::RegisterAssetHandler(const std::string_view &type, AssetHandlerBase *handler)
    {
        std::unique_lock<std::shared_mutex> hLock(handlerMutex);
        assetHandlers[Name(std::string(type).c_str())].reset(handler);
    }

} // namespace sky
