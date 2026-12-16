//
// Aurora image builder (see AuroraImageBuilder.h).
//

#include <aurora/cook/image/AuroraImageBuilder.h>

#include <aurora/adaptor/assets/ImageAsset.h>
#include <aurora/cook/image/ImageAssetWriter.h>
#include <aurora/cook/image/ImageCompressor.h>
#include <aurora/cook/image/ImageConverter.h>
#include <aurora/cook/image/ImageCookSettings.h>
#include <aurora/cook/image/ImageMipGen.h>
#include <aurora/cook/image/ImageResizer.h>
#include <aurora/cook/image/ImageSource.h>

#include <framework/asset/AssetManager.h>
#include <framework/serialization/JsonArchive.h>

#include <core/logger/Logger.h>
#include <aurora/renderer/RenderResourceTypes.h>
#include <core/platform/Platform.h>
#include <core/type/TypeInfo.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

static const char *TAG = "AuroraImageBuilder";

namespace sky::aurora {

    namespace {

        // Move the build-scratch pixels into the product bulk (header keeps only the
        // slice table + dataSize). Must run on every SaveAsset path.
        void CommitImageBulk(Asset<Texture> &asset)
        {
            auto &data    = asset.Data();
            data.dataSize = data.rawData.size();
            const auto fallback = ComputeImageFallback(data);
            data.fallbackMip   = fallback.mipLevel;
            data.fallbackBytes = fallback.bytes;
            if (!data.rawData.empty()) {
                asset.AddBulk(data.rawData.data(), data.rawData.size());
                data.rawData.clear();
            }
        }

        bool DetectAlpha(const cook::ImageObject &image)
        {
            if (image.mips.empty() || image.pixelSize != 4) {
                return false;
            }
            const auto    &mip   = image.mips[0];
            const uint8_t *data  = mip.data.get();
            const uint32_t count = mip.width * mip.height;
            for (uint32_t i = 0; i < count; ++i) {
                if (data[i * 4 + 3] != 255) {
                    return true;
                }
            }
            return false;
        }

    } // namespace

    std::string_view AuroraImageBuilder::QueryType(const std::string &) const
    {
        return AssetTraits<Texture>::ASSET_TYPE;
    }

    namespace {

        const char *EncodeName(cook::ImageEncode encode)
        {
            switch (encode) {
            case cook::ImageEncode::BC7: return "BC7";
            case cook::ImageEncode::ASTC: return "ASTC";
            default: return "NONE";
            }
        }

        const char *QualityName(cook::Quality quality)
        {
            switch (quality) {
            case cook::Quality::ULTRA_FAST: return "ultra_fast";
            case cook::Quality::VERY_FAST: return "very_fast";
            case cook::Quality::FAST: return "fast";
            case cook::Quality::BASIC: return "basic";
            case cook::Quality::SLOW: return "slow";
            }
            return "fast";
        }

        std::vector<std::pair<std::string, std::string>> FormatSettings(const cook::ImageBuildConfig &config, const std::string &resolvedKey)
        {
            std::vector<std::pair<std::string, std::string>> out;
            out.emplace_back("bundle", resolvedKey);
            out.emplace_back("encode", EncodeName(config.encode));
            out.emplace_back("srgb", config.srgb ? "true" : "false");
            out.emplace_back("quality", QualityName(config.quality));
            out.emplace_back("astcBlock", std::to_string(config.astcBlock));
            out.emplace_back("maxSize", config.maxSize == 0 ? std::string("unlimited") : std::to_string(config.maxSize));
            out.emplace_back("generateMip", config.generateMip ? "true" : "false");
            return out;
        }

    } // namespace

    std::vector<std::pair<std::string, std::string>> AuroraImageBuilder::DescribeSettings(const ProductBundleKey &bundle) const
    {
        std::string                   resolvedKey;
        const cook::ImageBuildConfig *config = presets.Resolve(bundle, resolvedKey);
        if (config == nullptr) {
            return {};
        }
        return FormatSettings(*config, resolvedKey);
    }

    std::vector<std::pair<std::string, std::string>> AuroraImageBuilder::DescribeSettings(const ProductBundleKey      &bundle,
                                                                                          const BuildSettingsOverride &override) const
    {
        std::string                   resolvedKey;
        const cook::ImageBuildConfig *resolved = presets.Resolve(bundle, resolvedKey);
        if (resolved == nullptr) {
            return {};
        }
        cook::ImageBuildConfig config = *resolved;
        config.ApplyOverride(override);
        return FormatSettings(config, resolvedKey);
    }

    namespace {

        // Uppercase token matching ImageBuildConfig::ParseQuality().
        const char *QualityToken(cook::Quality quality)
        {
            switch (quality) {
            case cook::Quality::ULTRA_FAST: return "ULTRA_FAST";
            case cook::Quality::VERY_FAST: return "VERY_FAST";
            case cook::Quality::FAST: return "FAST";
            case cook::Quality::BASIC: return "BASIC";
            case cook::Quality::SLOW: return "SLOW";
            }
            return "FAST";
        }

    } // namespace

    AuroraImageBuilder::AuroraImageBuilder() = default;

    const TypeInfoRT *AuroraImageBuilder::GetSettingsType() const
    {
        return TypeInfoObj<cook::ImageCookSettings>::Get()->RtInfo();
    }

    Any AuroraImageBuilder::MakeSettings(const ProductBundleKey &bundle, const BuildSettingsOverride &override) const
    {
        std::string                   resolvedKey;
        const cook::ImageBuildConfig *resolved = presets.Resolve(bundle, resolvedKey);
        if (resolved == nullptr) {
            return Any{};
        }
        cook::ImageBuildConfig config = *resolved;
        config.ApplyOverride(override);

        cook::ImageCookSettings settings;
        settings.encode      = config.encode;
        settings.srgb        = config.srgb;
        settings.quality     = config.quality;
        settings.block       = config.astcBlock;
        settings.maxSize     = config.maxSize;
        settings.generateMip = config.generateMip;
        return Any(settings);
    }

    BuildSettingsOverride AuroraImageBuilder::DiffSettings(const ProductBundleKey &bundle, const Any &edited) const
    {
        BuildSettingsOverride out;

        std::string                   resolvedKey;
        const cook::ImageBuildConfig *preset = presets.Resolve(bundle, resolvedKey);
        const auto                   *values = edited.GetAsConst<cook::ImageCookSettings>();
        if (preset == nullptr || values == nullptr) {
            return out;
        }

        if (values->encode != preset->encode) {
            out["encode"] = EncodeName(values->encode);
        }
        if (values->srgb != preset->srgb) {
            out["srgb"] = values->srgb ? "true" : "false";
        }
        if (values->quality != preset->quality) {
            out["quality"] = QualityToken(values->quality);
        }
        if (values->block != preset->astcBlock) {
            out["block"] = std::to_string(values->block);
        }
        if (values->maxSize != preset->maxSize) {
            out["maxSize"] = std::to_string(values->maxSize);
        }
        if (values->generateMip != preset->generateMip) {
            out["generateMip"] = values->generateMip ? "true" : "false";
        }
        return out;
    }

    void AuroraImageBuilder::LoadConfig(const FileSystemPtr &cfg)
    {
        if (cfg == nullptr) {
            return;
        }
        auto file = cfg->OpenFile(FilePath("image_build_presets.json"));
        if (!file) {
            LOG_W(TAG, "image_build_presets.json not found; using fallback config");
            return;
        }

        auto             archive = file->ReadAsArchive();
        JsonInputArchive json(*archive);
        presets.LoadJson(json);
        LOG_I(TAG, "loaded %u image build bundles (default '%s')", static_cast<uint32_t>(presets.bundles.size()), presets.defaultBundle.c_str());
    }

    namespace {

        void ResizeToLimit(const cook::ImageObjectPtr &image, uint32_t maxSize)
        {
            if (maxSize == 0) {
                return;
            }
            const uint32_t              beforeW = image->width;
            const uint32_t              beforeH = image->height;
            cook::ImageResizer::Payload resize;
            resize.image     = image;
            resize.maxWidth  = maxSize;
            resize.maxHeight = maxSize;
            cook::ImageResizer(resize).DoWork();
            LOG_I(TAG, "  resize: %ux%u -> %ux%u (max %u)", beforeW, beforeH, image->width, image->height, maxSize);
        }

        cook::ImageObjectPtr GenerateMipChain(const cook::ImageObjectPtr &image, bool srgb)
        {
            auto linear   = cook::ImageObject::CreateImage2D(image->width, image->height, image->format);
            linear->depth = image->depth;
            linear->FillMip0();

            cook::ImageConverter::Payload toLinear;
            toLinear.src   = image;
            toLinear.dst   = linear;
            toLinear.gamma = srgb ? 2.2f : 1.f;
            cook::ImageConverter(toLinear).DoWork();

            cook::ImageMipGen::Payload mipGen;
            mipGen.image = linear;
            mipGen.type  = cook::MipGenType::Kaiser;
            cook::ImageMipGen(mipGen).DoWork();

            auto                          finalImage = cook::ImageObject::CreateFromImage(linear);
            cook::ImageConverter::Payload toSrgb;
            toSrgb.src   = linear;
            toSrgb.dst   = finalImage;
            toSrgb.gamma = srgb ? 1.f / 2.2f : 1.f;
            cook::ImageConverter(toSrgb).DoWork();

            LOG_I(TAG, "  mipgen: %u levels (%ux%u)", static_cast<uint32_t>(finalImage->mips.size()), finalImage->width, finalImage->height);
            return finalImage;
        }

        bool CompressAndEmit(const cook::ImageObjectPtr   &image,
                             const cook::ImageBuildConfig &config,
                             ImageAssetType                assetType,
                             ImageAssetData               &out,
                             std::string                  &error)
        {
            const PixelFormat pixelFormat = cook::ResolveImageFormat(config);
            const bool        isLdr8      = image->format == PixelFormat::RGBA8_UNORM || image->format == PixelFormat::RGBA8_SRGB;
            if (config.IsCompressed() && assetType == ImageAssetType::TEXTURE_2D && isLdr8) {
                const bool hasAlpha   = DetectAlpha(*image);
                auto       compressed = cook::CompressedImage::CreateFromImageObject(image, pixelFormat);
                for (uint32_t mip = 0; mip < image->mips.size(); ++mip) {
                    cook::ImageCompressor::Payload compress;
                    compress.image      = image;
                    compress.compressed = compressed;
                    compress.config     = config;
                    compress.mip        = mip;
                    compress.hasAlpha   = hasAlpha;
                    cook::ImageCompressor worker(compress);
                    worker.DoWork();
                    if (!worker.HasSucceeded()) {
                        error = worker.GetError().empty() ? "image block compression failed" : worker.GetError();
                        return false;
                    }
                }
                LOG_I(TAG, "  compress: format=%u mips=%u alpha=%d", static_cast<uint32_t>(pixelFormat), static_cast<uint32_t>(image->mips.size()),
                      hasAlpha ? 1 : 0);
                cook::WriteImageAsset(*compressed, assetType, out);
            } else {
                if (config.IsCompressed() && !isLdr8) {
                    LOG_I(TAG, "  HDR/non-RGBA8 source preserves uncompressed format=%u", static_cast<uint32_t>(image->format));
                } else {
                    LOG_I(TAG, "  emit uncompressed: format=%u mips=%u", static_cast<uint32_t>(pixelFormat), static_cast<uint32_t>(image->mips.size()));
                }
                cook::WriteImageAsset(*image, assetType, out);
                if (isLdr8 && (pixelFormat == PixelFormat::RGBA8_UNORM || pixelFormat == PixelFormat::RGBA8_SRGB))
                    out.format = pixelFormat;
            }
            return true;
        }

    } // namespace

    void AuroraImageBuilder::Request(const AssetBuildRequest &request, AssetBuildResult &result)
    {
        result.retCode = AssetBuildRetCode::FAILED;

        std::string                   bundleKey;
        const std::string            &resolveKey = request.bundle.empty() ? request.target : request.bundle;
        const cook::ImageBuildConfig *resolved   = presets.Resolve(resolveKey, bundleKey);
        if (resolved == nullptr) {
            LOG_E(TAG, "no image build config for bundle '%s'", resolveKey.c_str());
            result.error = "no image build config for bundle '" + resolveKey + "'";
            return;
        }

        // Overlay the per-asset sparse override on the bundle preset (unset keys keep the preset).
        cook::ImageBuildConfig config = *resolved;
        config.ApplyOverride(request.settings);

        LOG_I(TAG, "cook texture '%s': target='%s' bundle='%s' overrides=%u", request.assetInfo->path.GetStr().c_str(), request.target.c_str(),
              bundleKey.c_str(), static_cast<uint32_t>(request.settings.size()));
        LOG_I(TAG, "  config: encode=%s srgb=%d quality=%s block=%u maxSize=%u generateMip=%d", EncodeName(config.encode), config.srgb ? 1 : 0,
              QualityName(config.quality), config.astcBlock, config.maxSize, config.generateMip ? 1 : 0);

        std::vector<uint8_t> bytes;
        if (request.file == nullptr) {
            LOG_E(TAG, "no source file for %s", request.assetInfo->path.GetStr().c_str());
            result.error = "no source file";
            return;
        }
        if (!request.file->ReadBin(bytes) || bytes.empty()) {
            LOG_E(TAG, "failed to read source %s", request.assetInfo->path.GetStr().c_str());
            result.error = "failed to read source";
            return;
        }

        auto *manager = AssetManager::Get();
        auto  asset   = std::static_pointer_cast<Asset<Texture>>(
            manager->CreateBuildAsset(request.assetInfo->uuid, Name(AssetTraits<Texture>::ASSET_TYPE.data())));
        if (!asset) {
            LOG_E(TAG, "failed to create texture asset %s", request.assetInfo->uuid.ToString().c_str());
            result.error = "failed to create texture asset";
            return;
        }

        const std::string &ext       = request.assetInfo->ext;
        auto              &imageData = asset->Data();

        // 1) Source decode.
        cook::CookImageSource source;
        if (ext == ".ktx") {
            if (!cook::LoadKtx(bytes, source)) {
                LOG_E(TAG, "ktx decode failed: %s", request.assetInfo->path.GetStr().c_str());
                result.error = "ktx decode failed";
                return;
            }
            LOG_I(TAG, "  decode ktx: precompressed=%d bytes=%u", source.precompressed ? 1 : 0, static_cast<uint32_t>(bytes.size()));
        } else {
            auto image = cook::LoadStbImage(bytes, ext == ".hdr");
            if (!image) {
                LOG_E(TAG, "image decode failed: %s", request.assetInfo->path.GetStr().c_str());
                result.error = "image decode failed";
                return;
            }
            source.image     = image;
            source.assetType = ImageAssetType::TEXTURE_2D;
            LOG_I(TAG, "  decode '%s': %ux%u", ext.c_str(), image->width, image->height);
        }

        // 2) Already block compressed (KTX with BC/ASTC payload): pass through.
        if (source.precompressed) {
            imageData = source.asset;
            CommitImageBulk(*asset);
            if (const auto saved = manager->SaveAsset(asset, bundleKey, request.publication); !saved) {
                result.error = saved.Describe();
                return;
            }
            result.retCode = AssetBuildRetCode::SUCCESS;
            return;
        }

        cook::ImageObjectPtr image     = source.image;
        const ImageAssetType assetType = source.assetType;

#if !defined(SKY_COOK_HAS_ISPC_TEXCOMP)
        const bool isLdr8 = image->format == PixelFormat::RGBA8_UNORM || image->format == PixelFormat::RGBA8_SRGB;
        if (isLdr8 && config.IsCompressed() && config.encode == cook::ImageEncode::BC7 && assetType == ImageAssetType::TEXTURE_2D) {
            LOG_E(TAG, "BC7 compression is unavailable on this platform; use ASTC");
            result.error = "BC7 compression is unavailable on this platform; use ASTC";
            return;
        }
#endif

        // 3) Limit resolution, (4) generate the mip chain, (5) compress / emit.
        ResizeToLimit(image, config.maxSize);
        if (config.generateMip) {
            image = GenerateMipChain(image, config.srgb);
        }
        if (!CompressAndEmit(image, config, assetType, imageData, result.error)) {
            return;
        }

        CommitImageBulk(*asset);
        if (const auto saved = manager->SaveAsset(asset, bundleKey, request.publication); !saved) {
            result.error = saved.Describe();
            return;
        }
        result.retCode = AssetBuildRetCode::SUCCESS;
        LOG_I(TAG, "  saved texture '%s' bundle='%s'", request.assetInfo->path.GetStr().c_str(), bundleKey.c_str());
    }

} // namespace sky::aurora
