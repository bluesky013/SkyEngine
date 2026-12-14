//
// Created by Zach on 2022/8/8.
//

#include <framework/asset/Asset.h>
#include <framework/asset/AssetExecutor.h>

#include <cstring>
#include <limits>

namespace sky {

    void AssetBase::AddBulk(const void *data, size_t size)
    {
        if (size != 0 && data != nullptr) {
            std::lock_guard<std::mutex> lock(bulkMutex);
            const auto                  original = immutableBulk;
            if (original) {
                const auto previous = original->Bytes();
                bulk.assign(previous.begin(), previous.end());
                immutableBulk.reset();
            }
            const auto *begin = reinterpret_cast<const uint8_t *>(data);
            bulk.insert(bulk.end(), begin, begin + size);
        }
    }

    ProductStatus AssetBase::SetImmutableBulk(std::shared_ptr<const ImmutableAssetBulk> payload)
    {
        std::lock_guard<std::mutex> lock(bulkMutex);
        if (!payload || GetStatus() != Status::INITIAL || !bulk.empty() || bulkFile != nullptr || ownedBulk != nullptr || GetAsyncNode() ||
            GetWaitHandle().valid()) {
            return {ProductError::InvalidData, "Immutable bulk requires a fresh build asset with no mutable or streamed payload"};
        }
        immutableBulk = std::move(payload);
        return {};
    }

    void AssetBase::BindProductBulk(FilePtr file, uint64_t offset, uint64_t size)
    {
        std::lock_guard<std::mutex> lock(bulkMutex);
        ownedBulk.reset();
        if (file && size != 0) {
            bulkFile   = std::move(file);
            bulkOffset = offset;
            bulkSize   = size;
        } else {
            bulkFile.Reset(nullptr);
            bulkOffset = 0;
            bulkSize   = 0;
        }
    }

    void AssetBase::PinBulkForReload()
    {
        FilePtr  file;
        uint64_t offset = 0;
        uint64_t size   = 0;
        {
            std::lock_guard<std::mutex> lock(bulkMutex);
            if (ownedBulk || !bulkFile || bulkSize == 0 || bulkSize > std::numeric_limits<size_t>::max()) {
                return;
            }
            file   = bulkFile;
            offset = bulkOffset;
            size   = bulkSize;
        }
        auto pinned = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(size));
        if (!file->ReadRange(offset, size, pinned->data())) {
            return;
        }
        std::lock_guard<std::mutex> lock(bulkMutex);
        if (!ownedBulk && bulkFile.Get() == file.Get()) {
            ownedBulk = std::move(pinned);
            bulkFile.Reset(nullptr);
            bulkOffset = 0;
        }
    }

    void AssetBase::ReleaseBulk()
    {
        std::lock_guard<std::mutex> lock(bulkMutex);
        ownedBulk.reset();
        bulkFile.Reset(nullptr);
        bulkOffset = 0;
        bulkSize   = 0;
    }

    std::vector<uint8_t> AssetBase::ReadBulk(uint64_t offset, uint64_t size) const
    {
        if (size == 0 || size > std::numeric_limits<size_t>::max()) {
            return {};
        }

        FilePtr                               file;
        uint64_t                              baseOffset = 0;
        uint64_t                              totalSize  = 0;
        std::shared_ptr<std::vector<uint8_t>> pinned;
        {
            std::lock_guard<std::mutex> lock(bulkMutex);
            if (immutableBulk || !bulk.empty()) {
                const auto bytes = GetBuildBulk();
                if (offset > bytes.size() || size > bytes.size() - offset) {
                    return {};
                }
                return {bytes.begin() + static_cast<size_t>(offset), bytes.begin() + static_cast<size_t>(offset + size)};
            }
            if (ownedBulk) {
                pinned = ownedBulk;
            } else if (bulkFile && bulkSize != 0) {
                file       = bulkFile;
                baseOffset = bulkOffset;
                totalSize  = bulkSize;
            }
        }

        if (pinned) {
            if (offset > pinned->size() || size > pinned->size() - offset) {
                return {};
            }
            return {pinned->begin() + static_cast<size_t>(offset), pinned->begin() + static_cast<size_t>(offset + size)};
        }

        if (!file || offset > totalSize || size > totalSize - offset || baseOffset > std::numeric_limits<uint64_t>::max() - offset) {
            return {};
        }
        std::vector<uint8_t> out(static_cast<size_t>(size));
        const auto           res = file->ReadRange(baseOffset + offset, size, out.data());
        if (!res || res.bytesRead != size) {
            return {};
        }
        return out;
    }

    void AssetBase::ReadBulkAsync(uint64_t offset, uint64_t size, std::function<void(std::vector<uint8_t>)> onReady) const
    {
        if (!onReady) {
            return;
        }
        FilePtr                               file;
        uint64_t                              baseOffset = 0;
        uint64_t                              totalSize  = 0;
        std::shared_ptr<std::vector<uint8_t>> pinned;
        std::shared_ptr<const ImmutableAssetBulk> imm;
        bool                                  hasMutableBulk = false;
        {
            std::lock_guard<std::mutex> lock(bulkMutex);
            imm            = immutableBulk;
            hasMutableBulk = !bulk.empty();
            pinned         = ownedBulk;
            file           = bulkFile;
            baseOffset     = bulkOffset;
            totalSize      = bulkSize;
        }
        if (hasMutableBulk) {
            auto bytes = ReadBulk(offset, size);
            AssetExecutor::Get()->SubmitIoTask([cb = std::move(onReady), data = std::move(bytes)]() mutable { cb(std::move(data)); });
            return;
        }
        AssetExecutor::Get()->SubmitIoTask([imm = std::move(imm),
                                            pinned = std::move(pinned),
                                            file = std::move(file),
                                            baseOffset,
                                            totalSize,
                                            offset,
                                            size,
                                            cb = std::move(onReady)]() mutable {
            std::vector<uint8_t> out;
            if (size != 0 && size <= std::numeric_limits<size_t>::max()) {
                if (imm) {
                    const auto bytes = imm->Bytes();
                    if (offset <= bytes.size() && size <= bytes.size() - offset) {
                        out.assign(bytes.begin() + static_cast<size_t>(offset), bytes.begin() + static_cast<size_t>(offset + size));
                    }
                } else if (pinned) {
                    if (offset <= pinned->size() && size <= pinned->size() - offset) {
                        out.assign(pinned->begin() + static_cast<size_t>(offset), pinned->begin() + static_cast<size_t>(offset + size));
                    }
                } else if (file && offset <= totalSize && size <= totalSize - offset &&
                           baseOffset <= std::numeric_limits<uint64_t>::max() - offset) {
                    out.resize(static_cast<size_t>(size));
                    const auto res = file->ReadRange(baseOffset + offset, size, out.data());
                    if (!res || res.bytesRead != size) {
                        out.clear();
                    }
                }
            }
            cb(std::move(out));
        });
    }

    void AssetBase::AddDependencies(const Uuid &id)
    {
        dependencies.emplace_back(id);
    }

    void AssetBase::ResetDependencies()
    {
        dependencies.clear();
    }

    void AssetBase::BlockUntilLoaded() const
    {
        // Copy the handle under the lock, then wait OUTSIDE it (the cook completion resolves under the
        // same lock, so waiting while holding it would deadlock).
        std::shared_future<void> handle = GetWaitHandle();
        if (handle.valid()) {
            handle.wait();
        }
    }

} // namespace sky
