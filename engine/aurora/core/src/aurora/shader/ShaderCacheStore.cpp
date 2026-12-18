#include <aurora/shader/ShaderCacheStore.h>

#include <core/archive/StreamArchive.h>
#include <core/environment/Singleton.h>
#include <core/file/FileSystem.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <thread>
#include <unordered_map>

#if defined(_WIN32)
    #include <process.h>
#else
    #include <unistd.h>
#endif

namespace sky::aurora {
    // Cross-DLL process state: Aurora.Core.Static is linked into multiple module DLLs.
    class ShaderCacheStoreState final : public sky::Singleton<ShaderCacheStoreState> {
        friend class sky::Singleton<ShaderCacheStoreState>;

    public:
        uint64_t NextWriteSeq() noexcept
        {
            return atomicWriteSeq.fetch_add(1, std::memory_order_relaxed);
        }

        std::shared_ptr<std::mutex> FallbackMutexFor(const sky::IFileSystem *fs)
        {
            std::lock_guard<std::mutex> lock(tableMutex);
            auto                       &slot = table[fs];
            auto                        mtx  = slot.lock();
            if (!mtx) {
                mtx  = std::make_shared<std::mutex>();
                slot = mtx;
            }
            if (table.size() > 64) {
                std::erase_if(table, [](const auto &entry) { return entry.second.expired(); });
            }
            return mtx;
        }

    private:
        ShaderCacheStoreState() = default;

        std::atomic<uint64_t>                                                   atomicWriteSeq{1};
        std::mutex                                                              tableMutex;
        std::unordered_map<const sky::IFileSystem *, std::weak_ptr<std::mutex>> table;
    };

    namespace {
        uint64_t CurrentProcessId()
        {
#if defined(_WIN32)
            return static_cast<uint64_t>(::_getpid());
#else
            return static_cast<uint64_t>(::getpid());
#endif
        }

        std::string Hex64(uint64_t value)
        {
            constexpr char digits[] = "0123456789abcdef";
            std::string    result(16, '0');
            for (int i = 15; i >= 0; --i) {
                result[i] = digits[value & 15];
                value >>= 4;
            }
            return result;
        }

        // Fallback in-process lock for custom/mock IFileSystem implementations that do not implement OS AcquireFileLock.
        class InProcessFileLock final : public sky::IFileLock {
        public:
            explicit InProcessFileLock(std::shared_ptr<std::mutex> mutex) : mMutex(std::move(mutex)), mGuard(*mMutex)
            {
            }

        private:
            std::shared_ptr<std::mutex>   mMutex;
            std::unique_lock<std::mutex>  mGuard;
        };

        std::string IndexPath(const std::string &subDir)
        {
            return subDir.empty() ? "index.bin" : subDir + "/index.bin";
        }

        void CleanupLegacyDirLock(const sky::IFileSystem &fs)
        {
            const auto root = fs.GetPath().GetStr();
            if (root.empty()) {
                return;
            }
            std::error_code ec;
            const auto      legacy = std::filesystem::path(root) / ".shadercache.lock";
            if (std::filesystem::is_directory(legacy, ec) && !ec) {
                std::filesystem::remove(legacy, ec);
            }
        }

        class ScopedCacheLock {
        public:
            explicit ScopedCacheLock(sky::IFileSystem &fs)
            {
                held = AcquireCacheLock(fs, lock);
            }
            bool Held() const
            {
                return held;
            }

        private:
            sky::FileLockPtr lock;
            bool             held = false;
        };

        uint64_t MixString(uint64_t hash, const std::string &value)
        {
            return HashMixBytes(HashMixU64(hash, value.size()), value);
        }
        uint64_t MixVariants(uint64_t hash, const std::vector<ShaderVariantValue> &variants)
        {
            hash = HashMixU64(hash, variants.size());
            for (const auto &variant : variants) {
                hash = MixString(hash, variant.name);
                hash = HashMixU64(hash, variant.value);
                hash = HashMixU64(hash, static_cast<uint32_t>(variant.type));
            }
            return hash;
        }
        bool Fail(std::string *error, const std::string &message)
        {
            if (error != nullptr) {
                *error = message;
            }
            return false;
        }
    } // namespace

    bool AcquireCacheLock(sky::IFileSystem &fs, sky::FileLockPtr &outLock)
    {
        outLock.reset();
        CleanupLegacyDirLock(fs);
        const sky::FilePath lockFile(".shadercache.lock.file");
        for (uint32_t attempt = 0; attempt < 400; ++attempt) {
            const auto status = fs.AcquireFileLock(lockFile, outLock);
            if (status) {
                return outLock != nullptr;
            }
            if (status.error == sky::FileOperationError::Unsupported) {
                outLock = std::make_unique<InProcessFileLock>(ShaderCacheStoreState::Get()->FallbackMutexFor(&fs));
                return true;
            }
            if (status.error != sky::FileOperationError::Busy && status.error != sky::FileOperationError::AlreadyExists &&
                status.error != sky::FileOperationError::IOError) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    std::shared_ptr<const ShaderCacheIndexLookup> ShaderCacheIndexLookup::Build(std::shared_ptr<const ShaderCacheIndex> index)
    {
        auto lookup = std::make_shared<ShaderCacheIndexLookup>();
        if (!index) {
            return lookup;
        }
        lookup->pathToIndex.reserve(index->paths.size());
        for (size_t i = 0; i < index->paths.size(); ++i) {
            lookup->pathToIndex.emplace(index->paths[i].first, i);
        }
        lookup->index = std::move(index);
        return lookup;
    }

    const ShaderCachePathEntry *ShaderCacheIndexLookup::FindPath(const std::string &path) const
    {
        if (!index) {
            return nullptr;
        }
        const auto found = pathToIndex.find(path);
        return found != pathToIndex.end() ? &index->paths[found->second].second : nullptr;
    }

    const char *ShaderTargetDirName(uint32_t target)
    {
        switch (static_cast<ShaderTarget>(target)) {
        case ShaderTarget::SPIRV: return "vulkan";
        case ShaderTarget::MSL: return "metal";
        case ShaderTarget::DXIL: return "d3d12";
        default: return "unknown";
        }
    }

    uint64_t CompileHash(const ShaderCacheKey &key)
    {
        auto hash = HashMixU64(kFnv1aBasis, ShaderCacheIndex::kFormatVersion);
        hash      = HashMixU64(hash, key.sourceHash);
        hash      = HashMixU64(hash, key.variantHash);
        hash      = HashMixU64(hash, key.layoutFp);
        hash      = HashMixU64(hash, key.schemaFp);
        hash      = HashMixU64(hash, key.toolchainFp);
        hash      = HashMixU64(hash, key.entryHash);
        hash      = HashMixU64(hash, key.target);
        hash      = HashMixU64(hash, key.stage);
        hash      = MixString(hash, key.sourcePath);
        hash      = MixString(hash, key.sourceEntry);
        hash      = MixVariants(hash, key.variants);
        hash      = HashMixU64(hash, ShaderEnvironmentFingerprint(key.environment));
        return HashMixU64(hash, ShaderProducerFingerprint(key.producer));
    }
    ShaderPublishedRequest PublishedRequest(const ShaderCacheKey &key)
    {
        return {key.sourceEntry, static_cast<ShaderStageFlagBit>(key.stage), key.variantHash, key.layoutFp, key.schemaFp, key.variants,
                key.environment};
    }
    uint64_t ArtifactKey(const ShaderPublishedRequest &request)
    {
        auto hash = MixString(kFnv1aBasis, request.sourceEntry);
        hash      = HashMixU64(hash, static_cast<uint32_t>(request.stage));
        hash      = HashMixU64(hash, request.variantHash);
        hash      = HashMixU64(hash, request.layoutFp);
        hash      = HashMixU64(hash, request.schemaFp);
        hash      = MixVariants(hash, request.variants);
        return HashMixU64(hash, ShaderEnvironmentFingerprint(request.environment));
    }
    bool ArtifactMatchesKey(const ShaderStageArtifact &artifact, const ShaderCacheKey &key)
    {
        const auto &id = artifact.identity;
        return id.sourcePath == key.sourcePath && id.sourceEntry == key.sourceEntry && id.stage == static_cast<ShaderStageFlagBit>(key.stage) &&
               id.sourceHash == key.sourceHash && id.variantHash == key.variantHash && id.layoutFp == key.layoutFp && id.schemaFp == key.schemaFp &&
               id.variants == key.variants && id.environment == key.environment && id.producer == key.producer &&
               key.target == static_cast<uint32_t>(id.environment.target) && key.entryHash == HashEntryName(id.sourceEntry) &&
               key.toolchainFp == ShaderProducerFingerprint(id.producer);
    }
    bool ValidateCacheRecord(const ShaderCacheArtifact &record, std::string &error)
    {
        ShaderStageArtifact artifact;
        artifact.identity = record.identity;
        auto environment  = record.key.environment;
        if (record.artifactId == 0 || record.compileHash != CompileHash(record.key) || !ArtifactMatchesKey(artifact, record.key) ||
            !NormalizeShaderEnvironment(environment, error) || environment != record.key.environment) {
            if (error.empty()) {
                error = "invalid shader cache record identity";
            }
            return false;
        }
        if (record.key.variantHash != HashShaderVariants(record.key.variants)) {
            error = "shader cache variant fingerprint mismatch";
            return false;
        }
        for (size_t i = 0; i < record.key.variants.size(); ++i) {
            if (record.key.variants[i].name.empty() || (i && record.key.variants[i - 1].name >= record.key.variants[i].name)) {
                error = "shader cache variants are not canonical";
                return false;
            }
        }
        return true;
    }
    ShaderCachePathEntry *FindPathEntry(ShaderCacheIndex &index, const std::string &path)
    {
        for (auto &entry : index.paths) {
            if (entry.first == path) {
                return &entry.second;
            }
        }
        return nullptr;
    }
    const ShaderCachePathEntry *FindPathEntry(const ShaderCacheIndex &index, const std::string &path)
    {
        for (const auto &entry : index.paths) {
            if (entry.first == path) {
                return &entry.second;
            }
        }
        return nullptr;
    }
    const ShaderCacheArtifact *FindArtifact(const ShaderCachePathEntry &entry, const ShaderCacheKey &key)
    {
        const auto hash = CompileHash(key);
        for (const auto &artifact : entry.artifacts) {
            if (artifact.second.compileHash == hash && artifact.second.key == key) {
                return &artifact.second;
            }
        }
        return nullptr;
    }
    const ShaderCacheArtifact *FindPublishedArtifact(const ShaderCachePathEntry &entry, const ShaderPublishedRequest &request)
    {
        const auto hash = ArtifactKey(request);
        for (const auto &artifact : entry.artifacts) {
            if (artifact.first == hash && PublishedRequest(artifact.second.key) == request) {
                return &artifact.second;
            }
        }
        return nullptr;
    }
    bool WriteFileAtomic(sky::IFileSystem &root, const std::string &path, const std::vector<uint8_t> &bytes)
    {
        const uint64_t    seq       = ShaderCacheStoreState::Get()->NextWriteSeq();
        const std::string temporary = path + "." + std::to_string(CurrentProcessId()) + "." + std::to_string(seq) + ".tmp";
        const auto        status    = root.WriteFileExclusive(sky::FilePath(temporary), bytes);
        if (!status) {
            if (status.error != sky::FileOperationError::Unsupported) {
                (void)root.RemoveFile(sky::FilePath(temporary));
                return false;
            }
            const auto file = root.CreateOrOpenFile(sky::FilePath(temporary));
            if (file == nullptr) {
                return false;
            }
            const auto archive = file->WriteAsArchive();
            if (archive == nullptr || !archive->SaveRaw(reinterpret_cast<const char *>(bytes.data()), bytes.size())) {
                (void)root.RemoveFile(sky::FilePath(temporary));
                return false;
            }
        }
        if (!root.Rename(sky::FilePath(temporary), sky::FilePath(path))) {
            (void)root.RemoveFile(sky::FilePath(temporary));
            return false;
        }
        return true;
    }
    bool LoadIndex(sky::IFileSystem &root, const std::string &subDir, ShaderCacheIndex &out)
    {
        const auto           file = root.OpenFile(sky::FilePath(IndexPath(subDir)));
        std::vector<uint8_t> bytes;
        return file != nullptr && file->ReadBin(bytes) && DecodeIndex(bytes, out);
    }
    bool SaveIndex(sky::IFileSystem &root, const std::string &subDir, const ShaderCacheIndex &index)
    {
        const auto       bytes = EncodeIndex(index);
        ShaderCacheIndex validated;
        if (!DecodeIndex(bytes, validated)) {
            return false;
        }
        const ScopedCacheLock lock(root);
        if (!lock.Held()) {
            return false;
        }
        if (!subDir.empty())
            root.MakeDir(sky::FilePath(subDir));
        return WriteFileAtomic(root, IndexPath(subDir), bytes);
    }
    bool UpsertArtifact(ShaderCacheIndex               &index,
                        const std::string              &path,
                        const ShaderVariantSchema      &schema,
                        uint64_t                        schemaFp,
                        const ShaderCacheKey           &key,
                        const ShaderCompileResult      &result,
                        const std::vector<std::string> &deps,
                        std::string                    *error,
                        bool                           *changed)
    {
        if (changed != nullptr) {
            *changed = false;
        }
        std::string validation;
        if (!ValidateShaderArtifact(result, validation) || !ArtifactMatchesKey(result, key) || path != key.sourcePath || schemaFp != key.schemaFp ||
            schemaFp != HashSchema(schema) || !schema.Validate(&validation)) {
            return Fail(error, validation.empty() ? "artifact does not match cache key/schema" : validation);
        }
        auto *entry = FindPathEntry(index, path);
        if (entry == nullptr) {
            index.paths.emplace_back(path, ShaderCachePathEntry{});
            entry = &index.paths.back().second;
            if (changed != nullptr) {
                *changed = true;
            }
        }
        if (entry->schemaFp != schemaFp) {
            entry->artifacts.clear();
            if (changed != nullptr) {
                *changed = true;
            }
        }
        entry->schema   = schema;
        entry->schemaFp = schemaFp;
        ShaderCacheArtifact record{CompileHash(key), result.artifactId, key, result.identity, deps};
        auto selection = result.selection;
        if (selection.empty() && !schema.entries.empty()) {
            ShaderVariant selected;
            for (const auto &value : key.variants)
                selected.entries.push_back({Name(value.name.c_str()), value.value, value.type});
            if (!CanonicalShaderVariants(&selected, schema, key.environment.target, selection, error))
                return false;
        }
        record.selections.push_back(selection);
        const auto          request = PublishedRequest(key);
        for (auto &artifact : entry->artifacts) {
            if (PublishedRequest(artifact.second.key) == request) {
                if (artifact.second.artifactId == record.artifactId) {
                    const bool hasSelection = std::ranges::find(artifact.second.selections, selection) != artifact.second.selections.end();
                    if (hasSelection && artifact.second.key == record.key && artifact.second.identity == record.identity &&
                        artifact.second.sourceDeps == record.sourceDeps) {
                        return true;
                    }
                    record.selections = artifact.second.selections;
                    if (!hasSelection)
                        record.selections.push_back(selection);
                }
                artifact = {ArtifactKey(request), std::move(record)};
                if (changed != nullptr) {
                    *changed = true;
                }
                return true;
            }
        }
        entry->artifacts.emplace_back(ArtifactKey(request), std::move(record));
        if (changed != nullptr) {
            *changed = true;
        }
        return true;
    }
    bool UpsertLocalArtifact(sky::IFileSystem               &local,
                             const std::string              &subDir,
                             const std::string              &path,
                             const ShaderVariantSchema      &schema,
                             uint64_t                        schemaFp,
                             const ShaderCacheKey           &key,
                             const ShaderCompileResult      &result,
                             const std::vector<std::string> &deps,
                             std::string                    *error)
    {
        const ScopedCacheLock lock(local);
        if (!lock.Held()) {
            return Fail(error, "shader index lock unavailable");
        }
        const std::string indexPath = IndexPath(subDir);
        ShaderCacheIndex  index;
        if (local.FileExist(sky::FilePath(indexPath)) && !LoadIndex(local, subDir, index)) {
            return Fail(error, "shader index is corrupt or requires recook");
        }
        bool changed = false;
        if (!UpsertArtifact(index, path, schema, schemaFp, key, result, deps, error, &changed)) {
            return false;
        }
        if (!changed && local.FileExist(sky::FilePath(indexPath))) {
            return true;
        }
        if (!subDir.empty())
            local.MakeDir(sky::FilePath(subDir));
        if (!WriteFileAtomic(local, indexPath, EncodeIndex(index))) {
            return Fail(error, "shader index publication failed");
        }
        return true;
    }
    ShaderBlobStore::ShaderBlobStore(sky::IFileSystem *readRoot, sky::IFileSystem *writeRoot)
        : mReadRoot(readRoot), mWriteRoot(writeRoot)
    {
    }
    std::string ShaderBlobStore::BlobPath(uint64_t artifactId, uint32_t target) const
    {
        return std::string(ShaderTargetDirName(target)) + "/blobs/" + Hex64(artifactId) + ".bin";
    }
    bool ShaderBlobStore::Load(const ShaderCacheKey &key, ShaderCompileResult &out)
    {
        ShaderCacheIndex index;
        if (mReadRoot == nullptr || !LoadIndex(*mReadRoot, ShaderTargetDirName(key.target), index)) {
            mLastError = "shader index absent, corrupt or requires recook";
            return false;
        }
        const auto *entry  = FindPathEntry(index, key.sourcePath);
        const auto *record = entry != nullptr ? FindArtifact(*entry, key) : nullptr;
        if (record == nullptr) {
            mLastError = "compile key not found";
            return false;
        }
        return LoadArtifact(*record, out);
    }
    bool ShaderBlobStore::LoadArtifact(const ShaderCacheArtifact &record, ShaderCompileResult &out)
    {
        mLastError.clear();
        if (mReadRoot == nullptr || !ValidateCacheRecord(record, mLastError)) {
            return false;
        }
        const auto           file = mReadRoot->OpenFile(sky::FilePath(BlobPath(record.artifactId, record.key.target)));
        std::vector<uint8_t> bytes;
        ShaderCacheBlob      blob;
        if (file == nullptr || !file->ReadBin(bytes) || !DecodeBlob(bytes, blob)) {
            mLastError = "shader artifact absent or corrupt";
            return false;
        }
        if (blob.artifactId != record.artifactId || blob.identity != record.identity || !ArtifactMatchesKey(blob, record.key)) {
            mLastError = "shader index/artifact identity mismatch";
            return false;
        }
        ShaderCompileResult result;
        static_cast<ShaderStageArtifact &>(result) = std::move(blob);
        out                                        = std::move(result);
        return true;
    }
    bool ShaderBlobStore::Store(const ShaderCacheKey &key, const ShaderCompileResult &result)
    {
        mLastError.clear();
        if (mWriteRoot == nullptr) {
            mLastError = "no writable shader cache";
            return false;
        }
        if (!ValidateShaderArtifact(result, mLastError) || !ArtifactMatchesKey(result, key)) {
            if (mLastError.empty()) {
                mLastError = "compiled artifact/key identity mismatch";
            }
            return false;
        }
        const auto directory = std::string(ShaderTargetDirName(key.target));
        const auto blobPath  = BlobPath(result.artifactId, key.target);
        mWriteRoot->MakeDir(sky::FilePath(directory + "/blobs"));
        if (!WriteFileAtomic(*mWriteRoot, blobPath, EncodeBlob(result))) {
            mLastError = "shader blob publication failed";
            return false;
        }
        return true;
    }
} // namespace sky::aurora
