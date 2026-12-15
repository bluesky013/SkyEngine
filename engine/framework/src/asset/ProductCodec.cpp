#include <framework/asset/ProductCodec.h>

#include <algorithm>
#include <array>
#include <core/archive/MemoryStreamArchive.h>
#include <core/hash/Fnv1a.h>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace sky {
    namespace {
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

        struct SpanReader {
            std::span<const uint8_t> data;
            size_t                   pos = 0;

            bool ReadU32(uint32_t &out)
            {
                if (pos > data.size() || data.size() - pos < 4) {
                    return false;
                }
                out = ReadU32LE(data.data() + pos);
                pos += 4;
                return true;
            }

            bool ReadBytes(void *dst, size_t count)
            {
                if (pos > data.size() || data.size() - pos < count) {
                    return false;
                }
                if (count != 0) {
                    std::memcpy(dst, data.data() + pos, count);
                    pos += count;
                }
                return true;
            }

            bool ReadString(std::string &out, uint32_t limit)
            {
                uint32_t length = 0;
                if (!ReadU32(length) || length > limit || pos > data.size() || data.size() - pos < length) {
                    return false;
                }
                out.assign(reinterpret_cast<const char *>(data.data() + pos), length);
                pos += length;
                return out.find('\0') == std::string::npos;
            }

            size_t Remaining() const
            {
                return pos <= data.size() ? data.size() - pos : 0;
            }
        };

        void AppendU32LE(std::vector<uint8_t> &buf, uint32_t value)
        {
            const size_t offset = buf.size();
            buf.resize(offset + 4);
            WriteU32LE(buf.data() + offset, value);
        }

        void AppendBytes(std::vector<uint8_t> &buf, const void *data, size_t size)
        {
            if (size == 0) {
                return;
            }
            const auto *ptr = static_cast<const uint8_t *>(data);
            buf.insert(buf.end(), ptr, ptr + size);
        }

        bool IsSupportedCodecId(uint32_t codecId, CompressionMethod &outMethod)
        {
            switch (codecId) {
            case static_cast<uint32_t>(CompressionMethod::LZ4):
                outMethod = CompressionMethod::LZ4;
                return true;
            case static_cast<uint32_t>(CompressionMethod::ZLIB):
                outMethod = CompressionMethod::ZLIB;
                return true;
            default:
                return false;
            }
        }
    } // namespace

    ProductStatus ProductCodec::EncodePayload(const Uuid              &uuid,
                                              std::string_view         type,
                                              std::span<const Uuid>    dependencies,
                                              std::span<const uint8_t> payload,
                                              std::span<const uint8_t> bulk,
                                              bool                     compressHeader,
                                              CompressionMethod        compressionMethod,
                                              std::vector<uint8_t>    &out)
    {
        if (!uuid || type.empty() || type.size() > MAX_TYPE_LENGTH || type.find('\0') != std::string_view::npos ||
            dependencies.size() > MAX_DEPENDENCIES || payload.empty() || payload.size() > MAX_HEADER_BYTES) {
            return {ProductError::InvalidData, "invalid encoded product"};
        }
        std::unordered_set<Uuid> unique;
        unique.reserve(dependencies.size());
        for (const auto &dependency : dependencies) {
            if (!dependency || dependency == uuid || !unique.insert(dependency).second) {
                return {ProductError::InvalidData, "invalid or duplicate product dependency"};
            }
        }

        // Plain header payload: type + dependencies + typed handler payload.
        std::vector<uint8_t> plainHeader;
        plainHeader.reserve(4 + type.size() + 4 + dependencies.size() * sizeof(Uuid) + 4 + payload.size());
        AppendU32LE(plainHeader, static_cast<uint32_t>(type.size()));
        AppendBytes(plainHeader, type.data(), type.size());
        AppendU32LE(plainHeader, static_cast<uint32_t>(dependencies.size()));
        for (const auto &dependency : dependencies) {
            AppendBytes(plainHeader, dependency.data, sizeof(Uuid));
        }
        AppendU32LE(plainHeader, static_cast<uint32_t>(payload.size()));
        AppendBytes(plainHeader, payload.data(), payload.size());

        if (plainHeader.size() > MAX_HEADER_BYTES) {
            return {ProductError::InvalidData, "product header exceeds maximum allowed size"};
        }

        uint32_t             flags   = 0;
        uint32_t             codecId = 0;
        std::vector<uint8_t> headerSection;

        if (compressHeader) {
            CompressionMethod checkedMethod = CompressionMethod::LZ4;
            if (!IsSupportedCodecId(static_cast<uint32_t>(compressionMethod), checkedMethod)) {
                return {ProductError::Unsupported, "unsupported product compression method"};
            }
            const auto compressor = CompressionManager::Get()->AcquireCompressor(checkedMethod);
            if (!compressor) {
                return {ProductError::Unsupported, "requested product compressor is unavailable"};
            }
            const auto bound = compressor->CompressBound(static_cast<uint32_t>(plainHeader.size()));
            if (!bound || bound > MAX_HEADER_BYTES - 4) {
                return {ProductError::InvalidData, "product compressor returned an invalid bound"};
            }
            std::vector<uint8_t> compressed(bound);
            const auto           result = compressor->Compress(plainHeader, compressed, 0);
            if (!result.first || !result.second || result.second > bound || 4ULL + result.second > MAX_HEADER_BYTES) {
                return {ProductError::IOError, "product compression failed"};
            }
            flags   = ASSET_PRODUCT_FLAG_HEADER_COMPRESSED;
            codecId = static_cast<uint32_t>(checkedMethod);
            headerSection.reserve(4 + result.second);
            AppendU32LE(headerSection, static_cast<uint32_t>(plainHeader.size()));
            AppendBytes(headerSection, compressed.data(), result.second);
        } else {
            headerSection = std::move(plainHeader);
        }

        const uint64_t headerSize     = headerSection.size();
        const uint64_t headerChecksum = Fnv1a64(std::span<const uint8_t>(headerSection));
        const uint64_t bulkSize       = bulk.size();
        const uint64_t bulkChecksum   = bulk.empty() ? 0ULL : Fnv1a64(bulk);

        std::vector<uint8_t> encoded;
        encoded.resize(static_cast<size_t>(ASSET_PRODUCT_HEADER_BYTES + headerSize + bulkSize));

        uint8_t *prefix = encoded.data();
        WriteU32LE(prefix + 0, ASSET_PRODUCT_MAGIC);
        WriteU32LE(prefix + 4, ASSET_PRODUCT_VERSION);
        WriteU32LE(prefix + 8, flags);
        WriteU32LE(prefix + 12, codecId);
        std::memcpy(prefix + 16, uuid.data, sizeof(Uuid));
        WriteU64LE(prefix + 32, headerSize);
        WriteU64LE(prefix + 40, headerChecksum);
        WriteU64LE(prefix + 48, bulkSize);
        WriteU64LE(prefix + 56, bulkChecksum);

        std::memcpy(encoded.data() + ASSET_PRODUCT_HEADER_BYTES, headerSection.data(), static_cast<size_t>(headerSize));
        if (!bulk.empty()) {
            std::memcpy(encoded.data() + ASSET_PRODUCT_HEADER_BYTES + headerSize, bulk.data(), static_cast<size_t>(bulkSize));
        }

        out = std::move(encoded);
        return {};
    }

    ProductStatus ProductCodec::ReadPrefixAndHeader(const FilePtr          &file,
                                                    const Uuid             &expectedUuid,
                                                    AssetProductInspection &out,
                                                    uint64_t                maxHeaderBytes)
    {
        if (!file || !expectedUuid) {
            return {ProductError::InvalidData, "product file or identity is invalid"};
        }

        uint64_t fileSize = 0;
        if (!file->GetSize(fileSize) || fileSize < ASSET_PRODUCT_HEADER_BYTES) {
            return {ProductError::InvalidData, "product header is truncated"};
        }

        std::array<uint8_t, ASSET_PRODUCT_HEADER_BYTES> prefix{};
        const auto                                      prefixRead = file->ReadRange(0, ASSET_PRODUCT_HEADER_BYTES, prefix.data());
        if (!prefixRead || prefixRead.bytesRead != ASSET_PRODUCT_HEADER_BYTES) {
            return {ProductError::IOError, "failed to read product prefix"};
        }

        const uint32_t magic   = ReadU32LE(prefix.data() + 0);
        const uint32_t version = ReadU32LE(prefix.data() + 4);
        const uint32_t flags   = ReadU32LE(prefix.data() + 8);
        const uint32_t codecId = ReadU32LE(prefix.data() + 12);
        Uuid           identity;
        std::memcpy(identity.data, prefix.data() + 16, sizeof(Uuid));
        const uint64_t headerSize     = ReadU64LE(prefix.data() + 32);
        const uint64_t headerChecksum = ReadU64LE(prefix.data() + 40);
        const uint64_t bulkSize       = ReadU64LE(prefix.data() + 48);
        const uint64_t bulkChecksum   = ReadU64LE(prefix.data() + 56);

        if (magic != ASSET_PRODUCT_MAGIC || identity != expectedUuid) {
            return {ProductError::InvalidData, "product framing or identity is invalid"};
        }
        if (version != ASSET_PRODUCT_VERSION) {
            return {ProductError::Unsupported, "unsupported asset product format version"};
        }
        if ((flags & ~ASSET_PRODUCT_FLAG_HEADER_COMPRESSED) != 0) {
            return {ProductError::Unsupported, "unsupported asset product flags"};
        }
        if (headerSize == 0 || headerSize > maxHeaderBytes || headerSize > fileSize - ASSET_PRODUCT_HEADER_BYTES ||
            bulkSize != fileSize - ASSET_PRODUCT_HEADER_BYTES - headerSize || (bulkSize == 0 && bulkChecksum != 0)) {
            return {ProductError::InvalidData, "product section lengths are invalid"};
        }

        std::vector<uint8_t> headerSection(static_cast<size_t>(headerSize));
        const auto           headerRead = file->ReadRange(ASSET_PRODUCT_HEADER_BYTES, headerSize, headerSection.data());
        if (!headerRead || headerRead.bytesRead != headerSize) {
            return {ProductError::IOError, "failed to read product header section"};
        }
        if (Fnv1a64(std::span<const uint8_t>(headerSection)) != headerChecksum) {
            return {ProductError::InvalidData, "product header checksum mismatch"};
        }

        std::vector<uint8_t> plainStorage;
        std::span<const uint8_t> plainView = headerSection;
        if ((flags & ASSET_PRODUCT_FLAG_HEADER_COMPRESSED) != 0) {
            CompressionMethod method = CompressionMethod::LZ4;
            if (!IsSupportedCodecId(codecId, method)) {
                return {ProductError::Unsupported, "unknown product compression codec"};
            }
            const auto compressor = CompressionManager::Get()->AcquireCompressor(method);
            if (!compressor) {
                return {ProductError::Unsupported, "requested product compressor is unavailable"};
            }
            if (headerSection.size() < 4) {
                return {ProductError::InvalidData, "truncated compressed product header"};
            }
            const uint32_t uncompressedSize = ReadU32LE(headerSection.data());
            if (uncompressedSize == 0 || uncompressedSize > maxHeaderBytes) {
                return {ProductError::InvalidData, "invalid uncompressed product header size"};
            }
            plainStorage.resize(uncompressedSize);
            const auto compressedSlice = std::span<const uint8_t>(headerSection).subspan(4);
            const auto res             = compressor->DeCompress(compressedSlice, plainStorage, 0);
            if (!res.first || res.second != uncompressedSize) {
                return {ProductError::InvalidData, "product header decompression failed"};
            }
            plainView = plainStorage;
        } else if (codecId != 0) {
            return {ProductError::InvalidData, "uncompressed product must not declare a codec"};
        }

        SpanReader             reader{plainView, 0};
        AssetProductInspection parsed;
        uint32_t               depCount = 0;
        if (!reader.ReadString(parsed.type, MAX_TYPE_LENGTH) || parsed.type.empty() || !reader.ReadU32(depCount) || depCount > MAX_DEPENDENCIES) {
            return {ProductError::InvalidData, "product type or dependency count is invalid"};
        }

        std::unordered_set<Uuid> unique;
        unique.reserve(depCount);
        parsed.dependencies.resize(depCount);
        for (auto &dep : parsed.dependencies) {
            if (!reader.ReadBytes(dep.data, sizeof(Uuid)) || !dep || dep == expectedUuid || !unique.insert(dep).second) {
                return {ProductError::InvalidData, "product dependency identity is invalid"};
            }
        }

        uint32_t typedPayloadSize = 0;
        if (!reader.ReadU32(typedPayloadSize) || typedPayloadSize == 0 || typedPayloadSize != reader.Remaining()) {
            return {ProductError::InvalidData, "product typed header payload size is invalid"};
        }

        BinaryDataPtr payloadData = new BinaryData(typedPayloadSize);
        if (!reader.ReadBytes(payloadData->Data(), typedPayloadSize)) {
            return {ProductError::InvalidData, "product typed header payload read failed"};
        }

        parsed.payload       = new IMemoryArchive(payloadData);
        parsed.formatVersion = version;
        parsed.checksum      = headerChecksum;
        parsed.bulkChecksum  = bulkChecksum;
        parsed.bulkSize      = bulkSize;
        parsed.bulkOffset    = ASSET_PRODUCT_HEADER_BYTES + headerSize;
        out                  = std::move(parsed);
        return {};
    }

    ProductStatus ProductCodec::VerifyFullProduct(const FilePtr          &file,
                                                  const Uuid             &expectedUuid,
                                                  AssetProductInspection &out,
                                                  uint64_t                maxHeaderBytes)
    {
        AssetProductInspection inspected;
        if (const auto status = ReadPrefixAndHeader(file, expectedUuid, inspected, maxHeaderBytes); !status) {
            return status;
        }
        if (inspected.bulkSize != 0) {
            std::array<uint8_t, 65536> chunk{};
            uint64_t                   hash      = FNVOffsetBias64;
            uint64_t                   remaining = inspected.bulkSize;
            uint64_t                   cursor    = inspected.bulkOffset;
            while (remaining != 0) {
                const uint64_t count = std::min<uint64_t>(remaining, chunk.size());
                const auto     res   = file->ReadRange(cursor, count, chunk.data());
                if (!res || res.bytesRead != count) {
                    return {ProductError::IOError, "product bulk read failed"};
                }
                hash = Fnv1a64(std::span<const uint8_t>(chunk.data(), static_cast<size_t>(count)), hash);
                cursor += count;
                remaining -= count;
            }
            if (hash != inspected.bulkChecksum) {
                return {ProductError::InvalidData, "product bulk checksum mismatch"};
            }
        }
        out = std::move(inspected);
        return {};
    }

} // namespace sky
