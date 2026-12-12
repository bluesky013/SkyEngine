#include <aurora/shader/ShaderCacheWriter.h>

#include <core/file/FileSystem.h>

#include <array>
#include <unordered_set>

namespace sky::aurora {
    ShaderCacheWriter::ShaderCacheWriter(sky::IFileSystem *localRoot) : mLocal(localRoot)
    {
    }
    ShaderCacheWriter::~ShaderCacheWriter()
    {
        Stop();
    }
    bool ShaderCacheWriter::Status(std::string *error) const
    {
        if (error != nullptr) {
            *error = mError;
        }
        return mError.empty();
    }
    bool ShaderCacheWriter::Start(std::string *error)
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mRunning) {
            return Status(error);
        }
        if (mLocal == nullptr || mThread.joinable()) {
            mError = "shader writer has no root or is stopping";
            return Status(error);
        }
        mError.clear();
        mSubmitted = mCompleted = 0;
        for (uint32_t target = 0; target < kTargetCount; ++target) {
            ShaderCacheIndex index;
            const auto       directory = std::string(ShaderTargetDirName(target));
            if (mLocal->FileExist(sky::FilePath(directory + "/index.bin")) && !LoadIndex(*mLocal, directory, index)) {
                mError = "shader writer index is corrupt or requires recook: " + directory;
                return Status(error);
            }
            mMutableIndex[target] = index;
            mSnapshot[target]     = ShaderCacheIndexLookup::Build(std::make_shared<const ShaderCacheIndex>(std::move(index)));
        }
        mRunning = true;
        mThread  = std::thread([this] { ThreadMain(); });
        return true;
    }
    bool ShaderCacheWriter::Stop(std::string *error)
    {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mRunning = false;
        }
        mCv.notify_all();
        if (mThread.joinable()) {
            mThread.join();
        }
        std::lock_guard<std::mutex> lock(mMutex);
        return Status(error);
    }
    bool ShaderCacheWriter::Submit(Pending pending, std::string *error)
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mRunning || !mError.empty()) {
            if (error != nullptr) {
                *error = mError.empty() ? "shader writer is stopped" : mError;
            }
            return false;
        }
        if (pending.key.target >= kTargetCount) {
            if (error != nullptr) {
                *error = "shader writer target is invalid";
            }
            return false;
        }
        mQueue.push_back(std::move(pending));
        ++mSubmitted;
        mCv.notify_one();
        return true;
    }
    bool ShaderCacheWriter::Flush(std::string *error)
    {
        std::unique_lock<std::mutex> lock(mMutex);
        const auto                   submitted = mSubmitted;
        mCv.wait(lock, [this, submitted] { return mCompleted >= submitted; });
        return Status(error);
    }
    void ShaderCacheWriter::ThreadMain()
    {
        for (;;) {
            std::vector<Pending> drained;
            {
                std::unique_lock<std::mutex> lock(mMutex);
                mCv.wait(lock, [this] { return !mRunning || !mQueue.empty(); });
                if (mQueue.empty()) {
                    break;
                }
                drained.reserve(mQueue.size());
                while (!mQueue.empty()) {
                    drained.push_back(std::move(mQueue.front()));
                    mQueue.pop_front();
                }
            }

            std::array<std::vector<Pending>, kTargetCount> byTarget;
            const size_t                                   drainedCount = drained.size();
            for (auto &item : drained) {
                if (item.key.target < kTargetCount) {
                    byTarget[item.key.target].push_back(std::move(item));
                }
            }

            std::string error;
            bool        succeeded = true;
            for (uint32_t target = 0; target < kTargetCount; ++target) {
                if (byTarget[target].empty()) {
                    continue;
                }
                if (!ApplyBatch(target, byTarget[target], error)) {
                    succeeded = false;
                    break;
                }
            }
            {
                std::lock_guard<std::mutex> lock(mMutex);
                if (!succeeded && mError.empty()) {
                    mError = error;
                }
                mCompleted += drainedCount;
            }
            mCv.notify_all();
        }
    }
    bool ShaderCacheWriter::ApplyBatch(uint32_t target, const std::vector<Pending> &batch, std::string &error)
    {
        ShaderBlobStore              store(mLocal, mLocal);
        ShaderCacheIndex             staged    = mMutableIndex[target];
        const auto                   directory = std::string(ShaderTargetDirName(target));
        const bool                   indexExists = mLocal->FileExist(sky::FilePath(directory + "/index.bin"));
        bool                         anyChanged  = false;
        std::unordered_set<uint64_t> writtenBlobs;

        for (const auto &pending : batch) {
            bool itemChanged = false;
            if (!UpsertArtifact(staged, pending.relativePath, pending.schema, pending.schemaFp, pending.key, pending.result, pending.deps, &error,
                                &itemChanged)) {
                return false;
            }
            anyChanged = anyChanged || itemChanged;
            if (writtenBlobs.insert(pending.result.artifactId).second) {
                // Skip rewriting immutable content-addressed blobs already present on disk.
                constexpr char hex[] = "0123456789abcdef";
                std::string    blobName(16, '0');
                uint64_t       id = pending.result.artifactId;
                for (int i = 15; i >= 0; --i) {
                    blobName[static_cast<size_t>(i)] = hex[id & 15u];
                    id >>= 4;
                }
                const std::string blobPath = directory + "/blobs/" + blobName + ".bin";
                if (!mLocal->FileExist(sky::FilePath(blobPath))) {
                    if (!store.Store(pending.key, pending.result)) {
                        error = store.LastError();
                        return false;
                    }
                }
            }
        }

        if (!anyChanged && indexExists) {
            return true;
        }

        sky::FileLockPtr fileLock;
        if (!AcquireCacheLock(*mLocal, fileLock)) {
            error = "shader index lock unavailable";
            return false;
        }
        mLocal->MakeDir(sky::FilePath(directory));
        if (!WriteFileAtomic(*mLocal, directory + "/index.bin", EncodeIndex(staged))) {
            error = "shader index publication failed";
            return false;
        }
        mMutableIndex[target] = staged;
        Publish(target, std::move(staged));
        return true;
    }
    void ShaderCacheWriter::Publish(uint32_t target, ShaderCacheIndex index)
    {
        const auto                  snapshot = ShaderCacheIndexLookup::Build(std::make_shared<const ShaderCacheIndex>(std::move(index)));
        std::lock_guard<std::mutex> lock(mMutex);
        mSnapshot[target] = snapshot;
    }
    std::shared_ptr<const ShaderCacheIndexLookup> ShaderCacheWriter::Snapshot(uint32_t target) const
    {
        if (target >= kTargetCount) {
            return {};
        }
        std::lock_guard<std::mutex> lock(mMutex);
        return mSnapshot[target];
    }
    bool ShaderCacheWriter::LookupArtifact(const ShaderCacheKey &key, ShaderCacheArtifact &out) const
    {
        const auto snapshot = Snapshot(key.target);
        const auto *entry   = snapshot != nullptr ? snapshot->FindPath(key.sourcePath) : nullptr;
        const auto *record  = entry != nullptr ? FindArtifact(*entry, key) : nullptr;
        if (record == nullptr) {
            return false;
        }
        out = *record;
        return true;
    }
    bool ShaderCacheWriter::LookupSchema(uint32_t target, const std::string &path, ShaderVariantSchema &outSchema, uint64_t &outSchemaFp) const
    {
        const auto  snapshot = Snapshot(target);
        const auto *entry    = snapshot != nullptr ? snapshot->FindPath(path) : nullptr;
        if (entry == nullptr) {
            return false;
        }
        outSchema   = entry->schema;
        outSchemaFp = entry->schemaFp;
        return true;
    }
} // namespace sky::aurora
