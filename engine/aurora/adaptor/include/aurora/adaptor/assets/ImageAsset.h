//
// Aurora image asset: versioned CPU payload for aurora::Texture. Supports 2D,
// 2D array, 3D and cube maps with an explicit slice table (mip / layer / depth).
// The header (this struct, minus rawData) is resident; the pixel bytes live in the
// product bulk and are addressed by slice.offset / dataSize (see CreateTextureFromAsset).
//

#pragma once

#include <aurora/resource/Texture.h>
#include <framework/asset/Asset.h>
#include <framework/serialization/BinaryArchive.h>

#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace sky::aurora {

    enum class ImageAssetType : uint32_t {
        TEXTURE_2D = 0,
        TEXTURE_2D_ARRAY,
        TEXTURE_3D,
        TEXTURE_CUBE,
        END,
    };

    struct ImageSliceHeader {
        uint32_t offset   = 0; // byte offset into the product bulk
        uint32_t size     = 0; // byte size of the slice
        uint32_t mipLevel = 0;
        uint32_t layer    = 0; // array layer / cube face
        uint32_t depth    = 0; // z slice (3D)
    };

    struct ImageAssetData {
        static constexpr uint32_t CURRENT_VERSION = 2;

        uint32_t                      version     = CURRENT_VERSION;
        PixelFormat                   format      = PixelFormat::UNDEFINED;
        ImageAssetType                type        = ImageAssetType::TEXTURE_2D;
        uint32_t                      width       = 1;
        uint32_t                      height      = 1;
        uint32_t                      depth       = 1;
        uint32_t                      mipLevels   = 1;
        uint32_t                      arrayLayers = 1;
        std::vector<ImageSliceHeader> slices;
        uint64_t                      dataSize = 0; // total pixel bytes in the product bulk

        // Build-side scratch (not serialized): pixels produced by the cook pipeline,
        // moved into the product bulk via AssetBase::AddBulk before Save.
        std::vector<uint8_t> rawData;

        void Save(BinaryOutputArchive &ar) const
        {
            ar.SaveValue(version);
            ar.SaveValue(static_cast<uint32_t>(format));
            ar.SaveValue(static_cast<uint32_t>(type));
            ar.SaveValue(width);
            ar.SaveValue(height);
            ar.SaveValue(depth);
            ar.SaveValue(mipLevels);
            ar.SaveValue(arrayLayers);

            ar.SaveValue(static_cast<uint32_t>(slices.size()));
            for (const auto &slice : slices) {
                ar.SaveValue(slice.offset);
                ar.SaveValue(slice.size);
                ar.SaveValue(slice.mipLevel);
                ar.SaveValue(slice.layer);
                ar.SaveValue(slice.depth);
            }

            ar.SaveValue(dataSize);
        }

        void Load(BinaryInputArchive &ar)
        {
            ImageAssetData candidate;
            uint32_t       formatValue = 0, typeValue = 0, sliceCount = 0;
            ar.LoadValue(candidate.version);
            ar.LoadValue(formatValue);
            ar.LoadValue(typeValue);
            if (!ar.IsValid() || candidate.version != CURRENT_VERSION || formatValue <= uint32_t(PixelFormat::UNDEFINED) ||
                formatValue >= uint32_t(PixelFormat::MAX) || typeValue >= uint32_t(ImageAssetType::END)) {
                ar.Invalidate();
                return;
            }
            candidate.format = static_cast<PixelFormat>(formatValue);
            candidate.type   = static_cast<ImageAssetType>(typeValue);
            ar.LoadValue(candidate.width);
            ar.LoadValue(candidate.height);
            ar.LoadValue(candidate.depth);
            ar.LoadValue(candidate.mipLevels);
            ar.LoadValue(candidate.arrayLayers);
            ar.LoadValue(sliceCount);
            if (!ar.IsValid() || sliceCount > 65536) {
                ar.Invalidate();
                return;
            }
            auto      &stream = ar.GetStream().GetStream();
            const auto begin  = stream.tellg();
            stream.seekg(0, std::ios::end);
            const auto end = stream.tellg();
            stream.seekg(begin);
            if (!stream || begin < 0 || end < begin || uint64_t(end - begin) < uint64_t(sliceCount) * 5 * sizeof(uint32_t) + sizeof(uint64_t)) {
                ar.Invalidate();
                return;
            }
            candidate.slices.resize(sliceCount);
            for (auto &slice : candidate.slices) {
                ar.LoadValue(slice.offset);
                ar.LoadValue(slice.size);
                ar.LoadValue(slice.mipLevel);
                ar.LoadValue(slice.layer);
                ar.LoadValue(slice.depth);
            }
            ar.LoadValue(candidate.dataSize);
            if (ar.IsValid())
                *this = std::move(candidate);
        }

        void clear()
        {
            format      = PixelFormat::UNDEFINED;
            type        = ImageAssetType::TEXTURE_2D;
            width       = 1;
            height      = 1;
            depth       = 1;
            mipLevels   = 1;
            arrayLayers = 1;
            slices.clear();
            dataSize = 0;
            rawData.clear();
        }
    };

} // namespace sky::aurora

namespace sky {

    template <>
    struct AssetTraits<sky::aurora::Texture> {
        using DataType                                   = sky::aurora::ImageAssetData;
        static constexpr std::string_view ASSET_TYPE     = "AuroraTexture";
        static constexpr SerializeType    SERIALIZE_TYPE = SerializeType::BIN;
        static ProductStatus              ValidateTransient(const DataType &, std::span<const uint8_t>, std::vector<AssetProductReference> &);
        static ProductStatus              ValidateTransientMetadata(const DataType &, uint64_t bulkSize, std::vector<AssetProductReference> &);
    };

} // namespace sky
