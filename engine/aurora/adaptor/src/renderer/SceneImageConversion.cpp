#include <aurora/adaptor/renderer/SceneAssetSource.h>

#include <algorithm>
#include <cstring>

namespace sky::aurora {
    namespace {
        bool IsMaterialFormat(PixelFormat format)
        {
            const auto &info = GetImageFormatInfo(format);
            return info.blockSize && !info.hasDepth && !info.hasStencil &&
                   (info.isCompressed || format == PixelFormat::RGBA8_UNORM || format == PixelFormat::RGBA8_SRGB ||
                    format == PixelFormat::RGBA16_SFLOAT);
        }
        bool IsEnvironmentFormat(PixelFormat format)
        {
            return format == PixelFormat::RGBA8_UNORM || format == PixelFormat::RGBA16_SFLOAT;
        }
    } // namespace

    std::variant<RendererError, RenderResourcePayload>
    ConvertSceneImage(const Asset<Texture> &asset, RendererInfo info, SceneImageUsage usage, SceneImageResidency residency)
    {
        if (usage != SceneImageUsage::ENVIRONMENT && usage != SceneImageUsage::MATERIAL)
            return RendererError{RendererErrorCode::INVALID_ARGUMENT, "Unknown scene image usage"};
        const auto &data = asset.Data();
        if (data.type != ImageAssetType::TEXTURE_2D || data.depth != 1 || data.arrayLayers != 1 ||
            (usage == SceneImageUsage::ENVIRONMENT ? !IsEnvironmentFormat(data.format) : !IsMaterialFormat(data.format))) {
            return RendererError{.code = RendererErrorCode::UNSUPPORTED, .message = "Scene image format or dimensions are not supported"};
        }
        if (usage == SceneImageUsage::ENVIRONMENT && (residency.level != ResidencyLevel::FULL || residency.fallbackMip != 0)) {
            return RendererError{.code = RendererErrorCode::UNSUPPORTED, .message = "Environment images do not support partial residency"};
        }
        uint32_t sourceBase  = 0;
        uint32_t sourceCount = data.mipLevels;
        if (residency.level == ResidencyLevel::FALLBACK) {
            if (residency.fallbackMip == 0 || residency.fallbackMip >= data.mipLevels) {
                return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene image fallback mip is invalid"};
            }
            sourceBase  = residency.fallbackMip;
            sourceCount = data.mipLevels - sourceBase;
        } else if (residency.level != ResidencyLevel::FULL) {
            return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene image residency must be FULL or FALLBACK"};
        }
        const RenderImageLayout layout{.width       = std::max(1u, data.width >> sourceBase),
                                       .height      = std::max(1u, data.height >> sourceBase),
                                       .mipLevels   = sourceCount,
                                       .arrayLayers = data.arrayLayers,
                                       .format      = data.format};
        const auto              bytes = RenderImageByteSize(layout);
        if (!asset.GetUuid() || (info.deviceEpoch == 0u) || data.version != ImageAssetData::CURRENT_VERSION || !bytes ||
            *bytes > 64ull * 1024 * 1024 || data.dataSize > 64ull * 1024 * 1024 || data.slices.size() != data.mipLevels ||
            (!data.rawData.empty() && data.rawData.size() != data.dataSize)) {
            return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene image metadata or byte budget is invalid"};
        }
        RenderResourcePayload result;
        result.resource       = {.product      = asset.GetUuid(),
                                 .revision     = 1,
                                 .usageVariant = usage == SceneImageUsage::ENVIRONMENT ? 2u : 3u,
                                 .deviceEpoch  = info.deviceEpoch,
                                 .residency    = residency.level};
        result.format         = Name(usage == SceneImageUsage::ENVIRONMENT ? "linear-environment" : "material-image");
        result.metadata.image = layout;
        result.bytes.resize(*bytes);
        std::vector<std::pair<uint64_t, uint64_t>> ranges;
        uint64_t                                   destination = 0;
        for (uint32_t mip = sourceBase; mip < sourceBase + sourceCount; ++mip) {
            const auto     found = std::ranges::find_if(data.slices, [&](const auto &slice) { return slice.mipLevel == mip; });
            const uint64_t size  = GetImageSlicePitch(data.format, std::max(1u, data.width >> mip), std::max(1u, data.height >> mip));
            if (!size || found == data.slices.end() || (found->layer != 0u) || (found->depth != 0u) || found->size != size ||
                found->offset > data.dataSize || size > data.dataSize - found->offset ||
                std::ranges::any_of(ranges, [&](auto range) { return found->offset < range.second && range.first < found->offset + size; })) {
                return RendererError{.code    = RendererErrorCode::INVALID_ARGUMENT,
                                     .message = "Scene image mip slices are incomplete, overlapping or out of bounds"};
            }
            ranges.emplace_back(found->offset, found->offset + size);
            if (data.rawData.empty()) {
                const auto bulk = asset.ReadBulk(found->offset, size);
                if (bulk.size() != size) {
                    return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene image mip bulk read is incomplete"};
                }
                std::memcpy(result.bytes.data() + destination, bulk.data(), size);
            } else {
                std::memcpy(result.bytes.data() + destination, data.rawData.data() + found->offset, size);
            }
            destination += size;
        }
        if (usage == SceneImageUsage::ENVIRONMENT && layout.format == PixelFormat::RGBA16_SFLOAT) {
            for (size_t offset = 0; offset < result.bytes.size(); offset += sizeof(uint16_t)) {
                uint16_t value;
                std::memcpy(&value, result.bytes.data() + offset, sizeof(value));
                if ((value & 0x7c00) == 0x7c00 || (((value & 0x8000) != 0) && ((value & 0x7fff) != 0))) {
                    return RendererError{.code    = RendererErrorCode::INVALID_ARGUMENT,
                                         .message = "Environment radiance must be finite and nonnegative"};
                }
            }
        }
        return result;
    }
} // namespace sky::aurora
