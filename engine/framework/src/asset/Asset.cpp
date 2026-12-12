//
// Created by Zach on 2022/8/8.
//

#include <framework/asset/Asset.h>

#include <cstring>
#include <limits>

namespace sky {

    void AssetBase::AddBulk(const void *data, size_t size)
    {
        if (size != 0 && data != nullptr) {
            const auto original = immutableBulk;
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
        if (!payload || GetStatus() != Status::INITIAL || !bulk.empty() || productStream || GetAsyncNode() || GetWaitHandle().valid())
            return {ProductError::InvalidData, "Immutable bulk requires a fresh build asset with no mutable or streamed payload"};
        immutableBulk = std::move(payload);
        return {};
    }

    std::vector<uint8_t> AssetBase::ReadBulk(uint64_t offset, uint64_t size) const
    {
        if (immutableBulk || !bulk.empty()) {
            const auto bytes = GetBuildBulk();
            if (!size || offset > bytes.size() || size > bytes.size() - offset)
                return {};
            return {bytes.begin() + static_cast<size_t>(offset), bytes.begin() + static_cast<size_t>(offset + size)};
        }
        if (productStream == nullptr || size == 0 || size > SIZE_MAX || offset > UINT64_MAX - bulkStart ||
            bulkStart + offset > uint64_t(std::numeric_limits<std::streamoff>::max()) ||
            size > uint64_t(std::numeric_limits<std::streamsize>::max())) {
            return {};
        }
        std::lock_guard<std::mutex> lock(bulkMutex);
        auto                       &stream = productStream->GetStream();
        stream.clear();
        stream.seekg(0, std::ios::end);
        const auto end = stream.tellg();
        if (!stream || end < 0 || bulkStart + offset > static_cast<uint64_t>(end) || size > static_cast<uint64_t>(end) - bulkStart - offset) {
            return {};
        }
        std::vector<uint8_t> out(static_cast<size_t>(size));
        stream.seekg(static_cast<std::streamoff>(bulkStart + offset), std::ios::beg);
        if (!stream || !stream.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(size)))
            return {};
        return out;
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
