#pragma once

#include <core/file/FileSystem.h>
#include <core/util/Uuid.h>
#include <framework/asset/AssetProduct.h>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky {

    inline constexpr const char *PRODUCT_INDEX_FILENAME     = "product.idx";
    inline constexpr uint32_t    PRODUCT_INDEX_MAGIC        = 0x49445053; // "SPDI"
    inline constexpr uint32_t    PRODUCT_INDEX_VERSION      = 1;
    inline constexpr uint64_t    PRODUCT_INDEX_HEADER_BYTES = 32;
    inline constexpr uint64_t    PRODUCT_INDEX_ENTRY_BYTES  = 32;

    struct ProductIndexRecord {
        std::string path;
        Uuid        uuid;
    };

    struct ProductIndexSaveResult {
        FileOperationStatus             status;
        std::vector<AssetRecoveryIssue> recovery;

        explicit operator bool() const
        {
            return static_cast<bool>(status) && recovery.empty();
        }
    };

    // Binary SPDI v1 runtime product index (canonical logical path -> Uuid).
    // Runtime reads operate directly on the flat validated buffer with O(log N) binary search.
    class ProductIndex {
    public:
        ProductIndex() = default;

        static bool Load(const FileSystemPtr &fs, ProductIndex &out, bool *existed = nullptr);
        static ProductIndexSaveResult SaveAtomic(const FileSystemPtr &fs, const ProductIndex &index);

        bool Parse(std::span<const uint8_t> bytes);
        bool Serialize(std::vector<uint8_t> &out) const;

        // O(log N) binary search directly on the flat buffer.
        Uuid Find(std::string_view canonicalPath) const;

        uint32_t Size() const;
        bool     Empty() const { return Size() == 0; }

        // Authoring / publish mutators (materialize sorted map and re-encode flat buffer on demand).
        void Upsert(std::string_view canonicalPath, const Uuid &uuid);
        bool RemovePath(std::string_view canonicalPath);
        bool RemoveUuid(const Uuid &uuid);

        std::vector<ProductIndexRecord> ToRecords() const;
        static ProductIndex             FromRecords(std::span<const ProductIndexRecord> records);

    private:
        bool BuildBuffer(std::vector<uint8_t> &out) const;
        void EnsureEditable();

        std::vector<uint8_t>        buffer;
        bool                        bufferValid = true;
        bool                        editable    = false;
        std::map<std::string, Uuid> entries; // canonical path -> uuid (populated only when editing)
    };

    // Thread-safe cache of immutable ProductIndex snapshots keyed by bundle filesystem.
    class ProductIndexCache {
    public:
        std::shared_ptr<const ProductIndex> Get(const FileSystemPtr &fs);
        void                                Invalidate(const FileSystemPtr &fs);
        ProductIndexSaveResult              Save(const FileSystemPtr &fs, const ProductIndex &index);
        void                                Clear();

    private:
        struct Slot {
            std::mutex                          mutex;
            std::shared_ptr<const ProductIndex> snapshot;
            uint64_t                            generation = 0;
        };

        std::shared_ptr<Slot> GetSlot(const FileSystemPtr &fs);

        std::mutex                                               mutex;
        std::unordered_map<std::string, std::shared_ptr<Slot>>   slots;
    };

} // namespace sky
