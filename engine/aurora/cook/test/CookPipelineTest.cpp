//
// Cook pipeline tests: KTX parsing, block compression sizing, ImageAssetData
// output mapping and build-preset bundle resolution.
//

#include <aurora/adaptor/assets/ImageAsset.h>
#include <aurora/cook/image/AuroraImageBuilder.h>
#include <aurora/cook/image/ImageAssetWriter.h>
#include <aurora/cook/image/ImageBuildConfig.h>
#include <aurora/cook/image/ImageCompressor.h>
#include <aurora/cook/image/ImageCookSettings.h>
#include <aurora/cook/image/ImageSource.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/SerializationContext.h>

#include <core/archive/MemoryStreamArchive.h>
#include <core/file/FileSystem.h>
#include <framework/serialization/JsonArchive.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace sky;
using namespace sky::aurora;
using namespace sky::aurora::cook;

namespace {

    void Put32(std::vector<uint8_t> &bytes, size_t offset, uint32_t value)
    {
        std::memcpy(bytes.data() + offset, &value, 4);
    }

    void Put64(std::vector<uint8_t> &bytes, size_t offset, uint64_t value)
    {
        std::memcpy(bytes.data() + offset, &value, 8);
    }

    const uint8_t KTX1_ID[12] = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x31, 0x31, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
    const uint8_t KTX2_ID[12] = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};

    std::vector<uint8_t> MakeKtx1()
    {
        std::vector<uint8_t> bytes(64 + 4 + 16, 0);
        std::memcpy(bytes.data(), KTX1_ID, 12);
        Put32(bytes, 12, 0x04030201);
        Put32(bytes, 16, 0x1401); // GL_UNSIGNED_BYTE
        Put32(bytes, 20, 1);
        Put32(bytes, 24, 0x1908); // GL_RGBA
        Put32(bytes, 28, 0x8058); // GL_RGBA8
        Put32(bytes, 32, 0x1908);
        Put32(bytes, 36, 2);
        Put32(bytes, 40, 2);
        Put32(bytes, 52, 1); // faces
        Put32(bytes, 56, 1); // mips
        Put32(bytes, 64, 16);
        for (uint32_t i = 0; i < 16; ++i) {
            bytes[68 + i] = static_cast<uint8_t>(i * 10);
        }
        return bytes;
    }

    std::vector<uint8_t> MakeKtx2(uint32_t superCompression)
    {
        std::vector<uint8_t> bytes(80 + 24 + 16, 0);
        std::memcpy(bytes.data(), KTX2_ID, 12);
        Put32(bytes, 12, 37); // VK_FORMAT_R8G8B8A8_UNORM
        Put32(bytes, 16, 1);
        Put32(bytes, 20, 2);
        Put32(bytes, 24, 2);
        Put32(bytes, 28, 1);
        Put32(bytes, 32, 1); // layerCount
        Put32(bytes, 36, 1); // faceCount
        Put32(bytes, 40, 1); // levelCount
        Put32(bytes, 44, superCompression);

        Put64(bytes, 80, 104); // level 0 byteOffset
        Put64(bytes, 88, 16);  // level 0 byteLength
        for (uint32_t i = 0; i < 16; ++i) {
            bytes[104 + i] = static_cast<uint8_t>(i);
        }
        return bytes;
    }

    std::vector<uint8_t> FullMipPixels(uint32_t level)
    {
        const uint32_t       width  = std::max(1u, 256u >> level);
        const uint32_t       height = std::max(1u, 128u >> level);
        std::vector<uint8_t> pixels(width * height * 4);
        for (size_t i = 0; i < pixels.size(); ++i)
            pixels[i] = static_cast<uint8_t>((level * 31 + i * 13) % 251 + 1);
        return pixels;
    }

    std::vector<uint8_t> MakeFullMipKtx1()
    {
        auto bytes = MakeKtx1();
        bytes.resize(64);
        Put32(bytes, 36, 256);
        Put32(bytes, 40, 128);
        Put32(bytes, 56, 9);
        for (uint32_t level = 0; level < 9; ++level) {
            const auto pixels = FullMipPixels(level);
            const auto offset = bytes.size();
            bytes.resize(offset + 4 + pixels.size());
            Put32(bytes, offset, static_cast<uint32_t>(pixels.size()));
            std::copy(pixels.begin(), pixels.end(), bytes.begin() + offset + 4);
        }
        return bytes;
    }

    std::vector<uint8_t> MakeFullMipKtx2()
    {
        constexpr uint32_t dfdOffset = 80 + 9 * 24;
        constexpr uint32_t dfdSize   = 92;
        auto               bytes     = MakeKtx2(0);
        bytes.resize(dfdOffset + dfdSize, 0);
        Put32(bytes, 20, 256);
        Put32(bytes, 24, 128);
        Put32(bytes, 28, 0);
        Put32(bytes, 32, 0);
        Put32(bytes, 40, 9);
        Put32(bytes, 48, dfdOffset);
        Put32(bytes, 52, dfdSize);
        std::fill(bytes.begin() + 80, bytes.end(), 0);
        Put32(bytes, dfdOffset, dfdSize);
        Put32(bytes, dfdOffset + 8, (88u << 16) | 2u);
        bytes[dfdOffset + 12] = 1;
        bytes[dfdOffset + 13] = 1;
        bytes[dfdOffset + 14] = 1;
        bytes[dfdOffset + 20] = 4;
        for (uint32_t channel = 0; channel < 4; ++channel) {
            const auto offset = dfdOffset + 28 + channel * 16;
            Put32(bytes, offset, channel * 8 | (7u << 16) | ((channel == 3 ? 15u : channel) << 24));
            Put32(bytes, offset + 12, 255);
        }
        // KTX2 stores the smallest mip first; the level index supplies logical order.
        for (uint32_t reverse = 0; reverse < 9; ++reverse) {
            const auto level  = 8 - reverse;
            const auto pixels = FullMipPixels(level);
            const auto offset = bytes.size();
            Put64(bytes, 80 + level * 24, offset);
            Put64(bytes, 88 + level * 24, pixels.size());
            Put64(bytes, 96 + level * 24, pixels.size());
            bytes.insert(bytes.end(), pixels.begin(), pixels.end());
        }
        return bytes;
    }

    void VerifyFullMipEnvironment(const std::vector<uint8_t> &bytes)
    {
        CookImageSource source;
        ASSERT_TRUE(LoadKtx(bytes, source));
        ASSERT_FALSE(source.precompressed);
        ASSERT_NE(source.image, nullptr);
        ASSERT_EQ(source.image->mips.size(), 9u);
        EXPECT_EQ(source.assetType, ImageAssetType::TEXTURE_2D);
        std::vector<uint8_t> expected;
        for (uint32_t level = 0; level < 9; ++level) {
            SCOPED_TRACE(level);
            const auto  pixels = FullMipPixels(level);
            const auto &mip    = source.image->mips[level];
            ASSERT_EQ(mip.width, std::max(1u, 256u >> level));
            ASSERT_EQ(mip.height, std::max(1u, 128u >> level));
            ASSERT_EQ(mip.dataLength, pixels.size());
            ASSERT_NE(mip.data, nullptr);
            EXPECT_TRUE(std::equal(pixels.begin(), pixels.end(), mip.data.get()));
            expected.insert(expected.end(), pixels.begin(), pixels.end());
        }
        ImageAssetData data;
        WriteImageAsset(*source.image, source.assetType, data);
        ASSERT_EQ(data.slices.size(), 9u);
        EXPECT_EQ(data.format, PixelFormat::RGBA8_UNORM);
        EXPECT_EQ(data.width, 256u);
        EXPECT_EQ(data.height, 128u);
        EXPECT_EQ(data.mipLevels, 9u);
        EXPECT_EQ(data.arrayLayers, 1u);
        uint32_t offset = 0;
        for (uint32_t level = 0; level < 9; ++level) {
            SCOPED_TRACE(level);
            const auto  pixels = FullMipPixels(level);
            const auto &slice  = data.slices[level];
            EXPECT_EQ(slice.offset, offset);
            EXPECT_EQ(slice.size, pixels.size());
            EXPECT_EQ(slice.mipLevel, level);
            EXPECT_EQ(slice.layer, 0u);
            EXPECT_EQ(slice.depth, 0u);
            offset += static_cast<uint32_t>(pixels.size());
        }
        EXPECT_EQ(data.slices.back().offset, 174760u);
        EXPECT_EQ(data.slices.back().size, 4u);
        ASSERT_EQ(data.rawData.size(), 174764u);
        EXPECT_EQ(data.rawData, expected);
    }

    ImageObjectPtr MakeRGBA8(uint32_t width, uint32_t height, uint32_t depth = 1)
    {
        auto image   = ImageObject::CreateImage2D(width, height, PixelFormat::RGBA8_UNORM);
        image->depth = depth;
        image->FillMip0();
        for (uint32_t i = 0; i < width * height * depth; ++i) {
            image->mips[0].data[i * 4 + 0] = 10;
            image->mips[0].data[i * 4 + 1] = 20;
            image->mips[0].data[i * 4 + 2] = 30;
            image->mips[0].data[i * 4 + 3] = 255;
        }
        return image;
    }

    uint32_t CompressOne(const PixelFormat format, const ImageBuildConfig &config, uint32_t width, uint32_t height)
    {
        auto image      = MakeRGBA8(width, height);
        auto compressed = CompressedImage::CreateFromImageObject(image, format);

        ImageCompressor::Payload payload;
        payload.image      = image;
        payload.compressed = compressed;
        payload.config     = config;
        payload.mip        = 0;
        payload.hasAlpha   = false;
        ImageCompressor(payload).DoWork();

        EXPECT_EQ(compressed->format, format);
        return compressed->mips[0].dataLength;
    }

} // namespace

TEST(CookSourceTest, ParseKtx1)
{
    CookImageSource source;
    ASSERT_TRUE(LoadKtx(MakeKtx1(), source));
    ASSERT_NE(source.image, nullptr);
    EXPECT_EQ(source.image->format, PixelFormat::RGBA8_UNORM);
    EXPECT_EQ(source.image->width, 2u);
    EXPECT_EQ(source.image->mips[0].data[0], 0u);
    EXPECT_EQ(source.image->mips[0].data[1], 10u);
    EXPECT_EQ(source.image->mips[0].data[4], 40u);
}

TEST(CookSourceTest, ParseKtx2)
{
    CookImageSource source;
    ASSERT_TRUE(LoadKtx(MakeKtx2(0), source));
    ASSERT_NE(source.image, nullptr);
    EXPECT_EQ(source.image->format, PixelFormat::RGBA8_UNORM);
    EXPECT_EQ(source.image->width, 2u);
}

TEST(CookSourceTest, Ktx1NonSquareFullMipChainPreservesEnvironmentBytes)
{
    VerifyFullMipEnvironment(MakeFullMipKtx1());
}

TEST(CookSourceTest, Ktx2NonSquareFullMipChainPreservesEnvironmentBytes)
{
    VerifyFullMipEnvironment(MakeFullMipKtx2());
}

TEST(CookSourceTest, RejectSupercompressedKtx2)
{
    CookImageSource source;
    EXPECT_FALSE(LoadKtx(MakeKtx2(1), source));
}

#if defined(SKY_COOK_HAS_ISPC_TEXCOMP)
TEST(CookCompressTest, Bc7BlockAlignedSize)
{
    ImageBuildConfig config;
    config.encode = ImageEncode::BC7;
    config.srgb   = true;

    // 8x8 BC7 = (8/4)*(8/4) blocks * 16 bytes = 64.
    EXPECT_EQ(CompressOne(ResolveImageFormat(config), config, 8, 8), 64u);
    EXPECT_EQ(ResolveImageFormat(config), PixelFormat::BC7_SRGB_BLOCK);
}
#endif

TEST(CookCompressTest, AstcBlockAlignedSize)
{
    ImageBuildConfig config;
    config.encode    = ImageEncode::ASTC;
    config.astcBlock = 4;
    config.srgb      = true;

    // 9x9 ASTC 4x4 -> ceil(9/4)^2 = 9 blocks * 16 bytes = 144.
    EXPECT_EQ(CompressOne(ResolveImageFormat(config), config, 9, 9), 144u);
    EXPECT_EQ(ResolveImageFormat(config), PixelFormat::ASTC_4x4_SRGB_BLOCK);
}

TEST(CookCompressTest, Astc8x8Format)
{
    ImageBuildConfig config;
    config.encode    = ImageEncode::ASTC;
    config.astcBlock = 8;
    config.srgb      = false;

    EXPECT_EQ(ResolveImageFormat(config), PixelFormat::ASTC_8x8_UNORM_BLOCK);
    // 8x8 -> 1 block * 16 bytes.
    EXPECT_EQ(CompressOne(ResolveImageFormat(config), config, 8, 8), 16u);
}

TEST(CookAssetWriterTest, Write2D)
{
    auto           image = MakeRGBA8(2, 2);
    ImageAssetData data;
    WriteImageAsset(*image, ImageAssetType::TEXTURE_2D, data);

    EXPECT_EQ(data.type, ImageAssetType::TEXTURE_2D);
    EXPECT_EQ(data.format, PixelFormat::RGBA8_UNORM);
    EXPECT_EQ(data.mipLevels, 1u);
    EXPECT_EQ(data.arrayLayers, 1u);
    ASSERT_EQ(data.slices.size(), 1u);
    EXPECT_EQ(data.slices[0].size, 16u);
    EXPECT_EQ(data.rawData.size(), 16u);
}

TEST(CookAssetWriterTest, WriteCube)
{
    auto           image = MakeRGBA8(2, 2, 6);
    ImageAssetData data;
    WriteImageAsset(*image, ImageAssetType::TEXTURE_CUBE, data);

    EXPECT_EQ(data.type, ImageAssetType::TEXTURE_CUBE);
    EXPECT_EQ(data.arrayLayers, 6u);
    ASSERT_EQ(data.slices.size(), 6u);
    EXPECT_EQ(data.slices[5].layer, 5u);
    EXPECT_EQ(data.rawData.size(), 6u * 16u);
}

#if defined(SKY_COOK_HAS_ISPC_TEXCOMP)
TEST(CookAssetWriterTest, WriteCompressed)
{
    ImageBuildConfig config;
    config.encode = ImageEncode::BC7;
    config.srgb   = false;

    auto                     image      = MakeRGBA8(8, 8);
    auto                     compressed = CompressedImage::CreateFromImageObject(image, ResolveImageFormat(config));
    ImageCompressor::Payload payload;
    payload.image      = image;
    payload.compressed = compressed;
    payload.config     = config;
    payload.mip        = 0;
    ImageCompressor(payload).DoWork();

    ImageAssetData data;
    WriteImageAsset(*compressed, ImageAssetType::TEXTURE_2D, data);
    EXPECT_EQ(data.format, PixelFormat::BC7_UNORM_BLOCK);
    ASSERT_EQ(data.slices.size(), 1u);
    EXPECT_EQ(data.slices[0].size, 64u);
}
#endif

TEST(CookConfigTest, LoadJsonAndResolve)
{
    const char *json =
        R"({"defaultBundle":"tex_pc","bundles":{"tex_pc":{"encode":"BC7","srgb":true,"maxSize":2048,"generateMip":true},"tex_mobile":{"encode":"ASTC","block":8,"srgb":true,"maxSize":1024,"generateMip":true}}})";
    std::vector<uint8_t> bytes(json, json + std::strlen(json));

    IMemoryArchive   in(bytes.data(), bytes.size());
    JsonInputArchive archive(in);

    ImageBuildPresets presets;
    presets.LoadJson(archive);

    ASSERT_EQ(presets.bundles.size(), 2u);

    std::string             key;
    const ImageBuildConfig *cfg = presets.Resolve("tex_mobile", key);
    ASSERT_NE(cfg, nullptr);
    EXPECT_EQ(key, "tex_mobile");
    EXPECT_EQ(cfg->encode, ImageEncode::ASTC);
    EXPECT_EQ(cfg->astcBlock, 8u);
    EXPECT_EQ(ResolveImageFormat(*cfg), PixelFormat::ASTC_8x8_SRGB_BLOCK);

    cfg = presets.Resolve("missing", key);
    ASSERT_NE(cfg, nullptr);
    EXPECT_EQ(key, "tex_pc");

    cfg = presets.Resolve("", key);
    ASSERT_NE(cfg, nullptr);
    EXPECT_EQ(key, "tex_pc");
}

TEST(CookConfigTest, AuroraImageBuilderDescribeSettings)
{
    namespace fs = std::filesystem;

    const fs::path dir = "aurora_img_settings_tmp";
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        std::ofstream out(dir / "image_build_presets.json");
        out << R"({"defaultBundle":"tex_pc","bundles":{"common":{"encode":"NONE"},"tex_pc":{"encode":"BC7","srgb":true,"maxSize":2048,"generateMip":true}}})";
    }

    AuroraImageBuilder  builder;
    NativeFileSystemPtr settingsFs = new NativeFileSystem(dir.string());
    builder.LoadConfig(settingsFs);

    const auto settings = builder.DescribeSettings("tex_pc");
    ASSERT_FALSE(settings.empty());
    const auto find = [&settings](const std::string &key) {
        for (const auto &[k, v] : settings) {
            if (k == key) {
                return v;
            }
        }
        return std::string{};
    };
    EXPECT_EQ(find("encode"), "BC7");
    EXPECT_EQ(find("srgb"), "true");
    EXPECT_EQ(find("maxSize"), "2048");
    EXPECT_EQ(find("generateMip"), "true");

    // Unknown bundle falls back to the default bundle's settings (non-empty).
    EXPECT_FALSE(builder.DescribeSettings("missing").empty());

    // A builder with no loaded presets reports nothing.
    AuroraImageBuilder empty;
    EXPECT_TRUE(empty.DescribeSettings("tex_pc").empty());

    fs::remove_all(dir);
}

TEST(CookConfigTest, ImageBuildConfigApplyOverride)
{
    ImageBuildConfig config;
    config.encode      = ImageEncode::ASTC;
    config.astcBlock   = 4;
    config.maxSize     = 1024;
    config.generateMip = true;

    config.ApplyOverride({{"maxSize", "512"}, {"generateMip", "false"}, {"block", "8"}, {"unknown", "x"}});

    EXPECT_EQ(config.maxSize, 512u);
    EXPECT_FALSE(config.generateMip);
    EXPECT_EQ(config.astcBlock, 8u);
    EXPECT_EQ(config.encode, ImageEncode::ASTC); // unset key keeps the preset value
}

TEST(CookConfigTest, AstcBlockResolveFormat)
{
    ImageBuildConfig config;
    config.encode = ImageEncode::ASTC;
    config.srgb   = false;

    config.astcBlock = 4;
    EXPECT_EQ(ResolveImageFormat(config), PixelFormat::ASTC_4x4_UNORM_BLOCK);
    config.astcBlock = 6;
    EXPECT_EQ(ResolveImageFormat(config), PixelFormat::ASTC_6x6_UNORM_BLOCK);
    config.astcBlock = 8;
    EXPECT_EQ(ResolveImageFormat(config), PixelFormat::ASTC_8x8_UNORM_BLOCK);

    config.srgb      = true;
    config.astcBlock = 6;
    EXPECT_EQ(ResolveImageFormat(config), PixelFormat::ASTC_6x6_SRGB_BLOCK);
}

TEST(CookConfigTest, ImageBuilderReflectedSettings)
{
    namespace fs = std::filesystem;

    const fs::path dir = "aurora_img_reflect_tmp";
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        std::ofstream out(dir / "image_build_presets.json");
        out << R"({"defaultBundle":"tex_pc","bundles":{"tex_mobile":{"encode":"ASTC","block":4,"srgb":true,"quality":"FAST","maxSize":1024,"generateMip":true}}})";
    }

    AuroraImageBuilder  builder;
    NativeFileSystemPtr settingsFs = new NativeFileSystem(dir.string());
    builder.LoadConfig(settingsFs);

    ASSERT_NE(builder.GetSettingsType(), nullptr);

    const auto preset = builder.MakeSettings("tex_mobile", {});
    ASSERT_NE(preset.Data(), nullptr);
    const auto *values = preset.GetAsConst<ImageCookSettings>();
    ASSERT_NE(values, nullptr);
    EXPECT_EQ(values->encode, ImageEncode::ASTC);
    EXPECT_EQ(values->maxSize, 1024u);

    // No difference from the preset -> empty sparse override.
    EXPECT_TRUE(builder.DiffSettings("tex_mobile", preset).empty());

    // A changed field yields only that key.
    auto edited        = *values;
    edited.maxSize     = 512;
    edited.generateMip = false;
    const auto diff    = builder.DiffSettings("tex_mobile", Any(edited));
    EXPECT_EQ(diff.at("maxSize"), "512");
    EXPECT_EQ(diff.at("generateMip"), "false");
    EXPECT_EQ(diff.size(), 2u);

    fs::remove_all(dir);
}

TEST(CookConfigTest, AuroraImageBuilderDescribeSettingsOverride)
{
    namespace fs = std::filesystem;

    const fs::path dir = "aurora_img_override_tmp";
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        std::ofstream out(dir / "image_build_presets.json");
        out << R"({"defaultBundle":"tex_pc","bundles":{"tex_mobile":{"encode":"ASTC","block":4,"srgb":true,"quality":"MEDIUM","maxSize":1024,"generateMip":true}}})";
    }

    AuroraImageBuilder  builder;
    NativeFileSystemPtr settingsFs = new NativeFileSystem(dir.string());
    builder.LoadConfig(settingsFs);

    const auto eff  = builder.DescribeSettings("tex_mobile", {{"maxSize", "512"}, {"generateMip", "false"}});
    const auto find = [&eff](const std::string &key) {
        for (const auto &[k, v] : eff) {
            if (k == key) {
                return v;
            }
        }
        return std::string{};
    };
    EXPECT_EQ(find("maxSize"), "512");
    EXPECT_EQ(find("generateMip"), "false");
    EXPECT_EQ(find("encode"), "ASTC"); // unset key keeps the preset
    EXPECT_EQ(find("astcBlock"), "4"); // unset key keeps the preset

    fs::remove_all(dir);
}

TEST(CookConfigTest, OverrideBeatsPresetAndPerBundleFormats)
{
    namespace fs = std::filesystem;

    const fs::path dir = "aurora_img_override_beats_tmp";
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        std::ofstream out(dir / "image_build_presets.json");
        out << R"({"defaultBundle":"tex_pc","bundles":{"tex_pc":{"encode":"BC7","srgb":true,"maxSize":2048,"generateMip":true},"tex_mobile":{"encode":"ASTC","block":4,"srgb":true,"maxSize":1024,"generateMip":true}}})";
    }

    AuroraImageBuilder builder;
    builder.LoadConfig(new NativeFileSystem(dir.string()));

    // Asset override wins over the preset for the keys it sets; unset keys keep the preset.
    const auto  effective = builder.MakeSettings("tex_pc", {{"encode", "ASTC"}, {"block", "6"}, {"maxSize", "512"}});
    const auto *values    = effective.GetAsConst<ImageCookSettings>();
    ASSERT_NE(values, nullptr);
    EXPECT_EQ(values->encode, ImageEncode::ASTC); // overrides the preset BC7
    EXPECT_EQ(values->block, 6u);
    EXPECT_EQ(values->maxSize, 512u);
    EXPECT_TRUE(values->generateMip); // unset -> preset

    // One source, two bundles -> BC7 and ASTC products that share the source uuid (per-bundle outputs).
    const auto  pcAny     = builder.MakeSettings("tex_pc", {});
    const auto  mobileAny = builder.MakeSettings("tex_mobile", {});
    const auto *pc        = pcAny.GetAsConst<ImageCookSettings>();
    const auto *mobile    = mobileAny.GetAsConst<ImageCookSettings>();
    ASSERT_NE(pc, nullptr);
    ASSERT_NE(mobile, nullptr);
    EXPECT_EQ(pc->encode, ImageEncode::BC7);
    EXPECT_EQ(mobile->encode, ImageEncode::ASTC);

    fs::remove_all(dir);
}

TEST(CookAssetWriterTest, BuilderKeepsColorSpaceForUncompressedProductsAndPreservesHdrFormat)
{
    const auto directory = std::filesystem::temp_directory_path() / ("sky_image_color_marker_" + Uuid::Create().ToString());
    std::filesystem::create_directories(directory);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup()
        {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    } cleanup{directory};
    NativeFileSystemPtr files = new NativeFileSystem(FilePath(directory));
    {
        std::ofstream config(directory / "image_build_presets.json");
        config << R"({"defaultBundle":"color_marker","bundles":{"color_marker":{"encode":"NONE","srgb":true,"generateMip":false}}})";
    }
    auto source = MakeKtx1();
    {
        std::ofstream output(directory / "source.ktx", std::ios::binary);
        output.write(reinterpret_cast<const char *>(source.data()), source.size());
    }
    auto *manager = AssetManager::Get();
    manager->RegisterAssetHandler<Texture>();
    manager->AddAssetProductBundle(new HashedAssetBundle(files, "color_marker"));
    AuroraImageBuilder builder;
    builder.LoadConfig(files);
    uint32_t seed = 88010;
    for (const bool mip : {false, true})
        for (const bool srgb : {false, true}) {
            AssetBuildRequest request;
            request.file            = files->OpenFile("source.ktx");
            request.assetInfo       = new AssetSourceInfo();
            request.assetInfo->uuid = Uuid::CreateWithSeed(seed++);
            request.assetInfo->path = FilePath("source.ktx");
            request.assetInfo->ext  = ".ktx";
            request.target          = "color_marker";
            request.settings        = {{"srgb", srgb ? "true" : "false"}, {"generateMip", mip ? "true" : "false"}};
            AssetBuildResult result;
            builder.Request(request, result);
            ASSERT_EQ(result.retCode, AssetBuildRetCode::SUCCESS) << result.error;
            const auto cooked = manager->LoadAsset<Texture>(request.assetInfo->uuid);
            ASSERT_TRUE(cooked);
            cooked->BlockUntilLoaded();
            ASSERT_TRUE(cooked->IsLoaded());
            EXPECT_EQ(cooked->Data().format, srgb ? PixelFormat::RGBA8_SRGB : PixelFormat::RGBA8_UNORM);
            EXPECT_EQ(cooked->Data().mipLevels, mip ? 2u : 1u);
        }
    {
        std::ofstream hdr(directory / "source.hdr", std::ios::binary);
        hdr << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 1\n";
        const char pixel[]{char(128), char(64), char(32), char(129)};
        hdr.write(pixel, 4);
    }
    AssetBuildRequest request;
    request.file            = files->OpenFile("source.hdr");
    request.assetInfo       = new AssetSourceInfo();
    request.assetInfo->uuid = Uuid::CreateWithSeed(seed);
    request.assetInfo->path = FilePath("source.hdr");
    request.assetInfo->ext  = ".hdr";
    request.target          = "color_marker";
    AssetBuildResult result;
    builder.Request(request, result);
    ASSERT_EQ(result.retCode, AssetBuildRetCode::SUCCESS) << result.error;
    const auto hdr = manager->LoadAsset<Texture>(request.assetInfo->uuid);
    ASSERT_TRUE(hdr);
    hdr->BlockUntilLoaded();
    ASSERT_TRUE(hdr->IsLoaded());
    EXPECT_EQ(hdr->Data().format, PixelFormat::RGBA32_SFLOAT);
}

#if !defined(SKY_COOK_HAS_ISPC_TEXCOMP)
TEST(CookAssetWriterTest, RejectsBc7WithoutIspcTexcomp)
{
    const auto directory = std::filesystem::temp_directory_path() / ("sky_image_bc7_reject_" + Uuid::Create().ToString());
    std::filesystem::create_directories(directory);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup()
        {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    } cleanup{directory};

    NativeFileSystemPtr files = new NativeFileSystem(FilePath(directory));
    {
        std::ofstream config(directory / "image_build_presets.json");
        config << R"({"defaultBundle":"bc7_test","bundles":{"bc7_test":{"encode":"BC7","srgb":true,"generateMip":false}}})";
    }
    const auto source = MakeKtx1();
    {
        std::ofstream output(directory / "source.ktx", std::ios::binary);
        output.write(reinterpret_cast<const char *>(source.data()), static_cast<std::streamsize>(source.size()));
    }

    auto *manager = AssetManager::Get();
    manager->RegisterAssetHandler<Texture>();
    manager->AddAssetProductBundle(new HashedAssetBundle(files, "bc7_test"));
    AuroraImageBuilder builder;
    builder.LoadConfig(files);

    AssetBuildRequest request;
    request.file            = files->OpenFile("source.ktx");
    request.assetInfo       = new AssetSourceInfo();
    request.assetInfo->uuid = Uuid::Create();
    request.assetInfo->path = FilePath("source.ktx");
    request.assetInfo->ext  = ".ktx";
    request.target          = "bc7_test";
    AssetBuildResult result;
    builder.Request(request, result);
    EXPECT_EQ(result.retCode, AssetBuildRetCode::FAILED);
    EXPECT_FALSE(result.error.empty());
}
#endif

TEST(CookAssetWriterTest, ImageBuilderPlatformDependentAndHdrSkipsLdrCompression)
{
    AuroraImageBuilder builder;
    EXPECT_TRUE(builder.IsPlatformDependent());

    std::error_code tmpEc;
    const auto      directory = std::filesystem::temp_directory_path(tmpEc) / ("sky_image_hdr_astc_" + Uuid::Create().ToString());
    ASSERT_FALSE(tmpEc);
    std::filesystem::create_directories(directory, tmpEc);
    ASSERT_FALSE(tmpEc);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup()
        {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    } cleanup{directory};

    NativeFileSystemPtr files = new NativeFileSystem(FilePath(directory));
    {
        std::ofstream config(directory / "image_build_presets.json");
        config << R"({"defaultBundle":"hdr_astc","bundles":{"hdr_astc":{"encode":"ASTC","block":4,"quality":"FAST","srgb":true,"generateMip":false},"hdr_bc7":{"encode":"BC7","quality":"FAST","srgb":true,"generateMip":false}}})";
    }
    {
        std::ofstream hdr(directory / "env.hdr", std::ios::binary);
        hdr << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 2 +X 2\n";
        for (int i = 0; i < 4; ++i) {
            const char pixel[]{char(128), char(64), char(32), char(129)};
            hdr.write(pixel, 4);
        }
    }

    auto *manager = AssetManager::Get();
    manager->RegisterAssetHandler<Texture>();
    manager->AddAssetProductBundle(new HashedAssetBundle(files, "hdr_astc"));
    manager->AddAssetProductBundle(new HashedAssetBundle(files, "hdr_bc7"));
    builder.LoadConfig(files);

    AssetBuildRequest request;
    request.file            = files->OpenFile("env.hdr");
    request.assetInfo       = new AssetSourceInfo();
    request.assetInfo->uuid = Uuid::Create();
    request.assetInfo->path = FilePath("env.hdr");
    request.assetInfo->ext  = ".hdr";
    request.target          = "windows";
    request.bundle          = "hdr_astc";
    AssetBuildResult result;
    builder.Request(request, result);
    ASSERT_EQ(result.retCode, AssetBuildRetCode::SUCCESS) << result.error;

    const auto cooked = manager->LoadAsset<Texture>(request.assetInfo->uuid);
    ASSERT_TRUE(cooked);
    cooked->BlockUntilLoaded();
    ASSERT_TRUE(cooked->IsLoaded());
    EXPECT_EQ(cooked->Data().format, PixelFormat::RGBA32_SFLOAT);

    // HDR must also succeed under a BC7 bundle preset on platforms without ISPC BC7 support.
    AssetBuildRequest bc7Request;
    bc7Request.file            = files->OpenFile("env.hdr");
    bc7Request.assetInfo       = new AssetSourceInfo();
    bc7Request.assetInfo->uuid = Uuid::Create();
    bc7Request.assetInfo->path = FilePath("env.hdr");
    bc7Request.assetInfo->ext  = ".hdr";
    bc7Request.target          = "windows";
    bc7Request.bundle          = "hdr_bc7";
    AssetBuildResult bc7Result;
    builder.Request(bc7Request, bc7Result);
    ASSERT_EQ(bc7Result.retCode, AssetBuildRetCode::SUCCESS) << bc7Result.error;
    const auto bc7Cooked = manager->LoadAsset<Texture>(bc7Request.assetInfo->uuid);
    ASSERT_TRUE(bc7Cooked);
    bc7Cooked->BlockUntilLoaded();
    ASSERT_TRUE(bc7Cooked->IsLoaded());
    EXPECT_EQ(bc7Cooked->Data().format, PixelFormat::RGBA32_SFLOAT);

    // Direct ImageCompressor call on float HDR format fails explicitly instead of emitting garbage blocks.
    auto hdrObj  = ImageObject::CreateImage2D(4, 4, PixelFormat::RGBA32_SFLOAT);
    auto compObj = CompressedImage::CreateFromImageObject(hdrObj, PixelFormat::ASTC_4x4_UNORM_BLOCK);
    ImageCompressor::Payload payload;
    payload.image             = hdrObj;
    payload.compressed        = compObj;
    payload.config.encode     = ImageEncode::ASTC;
    payload.config.astcBlock  = 4;
    payload.mip               = 0;
    ImageCompressor compressor(payload);
    compressor.DoWork();
    EXPECT_FALSE(compressor.HasSucceeded());
    EXPECT_FALSE(compressor.GetError().empty());
}

TEST(CookSourceTest, KtxParserRejectsMalformedHeadersAndOverflowingOffsets)
{
    CookImageSource existing;
    existing.asset.width = 42;

    // Truncated KTX1 (< 64 bytes).
    std::vector<uint8_t> shortKtx1 = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x31, 0x31, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 0};
    EXPECT_FALSE(LoadKtx(shortKtx1, existing));
    EXPECT_EQ(existing.asset.width, 42u);

    // KTX1 with kvBytes larger than buffer.
    auto badKv = MakeKtx1();
    const uint32_t huge = 0x7FFFFFFFu;
    std::memcpy(badKv.data() + 60, &huge, sizeof(huge));
    EXPECT_FALSE(LoadKtx(badKv, existing));
    EXPECT_EQ(existing.asset.width, 42u);

    // KTX1 with zero height.
    auto zeroH = MakeKtx1();
    const uint32_t zero = 0u;
    std::memcpy(zeroH.data() + 40, &zero, sizeof(zero));
    EXPECT_FALSE(LoadKtx(zeroH, existing));
    EXPECT_EQ(existing.asset.width, 42u);

    // KTX2 with levelCount exceeding level index table bytes.
    std::vector<uint8_t> badKtx2(80, 0);
    const uint8_t        ktx2Magic[12] = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
    std::memcpy(badKtx2.data(), ktx2Magic, 12);
    const uint32_t vkRgba8 = 37;
    const uint32_t dim     = 4;
    const uint32_t levels  = 8;
    std::memcpy(badKtx2.data() + 12, &vkRgba8, 4);
    std::memcpy(badKtx2.data() + 20, &dim, 4);
    std::memcpy(badKtx2.data() + 24, &dim, 4);
    std::memcpy(badKtx2.data() + 40, &levels, 4);
    EXPECT_FALSE(LoadKtx(badKtx2, existing));
    EXPECT_EQ(existing.asset.width, 42u);
}

TEST(CookAssetWriterTest, FallbackMetadataSelectsRebasedTail)
{
    auto image = MakeRGBA8(1024, 1024);
    for (uint32_t mip = 1; mip < 11; ++mip) {
        const uint32_t size = std::max(1u, 1024u >> mip);
        image->mips.push_back(ImageMipData::Create(size, size, 1, 4));
    }
    ImageAssetData data;
    WriteImageAsset(*image, ImageAssetType::TEXTURE_2D, data);
    data.dataSize = data.rawData.size();

    const auto fallback = ComputeImageFallback(data);
    ASSERT_GT(fallback.mipLevel, 0u);
    ASSERT_GT(fallback.bytes, 0u);
    EXPECT_LE(fallback.bytes, data.dataSize / 16);
    const RenderImageLayout layout{.width       = std::max(1u, data.width >> fallback.mipLevel),
                                   .height      = std::max(1u, data.height >> fallback.mipLevel),
                                   .mipLevels   = data.mipLevels - fallback.mipLevel,
                                   .arrayLayers = 1,
                                   .format      = data.format};
    EXPECT_EQ(RenderImageByteSize(layout), fallback.bytes);
}
