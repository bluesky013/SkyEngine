//
// Created by blues on 2024/6/16.
//

#include <framework/asset/AssetManager.h>

#include <algorithm>
#include <core/archive/FileArchive.h>
#include <core/archive/MemoryStreamArchive.h>
#include <core/logger/Logger.h>
#include <core/profile/Profiler.h>
#include <core/thread/ThreadDispatcher.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDependencyProvider.h>
#include <framework/asset/AssetEvent.h>
#include <framework/asset/AssetIndexFile.h>
#include <framework/asset/ICookRunner.h>
#include <framework/asset/ISourceCatalog.h>
#include <framework/platform/PlatformBase.h>
#include <framework/serialization/SerializationContext.h>
#include <limits>

static const char *TAG = "AssetManager";

namespace sky {

    namespace {

        class OwnedBulkArchive final : public IMemoryArchive {
        public:
            explicit OwnedBulkArchive(std::vector<uint8_t> &&bytes) : IMemoryArchive(bytes.data(), bytes.size()), storage(std::move(bytes))
            {
            }

        private:
            // Moving the vector preserves the allocation referenced by IMemoryArchive.
            std::vector<uint8_t> storage;
        };

        std::string NormalizeLogicalProductPath(std::string_view input)
        {
            if (input.empty() || input.find(':') != std::string_view::npos || input.find('\0') != std::string_view::npos)
                return {};
            const auto path = MakeCanonicalPath(std::string(input));
            if (path.front() == '/')
                return {};
            std::vector<std::string_view> segments;
            size_t                        position = 0;
            while (position < path.size()) {
                const auto separator = path.find('/', position);
                const auto end       = separator == std::string::npos ? path.size() : separator;
                const auto segment   = std::string_view(path).substr(position, end - position);
                if (segment == "..") {
                    if (segments.empty())
                        return {};
                    segments.pop_back();
                } else if (!segment.empty() && segment != ".") {
                    segments.push_back(segment);
                }
                position = end + 1;
            }
            std::string normalized;
            for (const auto segment : segments) {
                if (!normalized.empty())
                    normalized += '/';
                normalized += segment;
            }
            return normalized;
        }

        bool RemainingBytes(const IStreamArchivePtr &archive, uint64_t &size)
        {
            if (!archive) {
                return false;
            }
            auto      &stream = archive->GetStream();
            const auto start  = stream.tellg();
            stream.seekg(0, std::ios::end);
            const auto end = stream.tellg();
            stream.seekg(start);
            if (start < 0 || end < start || !stream) {
                return false;
            }
            size = static_cast<uint64_t>(end - start);
            return true;
        }

        bool CodecFromName(const std::string &name, CompressionMethod &out)
        {
            if (name == "lz4") {
                out = CompressionMethod::LZ4;
                return true;
            }
            if (name == "zlib") {
                out = CompressionMethod::ZLIB;
                return true;
            }
            return false;
        }

    } // namespace

    AssetManager::AssetManager()
    {
    }

    void AssetManager::SetWorkFileSystem(const FileSystemPtr &fs)
    {
        workSpace = fs;
    }

    bool AssetManager::ResetRuntimeState()
    {
        std::lock_guard<std::recursive_mutex> loadLock(loadMutex);
        std::lock_guard<std::recursive_mutex> lock(mutex);
        if (!pendingJobs.empty() || !pendingOwners.empty()) {
            return false;
        }
        assets.clear();
        toolBundles.clear();
        bundles.clear();
        productIndices.Clear();
        workSpace.Reset(nullptr);
        sourceCatalog     = nullptr;
        cookRunner        = nullptr;
        compressProducts  = false;
        compressionMethod = CompressionMethod::LZ4;
        productChangeSerial.fetch_add(1, std::memory_order_release);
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
        std::lock_guard<std::recursive_mutex> loadLock(loadMutex);
        std::lock_guard<std::recursive_mutex> lock(mutex);
        std::erase_if(assets, [&](const auto &entry) { return !pendingJobs.contains(entry.first); });
        productChangeSerial.fetch_add(1, std::memory_order_release);

        for (auto &bundle : bundles) {
            const auto &bundleFs = bundle->GetFileSystem();
            productIndices.Invalidate(bundleFs, FilePath{});
            productIndices.Get(bundleFs, FilePath{});
        }
    }

    void AssetManager::OnCookFinished(const AssetBuildResult &result)
    {
        std::lock_guard<std::recursive_mutex> loadLock(loadMutex);
        if (result.retCode == AssetBuildRetCode::SUCCESS)
            RefreshProductIndex();
        std::vector<Uuid> members;
        {
            std::lock_guard<std::recursive_mutex> lock(mutex);
            const auto                            pending = pendingOwners.find(result.uuid.ToString() + "#" + result.target);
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
            std::lock_guard<std::recursive_mutex> lock(mutex);
            const auto                            iter = pendingJobs.find(result.uuid);
            if (iter == pendingJobs.end()) {
                return; // no pending on-demand load (e.g. an explicit editor cook) or duplicate completion
            }
            if (iter->second.requestId != result.requestId || !iter->second.targets.erase(result.target)) {
                return;
            }
            // Resolve once any target produced a product, or when every requested target has finished.
            if (!(produced || iter->second.targets.empty())) {
                return; // more targets for this asset are still cooking
            }
            owner       = iter->second.owner;
            completion  = iter->second.completion;
            placeholder = iter->second.placeholder;
            // Keep the placeholder discoverable until its load task owns completion.
        }

        const bool scheduled = produced && DeserializeProduct(result.uuid, placeholder, completion);
        if (!scheduled) {
            CompleteLoad(placeholder, false);
        } else {
            completion = nullptr;
        }

        // The original barrier remains attached while deserialization finishes.
        {
            std::lock_guard<std::recursive_mutex> lock(mutex);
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
        std::lock_guard<std::recursive_mutex> lock(mutex);
        bundles.emplace_back(bundle);
        productIndices.Get(bundle->GetFileSystem(), FilePath{});
    }

    ProductStatus AssetManager::EnsureAssetProductBundle(const NativeFileSystemPtr &directory, const ProductBundleKey &key)
    {
        if (!directory || key.empty() || directory->GetPath().GetStr().empty() || directory->IsReadOnly())
            return {ProductError::InvalidData, "Tool product bundle requires a key and writable directory"};
        std::lock_guard<std::recursive_mutex> loadLock(loadMutex);
        std::lock_guard<std::recursive_mutex> lock(mutex);
        bool                                  reused = false;
        for (const auto &bundle : bundles) {
            if (bundle->GetKey() != key)
                continue;
            const auto owned = toolBundles.find(key);
            if (reused || owned == toolBundles.end() || owned->second != bundle.get() || bundle->GetFileSystem()->IsReadOnly() ||
                bundle->GetFileSystem()->GetPath() != directory->GetPath())
                return {ProductError::OwnerConflict, "Product bundle key already belongs to a different directory or layout"};
            reused = true;
        }
        if (reused)
            return {};
        bundles.emplace_back(std::make_unique<HashedAssetBundle>(directory, key));
        toolBundles.emplace(key, bundles.back().get());
        productIndices.Get(directory, FilePath{});
        return {};
    }

    AssetPtr AssetManager::FindAsset(const Uuid &uuid) const
    {
        // check asset exists
        std::lock_guard<std::recursive_mutex> lock(mutex);
        auto                                  iter = assets.find(uuid);
        if (iter != assets.end()) {
            if (auto res = iter->second.lock(); res) {
                return res;
            }
        }
        return {};
    }

    AssetPtr AssetManager::FindOrCreateAsset(const Uuid &uuid, const Name &type)
    {
        auto hIter = assetHandlers.find(type);
        if (hIter == assetHandlers.end()) {
            LOG_E(TAG, "Asset handler not registered asset %s", uuid.ToString().c_str());
            return {};
        }

        std::shared_ptr<AssetBase> asset;
        {
            std::lock_guard<std::recursive_mutex> lock(mutex);
            auto                                 &ref = assets[uuid];
            if (auto res = ref.lock(); res) {
                return res->GetType() == type ? res : AssetPtr{};
            }
            ref = asset = hIter->second->CreateAsset();
        }
        asset->SetUuid(uuid);
        asset->SetType(type);
        return asset;
    }

    AssetPtr AssetManager::CreateAssetByHeader(const Uuid &uuid, const IStreamArchivePtr &archive, std::string &codec, const AssetPtr &destination)
    {
        AssetProductInspection header;
        if (!ReadProductHeader(uuid, archive, header, codec)) {
            return {};
        }
        auto asset = destination ? destination : CreateBuildAsset(uuid, Name(header.type.c_str()));
        if (asset && asset->GetType() != Name(header.type.c_str())) {
            return {};
        }
        if (asset) {
            asset->dependencies = std::move(header.dependencies);
            asset->revision     = GetProductChangeSerial() + 1;
            if (!destination) {
                std::lock_guard<std::recursive_mutex> lock(mutex);
                assets[uuid] = asset;
            }
        }
        return asset;
    }

    IStreamArchivePtr AssetManager::PreparePayload(const IStreamArchivePtr &archive, const std::string &codec, uint64_t maxBytes) const
    {
        if (codec.empty()) {
            return archive;
        }

        CompressionMethod method;
        if (!CodecFromName(codec, method)) {
            LOG_E(TAG, "Unknown product codec %s", codec.c_str());
            return {};
        }

        const auto compressor = CompressionManager::Get()->AcquireCompressor(method);
        if (compressor == nullptr) {
            LOG_E(TAG, "No compressor registered for codec %s", codec.c_str());
            return {};
        }

        uint32_t uncompressedSize = 0, compressedSize = 0;
        uint64_t remaining = 0;
        if (!archive->Load(uncompressedSize) || !archive->Load(compressedSize) || !RemainingBytes(archive, remaining) ||
            compressedSize != remaining || compressedSize > maxBytes || uncompressedSize == 0 || uncompressedSize > maxBytes) {
            return {};
        }
        std::vector<uint8_t> compressed(compressedSize);
        if (!archive->LoadRaw(reinterpret_cast<char *>(compressed.data()), compressedSize)) {
            return {};
        }
        BinaryDataPtr decompressed = new BinaryData(uncompressedSize);
        const auto    res          = compressor->DeCompress({compressed.data(), compressed.size()}, {decompressed->Data(), decompressed->Size()}, 0);
        if (!res.first || res.second != uncompressedSize) {
            LOG_E(TAG, "Product decompression failed or returned the wrong size");
            return {};
        }

        return new IMemoryArchive(decompressed);
    }

    IStreamArchivePtr AssetManager::ReadProductPayload(
        const IStreamArchivePtr &stream, const std::string &codec, const AssetPtr &asset, uint64_t *declaredBulkSize, uint64_t maxBytes) const
    {
        uint32_t headerSize = 0;
        uint64_t remaining  = 0;
        if (!stream->Load(headerSize) || headerSize > maxBytes || !RemainingBytes(stream, remaining) || remaining < sizeof(uint64_t) ||
            headerSize > remaining - sizeof(uint64_t)) {
            return {};
        }
        BinaryDataPtr headerData = new BinaryData(headerSize);
        if (!stream->LoadRaw(reinterpret_cast<char *>(headerData->Data()), headerSize)) {
            return {};
        }
        const auto payload  = PreparePayload(new IMemoryArchive(headerData), codec, maxBytes);
        uint64_t   bulkSize = 0;
        if (!payload || !stream->Load(bulkSize) || bulkSize != remaining - headerSize - sizeof(uint64_t)) {
            return {};
        }
        if (asset) {
            IStreamArchivePtr bulk;
            if (bulkSize) {
                if (bulkSize > std::numeric_limits<size_t>::max() || bulkSize > uint64_t(std::numeric_limits<std::streamsize>::max())) {
                    return {};
                }
                std::vector<uint8_t> bytes(static_cast<size_t>(bulkSize));
                if (!stream->LoadRaw(reinterpret_cast<char *>(bytes.data()), bytes.size())) {
                    return {};
                }
                bulk = new OwnedBulkArchive(std::move(bytes));
            }
            asset->bulkStart     = 0;
            asset->productStream = std::move(bulk);
        }
        if (declaredBulkSize)
            *declaredBulkSize = bulkSize;
        return payload;
    }

    ProductStatus AssetManager::InspectProduct(const Uuid &uuid, const ProductBundleKey &bundle, AssetProductInspection &out) const
    {
        const auto *source = GetBundle(bundle);
        if (!uuid || !source)
            return {ProductError::NotFound, "product bundle unavailable"};
        const auto file = source->OpenFile(uuid);
        if (!file)
            return {ProductError::NotFound, "product file unavailable"};
        const auto             stream = file->ReadAsArchive();
        AssetProductInspection inspected;
        std::string            codec;
        if (const auto status = ReadProductHeader(uuid, stream, inspected, codec); !status)
            return status;
        inspected.payload = ReadProductPayload(stream, codec, {}, &inspected.bulkSize);
        if (!inspected.payload)
            return {ProductError::InvalidData, "invalid product payload"};
        out = std::move(inspected);
        return {};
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
        if (const auto status = ValidateTransientBatch(products, batch); !status)
            return status;
        if (const auto status = TopologicalTransientAdmission(batch); !status)
            return status;
        PublishTransientAdmission(batch, out, stats);
        return {};
    }

    ProductStatus AssetManager::ValidateTransientBatch(std::span<const AssetPtr> products, TransientAdmissionBatch &batch) const
    {
        auto              &measured   = batch.measured;
        constexpr uint64_t MAX_HEADER = 256ULL * 1024 * 1024;
        constexpr uint64_t MAX_BULK   = 512ULL * 1024 * 1024;
        constexpr uint64_t MAX_TOTAL  = 1024ULL * 1024 * 1024;
        if (products.empty() || products.size() > 4096)
            return {ProductError::InvalidData, "Transient admission requires between 1 and 4096 products"};

        std::unordered_map<Uuid, size_t> positions;
        uint64_t                         retainedBytes = 0;
        for (size_t i = 0; i < products.size(); ++i) {
            const auto &product = products[i];
            if (!product || !product->uuid || !product->revision || product->type.GetStr().empty() || product->type.GetStr().size() > 4096 ||
                product->status.load() != AssetBase::Status::INITIAL || product->productStream || !product->depAssets.empty() ||
                product->GetAsyncNode() || product->GetWaitHandle().valid() || !positions.emplace(product->uuid, i).second)
                return {ProductError::InvalidData, "Transient admission requires unique, fresh build assets"};
            const auto handler = assetHandlers.find(product->type);
            if (handler == assetHandlers.end() || product->constructionOwner != handler->second->constructionOwner)
                return {ProductError::OwnerConflict, "Transient asset was not created by its current registered handler"};
            const auto bulk = product->GetBuildBulk();
            if ((!product->bulk.empty() && product->immutableBulk) || bulk.size() > MAX_BULK || bulk.size() > MAX_TOTAL - retainedBytes ||
                product->dependencies.size() > 4096)
                return {ProductError::InvalidData, "Transient product bulk or dependency count exceeds its budget"};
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
                    if (!product->GetBuildBulk().empty())
                        ++measured.fullBulkValidations;
                    validation = handler->ValidateTransient(asset, product->GetBuildBulk(), references);
                }
                if (!validation) {
                    validation.message = product->uuid.ToString() + ": " + validation.message;
                    return validation;
                }
                if (references.size() > 4096)
                    return {ProductError::InvalidData, "Transient asset reference count exceeds its budget"};
                return {};
            };
            std::vector<AssetProductReference> references;
            if (const auto status = validate(product, references); !status)
                return status;

            OMemoryArchive header;
            if (!handler->SaveChecked(header, product) || !header.Size() || header.Size() > MAX_HEADER || header.Size() > MAX_TOTAL - retainedBytes)
                return {ProductError::InvalidData, "Transient asset failed checked serialization or exceeded its payload budget"};
            retainedBytes += header.Size();
            const auto ready = handler->CreateAsset();
            if (!ready || ready == product || ready.use_count() != 1 || ready->GetStatus() != AssetBase::Status::INITIAL ||
                ready->constructionOwner || ready->productStream || ready->immutableBulk || !ready->bulk.empty() || !ready->dependencies.empty() ||
                !ready->depAssets.empty() || ready->GetAsyncNode() || ready->GetWaitHandle().valid())
                return {ProductError::OwnerConflict, "Transient handler did not create a fresh independent destination"};
            ready->constructionOwner = handler->constructionOwner;
            ready->uuid              = product->uuid;
            ready->type              = product->type;
            IMemoryArchive payload(header.Data(), header.Size());
            if (!handler->Load(payload, ready) || payload.GetStream().tellg() != static_cast<std::streamoff>(header.Size()))
                return {ProductError::InvalidData, "Transient encoded payload failed complete handler validation"};
            if (ready->GetStatus() != AssetBase::Status::INITIAL || ready->GetAsyncNode() || ready->GetWaitHandle().valid() ||
                ready->uuid != product->uuid || ready->type != product->type || ready->constructionOwner != handler->constructionOwner ||
                ready->immutableBulk || ready->productStream || !ready->bulk.empty() || !ready->dependencies.empty() || !ready->depAssets.empty())
                return {ProductError::InvalidData, "Transient handler load modified task, dependency or readiness state"};
            std::vector<AssetProductReference> decodedReferences;
            if (const auto status = validate(ready, decodedReferences); !status)
                return status;

            const auto collect = [&](const std::vector<AssetProductReference> &source, std::unordered_map<Uuid, std::string> &result) {
                for (const auto &reference : source) {
                    if (!reference.uuid || reference.uuid == product->uuid || reference.type.empty() || reference.type.size() > 4096 ||
                        reference.type.find('\0') != std::string::npos)
                        return false;
                    const auto [entry, inserted] = result.emplace(reference.uuid, reference.type);
                    if (!inserted && entry->second != reference.type)
                        return false;
                }
                return true;
            };
            std::unordered_map<Uuid, std::string> before, after;
            if (!collect(references, before) || !collect(decodedReferences, after) || before != after)
                return {ProductError::InvalidData, "Transient asset references are invalid or changed during serialization"};
            std::unordered_set<Uuid> declared;
            for (const auto &dependency : product->dependencies) {
                const auto actual = after.find(dependency);
                const auto target = positions.find(dependency);
                if (!dependency || dependency == product->uuid || !declared.insert(dependency).second || actual == after.end() ||
                    target == positions.end() || products[target->second]->type.GetStr() != actual->second)
                    return {ProductError::InvalidData, "Transient dependency is missing, duplicated, mistyped or not used by its asset"};
                dependencies[i].push_back(target->second);
                users[target->second].push_back(i);
            }
            if (declared.size() != after.size())
                return {ProductError::InvalidData, "Transient asset has undeclared product references"};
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
            if (!remaining[i])
                ordered.push_back(i);
        }
        for (size_t cursor = 0; cursor < ordered.size(); ++cursor)
            for (const auto user : batch.users[ordered[cursor]])
                if (--remaining[user] == 0)
                    ordered.push_back(user);
        if (ordered.size() != batch.candidate.size())
            return {ProductError::InvalidData, "Transient dependency graph contains a cycle"};

        return {};
    }

    void AssetManager::PublishTransientAdmission(TransientAdmissionBatch &batch, std::vector<AssetPtr> &out, AssetAdmissionStats *stats)
    {
        // No candidates are observable until the entire validated graph owns its dependencies.
        for (const auto index : batch.ordered) {
            for (const auto dependency : batch.dependencies[index])
                batch.candidate[index]->depAssets.push_back(batch.candidate[dependency]);
            batch.candidate[index]->status.store(AssetBase::Status::LOADED);
        }
        out = std::move(batch.candidate);
        if (stats)
            *stats = batch.measured;
    }

    ProductStatus AssetManager::SealTransientBulk(const AssetPtr &product, std::shared_ptr<const ImmutableAssetBulk> &out) const
    {
        if (!product || !product->uuid || product->GetStatus() != AssetBase::Status::INITIAL || product->productStream || product->immutableBulk ||
            product->GetAsyncNode() || product->GetWaitHandle().valid() || !product->depAssets.empty() || product->bulk.empty() ||
            product->bulk.size() > 512ULL * 1024 * 1024)
            return {ProductError::InvalidData, "Bulk sealing requires an exclusively owned fresh build payload within budget"};
        const auto handler = assetHandlers.find(product->type);
        if (handler == assetHandlers.end() || product->constructionOwner != handler->second->constructionOwner)
            return {ProductError::OwnerConflict, "Bulk sealing requires the current registered construction owner"};
        auto candidate   = std::shared_ptr<ImmutableAssetBulk>(new ImmutableAssetBulk());
        candidate->bytes = product->bulk;
        std::vector<AssetProductReference> references;
        if (const auto status = handler->second->ValidateTransient(product, candidate->Bytes(), references); !status)
            return status;
        std::vector<uint8_t> key;
        const auto           status = handler->second->TransientBulkKey(product, key);
        if (!status && status.error != ProductError::Unsupported)
            return status;
        if (status) {
            if (key.empty() || key.size() > 1024 * 1024)
                return {ProductError::InvalidData, "Bulk validation key exceeds its exact metadata budget"};
            std::vector<AssetProductReference> metadataReferences;
            if (const auto checked = handler->second->ValidateTransientMetadata(product, candidate->Bytes().size(), metadataReferences); !checked)
                return checked;
            if (references.size() != metadataReferences.size() ||
                !std::equal(references.begin(), references.end(), metadataReferences.begin(),
                            [](const auto &a, const auto &b) { return a.uuid == b.uuid && a.type == b.type; }))
                return {ProductError::InvalidData, "Metadata and complete bulk validation report different references"};
            candidate->validationKey   = std::move(key);
            candidate->validationOwner = handler->second->constructionOwner;
        }
        out = std::move(candidate);
        return {};
    }

    ProductStatus AssetManager::CloneBuildAsset(const AssetPtr &product, const Uuid &id, AssetPtr &out) const
    {
        if (!product || !id || !product->revision || product->GetStatus() != AssetBase::Status::LOADED || !product->bulk.empty() ||
            (product->productStream && !product->immutableBulk))
            return {ProductError::InvalidData, "Transient clone requires a ready product with an immutable in-memory bulk"};
        const auto handler = assetHandlers.find(product->type);
        if (handler == assetHandlers.end() || product->constructionOwner != handler->second->constructionOwner)
            return {ProductError::OwnerConflict, "Transient clone requires the current registered construction owner"};
        OMemoryArchive header;
        if (!handler->second->SaveChecked(header, product) || !header.Size() || header.Size() > 256ULL * 1024 * 1024)
            return {ProductError::InvalidData, "Transient clone metadata cannot be encoded within budget"};
        const auto candidate = CreateBuildAsset(id, product->type);
        if (!candidate || candidate == product || candidate.use_count() != 1 || candidate->GetStatus() != AssetBase::Status::INITIAL ||
            candidate->immutableBulk || candidate->productStream || !candidate->bulk.empty() || !candidate->dependencies.empty() ||
            !candidate->depAssets.empty() || candidate->GetAsyncNode() || candidate->GetWaitHandle().valid())
            return {ProductError::OwnerConflict, "Transient clone handler returned a non-fresh destination"};
        IMemoryArchive payload(header.Data(), header.Size());
        if (!handler->second->Load(payload, candidate) || payload.GetStream().tellg() != static_cast<std::streamoff>(header.Size()) ||
            candidate->GetStatus() != AssetBase::Status::INITIAL || candidate->GetAsyncNode() || candidate->GetWaitHandle().valid() ||
            candidate->uuid != id || candidate->type != product->type || candidate->constructionOwner != handler->second->constructionOwner ||
            candidate->immutableBulk || candidate->productStream || !candidate->bulk.empty() || !candidate->dependencies.empty() ||
            !candidate->depAssets.empty())
            return {ProductError::InvalidData, "Transient clone failed complete metadata decoding"};
        candidate->dependencies  = product->dependencies;
        candidate->immutableBulk = product->immutableBulk;
        if (id == product->uuid)
            candidate->revision = product->revision;
        out = candidate;
        return {};
    }

    std::shared_ptr<AssetLoadRequest> AssetManager::LoadAssetAsync(const Uuid &uuid, AssetLoadPolicy policy)
    {
        auto request = std::make_shared<AssetLoadRequest>();
        AssetExecutor::Get()->DependentAsync([this, request, uuid, policy] {
            request->asset = LoadAsset(uuid, policy);
            request->resolved.store(true, std::memory_order_release);
        });
        return request;
    }

    AssetPtr AssetManager::LoadAsset(const Uuid &uuid, AssetLoadPolicy policy) // NOLINT
    {
        std::lock_guard<std::recursive_mutex> loadLock(loadMutex);

        GeneratedAssetRecord generated;
        if (policy == AssetLoadPolicy::AllowCook && sourceCatalog && sourceCatalog->GetGenerated(uuid, generated) && !generated.active) {
            return {};
        }

        auto asset = FindAsset(uuid);

        // Another caller may already be loading this asset; reuse its wait handle
        // instead of reading the product header concurrently.
        if (asset && (asset->IsLoaded() || asset->GetStatus() == AssetBase::Status::LOADING) &&
            (policy == AssetLoadPolicy::AllowCook || OpenFile(uuid))) {
            return asset;
        }

        auto file = OpenFile(uuid);
        if (!file) {
            return policy == AssetLoadPolicy::AllowCook ? LoadAssetOnDemand(uuid) : AssetPtr{};
        }

        IStreamArchivePtr stream = file->ReadAsArchive();

        std::string codec;
        asset = CreateAssetByHeader(uuid, stream, codec);
        if (!asset) {
            return {};
        }

        const auto payload = ReadProductPayload(stream, codec, asset);
        if (!payload) {
            CompleteLoad(asset, false);
            return {};
        }

        asset->status.store(AssetBase::Status::LOADING);
        std::vector<AssetPtr>    holder;
        std::vector<TaskNodePtr> asyncTasks;
        holder.reserve(asset->dependencies.size());

        for (auto &dep : asset->dependencies) {
            auto depAsset = LoadAsset(dep, policy);
            if (!depAsset ||
                (depAsset->GetStatus() == AssetBase::Status::LOADING && !depAsset->GetAsyncNode() && !depAsset->GetWaitHandle().valid())) {
                CompleteLoad(asset, false);
                return asset;
            }

            holder.emplace_back(depAsset);
            asyncTasks.emplace_back(depAsset->GetAsyncNode());
        }

        asset->status.store(AssetBase::Status::LOADING);
        auto async = AssetExecutor::Get()->DependentAsync(
            [this, weakAsset = std::weak_ptr<AssetBase>(asset), payload, deps = std::move(holder)]() mutable {
                const auto asset = weakAsset.lock();
                if (!asset) {
                    return;
                }
                bool success = true;
                for (const auto &dep : deps) {
                    success &= dep->IsLoaded();
                }

                if (!success) {
                    CompleteLoad(asset, false);
                    return;
                }
                SKY_PROFILE_NAME("LoadAsset")
                asset->depAssets.swap(deps);
                LoadInto(asset, payload);
            },
            asyncTasks);
        asset->SetAsyncTask(async.first, async.second.share());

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
        sourceCatalog->GetTarget(uuid, target);
        Uuid owner;
        if (!sourceCatalog->GetOwner(uuid, owner)) {
            return {};
        }
        bool schedule = false;
        Uuid requestId;

        // Establish the coalescing decision AND the wait handle atomically: a concurrent caller for an
        // in-flight load observes pendingJobs[uuid] and reuses the same handle; it never overwrites it.
        // Scheduling happens after the lock is released (both runners only enqueue).
        AssetPtr loading;
        {
            std::lock_guard<std::recursive_mutex> lock(mutex);

            loading = FindAsset(uuid);
            if (!loading || loading->GetStatus() == AssetBase::Status::FAILED) {
                loading      = CreateBuildAsset(uuid, Name(type.c_str()));
                assets[uuid] = loading;
            }
            if (!loading) {
                return {};
            }

            const bool inFlight    = pendingJobs.find(uuid) != pendingJobs.end();
            const bool alreadyDone = loading->GetStatus() == AssetBase::Status::LOADED;
            if (inFlight || alreadyDone) {
                return loading;
            }

            loading->status.store(AssetBase::Status::LOADING);

            // Establish the wait handle before scheduling the cook; set exactly once per load.
            auto completion = AssetExecutor::Get()->CreateLoadBarrier();
            loading->SetAsyncTask(completion.first, completion.second);
            const auto [pending, inserted] = pendingOwners.try_emplace(owner.ToString() + "#" + target, Uuid::Create());
            requestId                      = pending->second;
            schedule                       = inserted;
            pendingJobs[uuid]              = PendingCook{{target}, {}, completion.first, owner, loading, requestId};
        }

        // Both runners register the pending job above and resolve through OnCookFinished, so in-process
        // and out-of-process cooks behave identically (D5/D7).
        if (!schedule) {
            return loading;
        }
        if (cookRunner != nullptr) {
            std::string sourcePath;
            sourceCatalog->GetSourcePath(owner, sourcePath);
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
        const bool success = assetHandlers[asset->type]->Load(*payload, asset);
        CompleteLoad(asset, success);
        return success;
    }

    void AssetManager::CompleteLoad(const AssetPtr &asset, bool success)
    {
        asset->status.store(success ? AssetBase::Status::LOADED : AssetBase::Status::FAILED);
        // May run on the load worker; deliver OnAssetLoaded on the main role.
        const Uuid uuid = asset->uuid;
        ThreadDispatcher::Get()->PostToMain([uuid]() { AsseEvent::BroadCast(uuid, &IAssetEvent::OnAssetLoaded); });
    }

    bool AssetManager::DeserializeProduct(const Uuid &uuid, const AssetPtr &destination, const TaskNodePtr &completion)
    {
        const auto file = OpenFile(uuid);
        if (!file)
            return false;

        IStreamArchivePtr stream = file->ReadAsArchive();

        std::string codec;
        auto        asset = CreateAssetByHeader(uuid, stream, codec, destination);
        if (!asset) {
            return false;
        }

        const auto payload = ReadProductPayload(stream, codec, asset);
        if (!payload) {
            return false;
        }

        std::vector<AssetPtr>    deps;
        std::vector<TaskNodePtr> tasks;
        deps.reserve(asset->dependencies.size());
        for (auto &dep : asset->dependencies) {
            if (dep == uuid) {
                return false;
            }
            const auto depAsset = LoadAsset(dep);
            if (!depAsset) {
                return false;
            }
            tasks.push_back(depAsset->GetAsyncNode());
            deps.emplace_back(depAsset);
        }

        asset->depAssets.swap(deps);
        auto loaded = AssetExecutor::Get()->DependentAsync(
            [this, weak = std::weak_ptr<AssetBase>(asset), payload]() {
                const auto value = weak.lock();
                if (!value) {
                    return;
                }
                for (const auto &dependency : value->depAssets) {
                    if (!dependency->IsLoaded()) {
                        CompleteLoad(value, false);
                        return;
                    }
                }
                LoadInto(value, payload);
            },
            tasks);
        AssetExecutor::Get()->DependentAsync([completion]() { AssetExecutor::Get()->CompleteLoadBarrier(completion); }, {loaded.first});
        return true;
    }

    AssetProductBundle *AssetManager::GetBundle(const ProductBundleKey &target) const
    {
        if (bundles.empty()) {
            return nullptr;
        }

        if (target.empty()) {
            return bundles[0].get();
        }

        for (const auto &bundle : bundles) {
            if (bundle->GetKey() == target) {
                return bundle.get();
            }
        }
        return nullptr;
    }

    bool AssetManager::HasProduct(const Uuid &uuid, const ProductBundleKey &bundle) const
    {
        auto *productBundle = GetBundle(bundle);
        return productBundle != nullptr && productBundle->OpenFile(uuid) != nullptr;
    }

    Uuid AssetManager::FindProductPath(std::string_view canonical, bool &ambiguous)
    {
        ambiguous = false;
        std::lock_guard<std::recursive_mutex> lock(mutex);
        Uuid                                  resolved;
        for (const auto &bundle : bundles) {
            const auto  snapshot = productIndices.Get(bundle->GetFileSystem(), FilePath{});
            const auto *entry    = snapshot->Find(canonical);
            if (!entry)
                continue;
            if (resolved && resolved != entry->id) {
                ambiguous = true;
                return {};
            }
            resolved = entry->id;
        }
        return resolved;
    }

    Uuid AssetManager::ResolveProductPath(std::string_view path)
    {
        const auto canonical = NormalizeLogicalProductPath(path);
        if (canonical.empty())
            return {};
        bool ambiguous = false;
        return FindProductPath(canonical, ambiguous);
    }

    Uuid AssetManager::ResolveAssetPath(std::string_view path, AssetLoadPolicy policy)
    {
        const auto canonical = NormalizeLogicalProductPath(path);
        if (canonical.empty())
            return {};
        if (policy == AssetLoadPolicy::AllowCook && sourceCatalog) {
            Uuid resolved;
            if (sourceCatalog->ResolvePath(canonical, resolved))
                return resolved;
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
        for (const auto &bundle : bundles) {
            if (auto file = bundle->OpenFile(uuid); file) {
                return file;
            }
        }
        return {};
    }

    void AssetManager::BuildDependencyGraph(AssetDependencyGraph &graph) const
    {
        graph.Clear();

        std::lock_guard<std::recursive_mutex> lock(mutex);
        for (const auto &[id, weak] : assets) {
            if (auto asset = weak.lock()) {
                graph.Add(id, asset->dependencies);
            }
        }
    }

    void AssetManager::RegisterAssetHandler(const std::string_view &type, AssetHandlerBase *handler)
    {
        assetHandlers[Name(type.data())].reset(handler);
    }

} // namespace sky
