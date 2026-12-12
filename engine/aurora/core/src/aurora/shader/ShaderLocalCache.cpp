#include <aurora/shader/ShaderLocalCache.h>

#include "ShaderEnvironmentJson.h"
#include <aurora/shader/ShaderFileSystem.h>
#include <core/logger/Logger.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <unordered_set>

static const char *TAG = "ShaderLocalCache";

namespace sky::aurora {
    namespace {
        std::string Hex64(uint64_t value)
        {
            constexpr char digits[] = "0123456789abcdef";
            std::string    result(16, '0');
            for (int i = 15; i >= 0; --i) {
                result[static_cast<size_t>(i)] = digits[value & 15u];
                value >>= 4;
            }
            return result;
        }

        uint64_t MixString(uint64_t hash, const std::string &value)
        {
            return HashMixBytes(HashMixU64(hash, value.size()), value);
        }
    } // namespace

    uint64_t ComputeLocalMetaKeyHash(const ShaderLocalMetaKey &key)
    {
        auto hash = HashMixU64(kFnv1aBasis, ShaderLocalMetaRecord::kFormatVersion);
        hash      = MixString(hash, key.sourcePath);
        hash      = MixString(hash, key.sourceEntry);
        hash      = HashMixU64(hash, static_cast<uint32_t>(key.stage));
        hash      = HashMixU64(hash, key.sourceHash);
        hash      = HashMixU64(hash, key.schemaFp);
        hash      = HashMixU64(hash, ShaderEnvironmentFingerprint(key.environment));
        return HashMixU64(hash, ShaderProducerFingerprint(key.producer));
    }

    uint64_t ComputeLocalArtifactKeyHash(const ShaderCacheKey &key)
    {
        return HashMixU64(CompileHash(key), ShaderLocalArtifactRecord::kFormatVersion);
    }

    ShaderLocalCache::ShaderLocalCache(FileSystemPtr root, ShaderCacheOptions options) : mRoot(std::move(root)), mOptions(options)
    {
    }

    std::string ShaderLocalCache::BucketName(ShaderPlatform platform, ShaderTarget target)
    {
        const char *platformName = ShaderPlatformJsonName(platform);
        const char *targetName   = ShaderTargetDirName(static_cast<uint32_t>(target));
        return std::string(platformName != nullptr && platformName[0] != '\0' ? platformName : "unknown") + "-" + targetName;
    }

    bool ShaderLocalCache::VerifyDependencies(ShaderFileSystem &sourceFs, const std::vector<ShaderSourceDepHash> &depHashes)
    {
        for (const auto &dep : depHashes) {
            uint64_t actual = 0;
            if (!sourceFs.FileHash(dep.path, actual) || actual != dep.hash) {
                return false;
            }
        }
        return true;
    }

    std::string ShaderLocalCache::MetaPath(const ShaderLocalMetaKey &key) const
    {
        return "v1/" + BucketName(key.environment.platform, key.environment.target) + "/meta/" + Hex64(ComputeLocalMetaKeyHash(key)) + ".bin";
    }

    std::string ShaderLocalCache::ArtifactPath(const ShaderCacheKey &key) const
    {
        return "v1/" + BucketName(key.environment.platform, key.environment.target) + "/artifacts/" + Hex64(ComputeLocalArtifactKeyHash(key)) + ".bin";
    }

    std::string ShaderLocalCache::BlobPath(ShaderPlatform platform, ShaderTarget target, uint64_t artifactId) const
    {
        return "v1/" + BucketName(platform, target) + "/blobs/" + Hex64(artifactId) + ".bin";
    }

    void ShaderLocalCache::TouchIfStale(const std::string &relativePath) const
    {
        if (!mRoot) {
            return;
        }
        const auto rootStr = mRoot->GetPath().GetStr();
        if (rootStr.empty()) {
            return;
        }
        const auto      fullPath = std::filesystem::path(rootStr) / relativePath;
        std::error_code ec;
        const auto      mtime = std::filesystem::last_write_time(fullPath, ec);
        if (ec) {
            return;
        }
        const auto now = std::filesystem::file_time_type::clock::now();
        if (now > mtime && (now - mtime) >= std::chrono::hours(1)) {
            std::filesystem::last_write_time(fullPath, now, ec);
        }
    }

    bool ShaderLocalCache::LoadMeta(const ShaderLocalMetaKey          &key,
                                    ShaderFileSystem                  &sourceFs,
                                    std::vector<ShaderVariantBinding> &outBindings,
                                    std::vector<ShaderSourceDepHash>  &outDepHashes) const
    {
        if (!mRoot) {
            return false;
        }
        const auto path = MetaPath(key);
        const auto file = mRoot->OpenFile(sky::FilePath(path));
        if (!file) {
            return false;
        }
        std::vector<uint8_t>  bytes;
        ShaderLocalMetaRecord record;
        if (!file->ReadBin(bytes) || !DecodeLocalMeta(bytes, record)) {
            LOG_W(TAG, "Corrupt local shader meta entry %s; discarding for rebuild", path.c_str());
            mRecoveries.fetch_add(1, std::memory_order_relaxed);
            (void)mRoot->RemoveFile(sky::FilePath(path));
            return false;
        }
        if (record.key != key) {
            return false;
        }
        if (!VerifyDependencies(sourceFs, record.depHashes)) {
            return false;
        }
        TouchIfStale(path);
        outBindings  = std::move(record.variantBindings);
        outDepHashes = std::move(record.depHashes);
        return true;
    }

    bool ShaderLocalCache::StoreMeta(const ShaderLocalMetaKey                &key,
                                     const std::vector<ShaderVariantBinding> &bindings,
                                     const std::vector<ShaderSourceDepHash>  &depHashes) const
    {
        if (!mRoot || mRoot->IsReadOnly()) {
            return false;
        }
        const auto bucket = "v1/" + BucketName(key.environment.platform, key.environment.target);
        mRoot->MakeDir(sky::FilePath(bucket + "/meta"));
        ShaderLocalMetaRecord record;
        record.key             = key;
        record.depHashes       = depHashes;
        record.variantBindings = bindings;
        if (!WriteFileAtomic(*mRoot, MetaPath(key), EncodeLocalMeta(record))) {
            return false;
        }
        mEntriesWritten.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    bool ShaderLocalCache::LoadArtifact(const ShaderCacheKey             &key,
                                        ShaderFileSystem                 &sourceFs,
                                        ShaderCompileResult              &outResult,
                                        std::vector<ShaderSourceDepHash> *outDepHashes) const
    {
        if (!mRoot) {
            return false;
        }
        const auto artifactPath = ArtifactPath(key);
        const auto file         = mRoot->OpenFile(sky::FilePath(artifactPath));
        if (!file) {
            return false;
        }
        std::vector<uint8_t>      bytes;
        ShaderLocalArtifactRecord record;
        if (!file->ReadBin(bytes) || !DecodeLocalArtifact(bytes, record)) {
            LOG_W(TAG, "Corrupt local shader artifact manifest %s; discarding for rebuild", artifactPath.c_str());
            mRecoveries.fetch_add(1, std::memory_order_relaxed);
            (void)mRoot->RemoveFile(sky::FilePath(artifactPath));
            return false;
        }
        if (record.key != key || record.artifactId == 0) {
            return false;
        }
        if (!VerifyDependencies(sourceFs, record.depHashes)) {
            return false;
        }
        const auto blobPath = BlobPath(key.environment.platform, key.environment.target, record.artifactId);
        const auto blobFile = mRoot->OpenFile(sky::FilePath(blobPath));
        std::vector<uint8_t> blobBytes;
        ShaderCacheBlob      blob;
        if (!blobFile || !blobFile->ReadBin(blobBytes) || !DecodeBlob(blobBytes, blob) || blob.artifactId != record.artifactId ||
            !ArtifactMatchesKey(blob, key)) {
            LOG_W(TAG, "Missing or corrupt local shader blob %s; evicting entry for rebuild", blobPath.c_str());
            mRecoveries.fetch_add(1, std::memory_order_relaxed);
            (void)mRoot->RemoveFile(sky::FilePath(artifactPath));
            (void)mRoot->RemoveFile(sky::FilePath(blobPath));
            return false;
        }
        TouchIfStale(artifactPath);
        TouchIfStale(blobPath);
        ShaderCompileResult loaded;
        static_cast<ShaderStageArtifact &>(loaded) = std::move(blob);
        loaded.depHashes                           = record.depHashes;
        if (outDepHashes != nullptr) {
            *outDepHashes = std::move(record.depHashes);
        }
        outResult = std::move(loaded);
        return true;
    }

    bool ShaderLocalCache::StoreArtifact(const ShaderCacheKey                   &key,
                                         const ShaderCompileResult              &result,
                                         const std::vector<ShaderSourceDepHash> &depHashes,
                                         std::string                            *error) const
    {
        if (!mRoot || mRoot->IsReadOnly()) {
            if (error != nullptr) {
                *error = "local shader cache is unavailable or read-only";
            }
            return false;
        }
        std::string validation;
        if (!ValidateShaderArtifact(result, validation) || !ArtifactMatchesKey(result, key)) {
            if (error != nullptr) {
                *error = validation.empty() ? "local shader artifact does not match cache key" : validation;
            }
            return false;
        }
        const auto bucket   = "v1/" + BucketName(key.environment.platform, key.environment.target);
        const auto blobPath = BlobPath(key.environment.platform, key.environment.target, result.artifactId);
        mRoot->MakeDir(sky::FilePath(bucket + "/blobs"));
        if (!mRoot->FileExist(sky::FilePath(blobPath))) {
            if (!WriteFileAtomic(*mRoot, blobPath, EncodeBlob(result))) {
                if (error != nullptr) {
                    *error = "local shader blob publication failed";
                }
                return false;
            }
            mBlobsWritten.fetch_add(1, std::memory_order_relaxed);
        }
        mRoot->MakeDir(sky::FilePath(bucket + "/artifacts"));
        ShaderLocalArtifactRecord record;
        record.artifactId = result.artifactId;
        record.key        = key;
        record.depHashes  = depHashes;
        if (!WriteFileAtomic(*mRoot, ArtifactPath(key), EncodeLocalArtifact(record))) {
            if (error != nullptr) {
                *error = "local shader artifact publication failed";
            }
            return false;
        }
        mEntriesWritten.fetch_add(1, std::memory_order_relaxed);
        if (!result.variantBindings.empty()) {
            ShaderLocalMetaKey metaKey{key.sourcePath, key.sourceEntry, static_cast<ShaderStageFlagBit>(key.stage),
                                       key.sourceHash, key.schemaFp,    key.environment,
                                       key.producer};
            (void)StoreMeta(metaKey, result.variantBindings, depHashes);
        }
        return true;
    }

    size_t ShaderLocalCache::PruneIfNeeded(uint32_t minAgeSeconds) const
    {
        if (!mRoot || !mOptions.enableGc || mOptions.maxDiskBytes == 0) {
            return 0;
        }
        const auto rootStr = mRoot->GetPath().GetStr();
        if (rootStr.empty()) {
            return 0;
        }
        const auto      v1Dir = std::filesystem::path(rootStr) / "v1";
        std::error_code ec;
        if (!std::filesystem::exists(v1Dir, ec) || ec) {
            return 0;
        }

        struct FileEntry {
            std::filesystem::path          path;
            std::string                    bucket;
            uint64_t                       size = 0;
            std::filesystem::file_time_type mtime;
            std::string                    referencedBlobName;
        };

        std::vector<FileEntry> artifacts;
        std::vector<FileEntry> blobs;
        std::vector<FileEntry> metas;
        uint64_t               totalBytes = 0;
        const auto             now        = std::filesystem::file_time_type::clock::now();
        const auto             minAge     = std::chrono::seconds(minAgeSeconds);

        for (const auto &bucketEntry : std::filesystem::directory_iterator(v1Dir, ec)) {
            if (ec || !bucketEntry.is_directory(ec)) {
                continue;
            }
            const std::string bucketName = bucketEntry.path().filename().string();
            const auto        scanSubdir = [&](const char *sub, std::vector<FileEntry> &target) {
                const auto subDir = bucketEntry.path() / sub;
                ec.clear();
                if (!std::filesystem::exists(subDir, ec) || ec) {
                    return;
                }
                for (const auto &item : std::filesystem::directory_iterator(subDir, ec)) {
                    if (ec || !item.is_regular_file(ec)) {
                        continue;
                    }
                    const auto size = item.file_size(ec);
                    if (ec) {
                        continue;
                    }
                    const auto mtime = item.last_write_time(ec);
                    if (ec) {
                        continue;
                    }
                    totalBytes += size;
                    target.push_back({item.path(), bucketName, size, mtime, {}});
                }
            };
            scanSubdir("artifacts", artifacts);
            scanSubdir("blobs", blobs);
            scanSubdir("meta", metas);
        }

        if (totalBytes <= mOptions.maxDiskBytes) {
            return 0;
        }

        const uint64_t targetBytes = (mOptions.maxDiskBytes * 8u) / 10u;
        // Read referenced blob filenames from artifacts before sorting so we can track surviving blobs.
        for (auto &art : artifacts) {
            const auto rel  = std::filesystem::relative(art.path, std::filesystem::path(rootStr), ec);
            const auto file = !ec ? mRoot->OpenFile(sky::FilePath(rel.generic_string())) : FilePtr{};
            std::vector<uint8_t>      bytes;
            ShaderLocalArtifactRecord rec;
            if (file && file->ReadBin(bytes) && DecodeLocalArtifact(bytes, rec) && rec.artifactId != 0) {
                art.referencedBlobName = art.bucket + "/" + Hex64(rec.artifactId) + ".bin";
            }
        }

        std::ranges::sort(artifacts, [](const FileEntry &a, const FileEntry &b) { return a.mtime < b.mtime; });

        std::unordered_map<std::string, uint64_t> blobSizes;
        for (const auto &blob : blobs) {
            blobSizes[blob.bucket + "/" + blob.path.filename().string()] = blob.size;
        }

        size_t                          deleted = 0;
        std::unordered_set<std::string> survivingBlobs;
        // First estimate how many oldest artifacts to evict; count surviving blob references accurately.
        std::unordered_map<std::string, size_t> blobRefCount;
        for (const auto &art : artifacts) {
            if (!art.referencedBlobName.empty()) {
                ++blobRefCount[art.referencedBlobName];
            }
        }

        for (const auto &art : artifacts) {
            const bool oldEnough = (minAgeSeconds == 0) || (now > art.mtime && (now - art.mtime) >= minAge);
            if (totalBytes > targetBytes && oldEnough) {
                ec.clear();
                if (std::filesystem::remove(art.path, ec) && !ec) {
                    ++deleted;
                    totalBytes = totalBytes > art.size ? totalBytes - art.size : 0;
                    if (!art.referencedBlobName.empty()) {
                        auto it = blobRefCount.find(art.referencedBlobName);
                        if (it != blobRefCount.end() && it->second > 0) {
                            --it->second;
                            if (it->second == 0) {
                                const auto sz = blobSizes.find(art.referencedBlobName);
                                if (sz != blobSizes.end()) {
                                    totalBytes = totalBytes > sz->second ? totalBytes - sz->second : 0;
                                }
                            }
                        }
                    }
                    continue;
                }
            }
            if (!art.referencedBlobName.empty()) {
                survivingBlobs.insert(art.referencedBlobName);
            }
        }

        for (const auto &blob : blobs) {
            const std::string key       = blob.bucket + "/" + blob.path.filename().string();
            const bool        oldEnough = (minAgeSeconds == 0) || (now > blob.mtime && (now - blob.mtime) >= minAge);
            if (!survivingBlobs.contains(key) && oldEnough) {
                ec.clear();
                if (std::filesystem::remove(blob.path, ec) && !ec) {
                    ++deleted;
                }
            }
        }

        if (totalBytes > targetBytes) {
            std::ranges::sort(metas, [](const FileEntry &a, const FileEntry &b) { return a.mtime < b.mtime; });
            for (const auto &meta : metas) {
                if (totalBytes <= targetBytes) {
                    break;
                }
                const bool oldEnough = (minAgeSeconds == 0) || (now > meta.mtime && (now - meta.mtime) >= minAge);
                if (!oldEnough) {
                    continue;
                }
                ec.clear();
                if (std::filesystem::remove(meta.path, ec) && !ec) {
                    ++deleted;
                    totalBytes = totalBytes > meta.size ? totalBytes - meta.size : 0;
                }
            }
        }
        return deleted;
    }
} // namespace sky::aurora
