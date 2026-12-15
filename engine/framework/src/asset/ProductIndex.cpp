#include <framework/asset/ProductIndex.h>

#include <algorithm>
#include <core/hash/Fnv1a.h>
#include <cstring>

namespace sky {
    namespace {
        constexpr uint32_t MAX_INDEX_ENTRIES = 1000000U;
        constexpr uint64_t MAX_STRING_TABLE  = 256ULL * 1024ULL * 1024ULL;

        void WriteU32LE(uint8_t *dst, uint32_t value)
        {
            dst[0] = static_cast<uint8_t>(value & 0xFFu);
            dst[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
            dst[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
            dst[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
        }

        void WriteU64LE(uint8_t *dst, uint64_t value)
        {
            for (int i = 0; i < 8; ++i) {
                dst[i] = static_cast<uint8_t>((value >> (i * 8)) & 0xFFu);
            }
        }

        uint32_t ReadU32LE(const uint8_t *src)
        {
            return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8) | (static_cast<uint32_t>(src[2]) << 16) |
                   (static_cast<uint32_t>(src[3]) << 24);
        }

        uint64_t ReadU64LE(const uint8_t *src)
        {
            uint64_t value = 0;
            for (int i = 0; i < 8; ++i) {
                value |= static_cast<uint64_t>(src[i]) << (i * 8);
            }
            return value;
        }

        std::string_view EntryPathView(const uint8_t *buf, uint32_t entryCount, uint32_t index)
        {
            const uint8_t *entryPtr   = buf + PRODUCT_INDEX_HEADER_BYTES + static_cast<uint64_t>(index) * PRODUCT_INDEX_ENTRY_BYTES;
            const uint32_t pathOffset = ReadU32LE(entryPtr + 8);
            const uint32_t pathLength = ReadU32LE(entryPtr + 12);
            const char    *strBase    = reinterpret_cast<const char *>(buf + PRODUCT_INDEX_HEADER_BYTES +
                                                                static_cast<uint64_t>(entryCount) * PRODUCT_INDEX_ENTRY_BYTES);
            return std::string_view(strBase + pathOffset, pathLength);
        }
    } // namespace

    bool ProductIndex::Parse(std::span<const uint8_t> bytes)
    {
        if (bytes.size() < PRODUCT_INDEX_HEADER_BYTES) {
            return false;
        }
        const uint32_t magic           = ReadU32LE(bytes.data() + 0);
        const uint32_t version         = ReadU32LE(bytes.data() + 4);
        const uint32_t flags           = ReadU32LE(bytes.data() + 8);
        const uint32_t entryCount      = ReadU32LE(bytes.data() + 12);
        const uint64_t stringTableSize = ReadU64LE(bytes.data() + 16);
        const uint64_t bodyChecksum    = ReadU64LE(bytes.data() + 24);

        if (magic != PRODUCT_INDEX_MAGIC || version != PRODUCT_INDEX_VERSION || flags != 0 || entryCount > MAX_INDEX_ENTRIES ||
            stringTableSize > MAX_STRING_TABLE) {
            return false;
        }
        const uint64_t entriesBytes = static_cast<uint64_t>(entryCount) * PRODUCT_INDEX_ENTRY_BYTES;
        if (PRODUCT_INDEX_HEADER_BYTES + entriesBytes + stringTableSize != bytes.size()) {
            return false;
        }
        const auto     bodyView = bytes.subspan(PRODUCT_INDEX_HEADER_BYTES);
        const uint64_t actual   = bodyView.empty() ? 0ULL : Fnv1a64(bodyView);
        if (actual != bodyChecksum) {
            return false;
        }

        const char *strBase  = reinterpret_cast<const char *>(bytes.data() + PRODUCT_INDEX_HEADER_BYTES + entriesBytes);
        uint64_t    prevHash = 0;
        std::string_view prevPath;
        for (uint32_t i = 0; i < entryCount; ++i) {
            const uint8_t *entryPtr   = bytes.data() + PRODUCT_INDEX_HEADER_BYTES + static_cast<uint64_t>(i) * PRODUCT_INDEX_ENTRY_BYTES;
            const uint64_t pathHash   = ReadU64LE(entryPtr + 0);
            const uint32_t pathOffset = ReadU32LE(entryPtr + 8);
            const uint32_t pathLength = ReadU32LE(entryPtr + 12);
            Uuid           uuid;
            std::memcpy(uuid.data, entryPtr + 16, sizeof(Uuid));
            if (!uuid || pathLength == 0 || pathOffset > stringTableSize || pathLength > stringTableSize - pathOffset) {
                return false;
            }
            const std::string_view path(strBase + pathOffset, pathLength);
            std::string            normalized;
            if (!NormalizeLogicalPath(path, normalized) || normalized != path || Fnv1a64(path) != pathHash) {
                return false;
            }
            if (i > 0) {
                if (pathHash < prevHash || (pathHash == prevHash && path <= prevPath)) {
                    return false;
                }
            }
            prevHash = pathHash;
            prevPath = path;
        }

        buffer.assign(bytes.begin(), bytes.end());
        bufferValid = true;
        editable    = false;
        entries.clear();
        return true;
    }

    bool ProductIndex::BuildBuffer(std::vector<uint8_t> &out) const
    {
        struct SortItem {
            uint64_t         hash;
            std::string_view path;
            Uuid             uuid;
        };
        std::vector<SortItem> items;
        items.reserve(entries.size());
        uint64_t stringTableSize = 0;
        for (const auto &[path, uuid] : entries) {
            if (!uuid || path.empty()) {
                continue;
            }
            if (items.size() >= MAX_INDEX_ENTRIES || path.size() > MAX_STRING_TABLE - stringTableSize) {
                return false;
            }
            items.push_back({Fnv1a64(path), path, uuid});
            stringTableSize += path.size();
        }
        std::sort(items.begin(), items.end(), [](const SortItem &a, const SortItem &b) {
            return a.hash != b.hash ? a.hash < b.hash : a.path < b.path;
        });

        const uint32_t entryCount   = static_cast<uint32_t>(items.size());
        const uint64_t entriesBytes = static_cast<uint64_t>(entryCount) * PRODUCT_INDEX_ENTRY_BYTES;
        out.resize(static_cast<size_t>(PRODUCT_INDEX_HEADER_BYTES + entriesBytes + stringTableSize));

        uint64_t strCursor = 0;
        uint8_t *strBase   = out.data() + PRODUCT_INDEX_HEADER_BYTES + entriesBytes;
        for (uint32_t i = 0; i < entryCount; ++i) {
            uint8_t *entryPtr = out.data() + PRODUCT_INDEX_HEADER_BYTES + static_cast<uint64_t>(i) * PRODUCT_INDEX_ENTRY_BYTES;
            WriteU64LE(entryPtr + 0, items[i].hash);
            WriteU32LE(entryPtr + 8, static_cast<uint32_t>(strCursor));
            WriteU32LE(entryPtr + 12, static_cast<uint32_t>(items[i].path.size()));
            std::memcpy(entryPtr + 16, items[i].uuid.data, sizeof(Uuid));
            std::memcpy(strBase + strCursor, items[i].path.data(), items[i].path.size());
            strCursor += items[i].path.size();
        }

        const auto     bodyView     = std::span<const uint8_t>(out).subspan(PRODUCT_INDEX_HEADER_BYTES);
        const uint64_t bodyChecksum = bodyView.empty() ? 0ULL : Fnv1a64(bodyView);

        WriteU32LE(out.data() + 0, PRODUCT_INDEX_MAGIC);
        WriteU32LE(out.data() + 4, PRODUCT_INDEX_VERSION);
        WriteU32LE(out.data() + 8, 0u);
        WriteU32LE(out.data() + 12, entryCount);
        WriteU64LE(out.data() + 16, stringTableSize);
        WriteU64LE(out.data() + 24, bodyChecksum);
        return true;
    }

    void ProductIndex::EnsureEditable()
    {
        if (editable) {
            return;
        }
        entries.clear();
        if (bufferValid && buffer.size() >= PRODUCT_INDEX_HEADER_BYTES) {
            const uint32_t entryCount = ReadU32LE(buffer.data() + 12);
            for (uint32_t i = 0; i < entryCount; ++i) {
                const uint8_t *entryPtr = buffer.data() + PRODUCT_INDEX_HEADER_BYTES + static_cast<uint64_t>(i) * PRODUCT_INDEX_ENTRY_BYTES;
                Uuid           uuid;
                std::memcpy(uuid.data, entryPtr + 16, sizeof(Uuid));
                entries.emplace(std::string(EntryPathView(buffer.data(), entryCount, i)), uuid);
            }
        }
        editable = true;
    }

    bool ProductIndex::Serialize(std::vector<uint8_t> &out) const
    {
        if (bufferValid && !buffer.empty()) {
            out = buffer;
            return true;
        }
        return BuildBuffer(out);
    }

    uint32_t ProductIndex::Size() const
    {
        if (editable && !bufferValid) {
            return static_cast<uint32_t>(entries.size());
        }
        if (buffer.size() < PRODUCT_INDEX_HEADER_BYTES) {
            return 0;
        }
        return ReadU32LE(buffer.data() + 12);
    }

    Uuid ProductIndex::Find(std::string_view canonicalPath) const
    {
        if (canonicalPath.empty()) {
            return {};
        }
        if (!bufferValid) {
            const auto it = entries.find(std::string(canonicalPath));
            return it != entries.end() ? it->second : Uuid{};
        }
        if (buffer.size() < PRODUCT_INDEX_HEADER_BYTES) {
            return {};
        }
        const uint32_t entryCount = ReadU32LE(buffer.data() + 12);
        if (entryCount == 0) {
            return {};
        }
        const uint64_t targetHash = Fnv1a64(canonicalPath);

        uint32_t lo = 0;
        uint32_t hi = entryCount;
        while (lo < hi) {
            const uint32_t mid      = lo + (hi - lo) / 2;
            const uint8_t *entryPtr = buffer.data() + PRODUCT_INDEX_HEADER_BYTES + static_cast<uint64_t>(mid) * PRODUCT_INDEX_ENTRY_BYTES;
            const uint64_t midHash  = ReadU64LE(entryPtr + 0);
            if (midHash < targetHash) {
                lo = mid + 1;
            } else if (midHash > targetHash) {
                hi = mid;
            } else {
                const std::string_view midPath = EntryPathView(buffer.data(), entryCount, mid);
                const int              cmp     = midPath.compare(canonicalPath);
                if (cmp == 0) {
                    Uuid uuid;
                    std::memcpy(uuid.data, entryPtr + 16, sizeof(Uuid));
                    return uuid;
                }
                if (cmp < 0) {
                    lo = mid + 1;
                } else {
                    hi = mid;
                }
            }
        }
        return {};
    }

    void ProductIndex::Upsert(std::string_view canonicalPath, const Uuid &uuid)
    {
        std::string normalized;
        if (!uuid || !NormalizeLogicalPath(canonicalPath, normalized)) {
            return;
        }
        EnsureEditable();
        // Remove any stale path previously mapped to this same UUID so moves never leave dangling aliases.
        for (auto it = entries.begin(); it != entries.end();) {
            if (it->second == uuid && it->first != normalized) {
                it = entries.erase(it);
            } else {
                ++it;
            }
        }
        entries[std::move(normalized)] = uuid;
        bufferValid                    = false;
    }

    bool ProductIndex::RemovePath(std::string_view canonicalPath)
    {
        std::string normalized;
        if (!NormalizeLogicalPath(canonicalPath, normalized)) {
            return false;
        }
        EnsureEditable();
        const bool removed = entries.erase(normalized) > 0;
        if (removed) {
            bufferValid = false;
        }
        return removed;
    }

    bool ProductIndex::RemoveUuid(const Uuid &uuid)
    {
        if (!uuid) {
            return false;
        }
        EnsureEditable();
        bool removed = false;
        for (auto it = entries.begin(); it != entries.end();) {
            if (it->second == uuid) {
                it      = entries.erase(it);
                removed = true;
            } else {
                ++it;
            }
        }
        if (removed) {
            bufferValid = false;
        }
        return removed;
    }

    std::vector<ProductIndexRecord> ProductIndex::ToRecords() const
    {
        std::vector<ProductIndexRecord> result;
        if (!bufferValid) {
            result.reserve(entries.size());
            for (const auto &[path, uuid] : entries) {
                if (uuid && !path.empty()) {
                    result.push_back({path, uuid});
                }
            }
            return result;
        }
        if (buffer.size() < PRODUCT_INDEX_HEADER_BYTES) {
            return result;
        }
        const uint32_t entryCount = ReadU32LE(buffer.data() + 12);
        result.reserve(entryCount);
        for (uint32_t i = 0; i < entryCount; ++i) {
            const uint8_t *entryPtr = buffer.data() + PRODUCT_INDEX_HEADER_BYTES + static_cast<uint64_t>(i) * PRODUCT_INDEX_ENTRY_BYTES;
            Uuid           uuid;
            std::memcpy(uuid.data, entryPtr + 16, sizeof(Uuid));
            result.push_back({std::string(EntryPathView(buffer.data(), entryCount, i)), uuid});
        }
        return result;
    }

    ProductIndex ProductIndex::FromRecords(std::span<const ProductIndexRecord> records)
    {
        ProductIndex idx;
        for (const auto &record : records) {
            idx.Upsert(record.path, record.uuid);
        }
        std::vector<uint8_t> built;
        if (idx.BuildBuffer(built)) {
            idx.buffer      = std::move(built);
            idx.bufferValid = true;
            idx.editable    = false;
            idx.entries.clear();
        }
        return idx;
    }

    bool ProductIndex::Load(const FileSystemPtr &fs, ProductIndex &out, bool *existed)
    {
        if (existed) {
            *existed = false;
        }
        if (!fs) {
            out = ProductIndex{};
            return false;
        }
        const auto file = fs->OpenFile(FilePath(PRODUCT_INDEX_FILENAME));
        if (!file) {
            out = ProductIndex{};
            return true;
        }
        if (existed) {
            *existed = true;
        }
        std::vector<uint8_t> bytes;
        if (!file->ReadBin(bytes)) {
            return false;
        }
        ProductIndex parsed;
        if (!parsed.Parse(bytes)) {
            return false;
        }
        out = std::move(parsed);
        return true;
    }

    ProductIndexSaveResult ProductIndex::SaveAtomic(const FileSystemPtr &fs, const ProductIndex &index)
    {
        if (!fs || fs->IsReadOnly()) {
            return {{FileOperationError::Unsupported, "product index filesystem is read-only"}, {}};
        }
        std::vector<uint8_t> bytes;
        if (!index.Serialize(bytes)) {
            return {{FileOperationError::IOError, "product index exceeds serialization limits"}, {}};
        }
        const FilePath staging(std::string(PRODUCT_INDEX_FILENAME) + "." + Uuid::Create().ToString() + ".tmp");
        if (const auto written = fs->WriteFileExclusive(staging, bytes); !written) {
            ProductIndexSaveResult result{written, {}};
            if (written.error != FileOperationError::AlreadyExists && fs->FileExist(staging)) {
                if (const auto removed = fs->RemoveFile(staging); !removed) {
                    result.recovery.push_back({"stage-product-index", fs->GetPath() / staging, removed});
                }
            }
            return result;
        }
        if (const auto replaced = fs->ReplaceFileAtomic(staging, FilePath(PRODUCT_INDEX_FILENAME)); !replaced) {
            ProductIndexSaveResult result{replaced, {}};
            if (const auto removed = fs->RemoveFile(staging); !removed) {
                result.recovery.push_back({"cleanup-product-index-staging", fs->GetPath() / staging, removed});
            }
            return result;
        }
        return {};
    }

    std::shared_ptr<ProductIndexCache::Slot> ProductIndexCache::GetSlot(const FileSystemPtr &fs)
    {
        const std::string           key = fs ? fs->GetPath().GetStr() : std::string{};
        std::lock_guard<std::mutex> lock(mutex);
        auto                       &slot = slots[key];
        if (!slot) {
            slot = std::make_shared<Slot>();
        }
        return slot;
    }

    std::shared_ptr<const ProductIndex> ProductIndexCache::Get(const FileSystemPtr &fs)
    {
        if (!fs) {
            return std::make_shared<ProductIndex>();
        }
        const auto                  slot = GetSlot(fs);
        std::lock_guard<std::mutex> lock(slot->mutex);
        if (slot->snapshot) {
            return slot->snapshot;
        }
        auto loaded = std::make_shared<ProductIndex>();
        if (ProductIndex::Load(fs, *loaded)) {
            slot->snapshot = loaded;
        }
        return loaded;
    }

    void ProductIndexCache::Invalidate(const FileSystemPtr &fs)
    {
        if (!fs) {
            return;
        }
        const auto                  slot = GetSlot(fs);
        std::lock_guard<std::mutex> lock(slot->mutex);
        slot->snapshot.reset();
        ++slot->generation;
    }

    ProductIndexSaveResult ProductIndexCache::Save(const FileSystemPtr &fs, const ProductIndex &index)
    {
        if (!fs) {
            return {{FileOperationError::InvalidPath, "missing bundle filesystem"}, {}};
        }
        const auto                  slot = GetSlot(fs);
        std::lock_guard<std::mutex> lock(slot->mutex);
        const auto                  saved = ProductIndex::SaveAtomic(fs, index);
        if (!saved) {
            return saved;
        }
        std::vector<uint8_t> serialized;
        if (index.Serialize(serialized)) {
            auto published = std::make_shared<ProductIndex>();
            if (published->Parse(serialized)) {
                slot->snapshot = std::move(published);
            } else {
                slot->snapshot.reset();
            }
        } else {
            slot->snapshot.reset();
        }
        ++slot->generation;
        return saved;
    }

    void ProductIndexCache::Clear()
    {
        std::vector<std::shared_ptr<Slot>> snapshotSlots;
        {
            std::lock_guard<std::mutex> lock(mutex);
            snapshotSlots.reserve(slots.size());
            for (auto &[_, slot] : slots) {
                snapshotSlots.push_back(slot);
            }
            slots.clear();
        }
        for (const auto &slot : snapshotSlots) {
            std::lock_guard<std::mutex> slotLock(slot->mutex);
            slot->snapshot.reset();
            ++slot->generation;
        }
    }

} // namespace sky
