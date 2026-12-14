#pragma once

#include <core/file/FileSystem.h>
#include <core/util/Uuid.h>
#include <framework/asset/AssetProduct.h>
#include <framework/compression/Compressor.h>

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace sky {

    // Stateless SPRD v2 codec: 64-byte prefix + header section + bulk section with independent checksums.
    class ProductCodec {
    public:
        static constexpr uint64_t MAX_HEADER_BYTES = 256ULL * 1024ULL * 1024ULL;
        static constexpr uint32_t MAX_TYPE_LENGTH  = 4096U;
        static constexpr uint32_t MAX_DEPENDENCIES = 4096U;

        static ProductStatus EncodePayload(const Uuid              &uuid,
                                           std::string_view         type,
                                           std::span<const Uuid>    dependencies,
                                           std::span<const uint8_t> payload,
                                           std::span<const uint8_t> bulk,
                                           bool                     compressHeader,
                                           CompressionMethod        compressionMethod,
                                           std::vector<uint8_t>    &out);

        // Reads only the 64-byte prefix + header section via positional ReadRange, validating exact file size
        // and headerChecksum without touching bulk bytes.
        static ProductStatus ReadPrefixAndHeader(const FilePtr          &file,
                                                 const Uuid             &expectedUuid,
                                                 AssetProductInspection &out,
                                                 uint64_t                maxHeaderBytes = MAX_HEADER_BYTES);

        // Performs ReadPrefixAndHeader and additionally streams and verifies bulkChecksum over the full bulk section.
        static ProductStatus VerifyFullProduct(const FilePtr          &file,
                                               const Uuid             &expectedUuid,
                                               AssetProductInspection &out,
                                               uint64_t                maxHeaderBytes = MAX_HEADER_BYTES);
    };

} // namespace sky
