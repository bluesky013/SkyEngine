//
// ImageAssetData round-trip and version-guard tests (2D / 2D array / 3D / cube).
//

#include <aurora/adaptor/assets/ImageAsset.h>

#include <core/archive/MemoryStreamArchive.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/BinaryArchive.h>

#include <array>
#include <cstring>
#include <limits>

#include <gtest/gtest.h>

using namespace sky;

namespace {

    void RoundTrip(const aurora::ImageAssetData &in, aurora::ImageAssetData &out)
    {
        OMemoryArchive      outArchive;
        BinaryOutputArchive writer(outArchive);
        in.Save(writer);

        IMemoryArchive     inArchive(outArchive.Data(), outArchive.Size());
        BinaryInputArchive reader(inArchive);
        out.Load(reader);
    }

    aurora::ImageAssetData MakeData(aurora::ImageAssetType type, uint32_t width, uint32_t height, uint32_t depth, uint32_t arrayLayers)
    {
        aurora::ImageAssetData data;
        data.format      = aurora::PixelFormat::RGBA8_UNORM;
        data.type        = type;
        data.width       = width;
        data.height      = height;
        data.depth       = depth;
        data.mipLevels   = 1;
        data.arrayLayers = arrayLayers;

        aurora::ImageSliceHeader slice;
        slice.offset = 0;
        slice.size   = 16;
        data.slices.push_back(slice);
        data.dataSize          = 16;
        data.fallbackMip       = 1;
        data.fallbackBytes     = 4;
        data.streamingPriority = 192;
        data.alwaysResident    = true;
        data.mipBias           = -0.5F;
        return data;
    }

} // namespace

TEST(ImageAssetTest, RoundTrip2D)
{
    const auto in = MakeData(aurora::ImageAssetType::TEXTURE_2D, 4, 4, 1, 1);

    aurora::ImageAssetData out;
    RoundTrip(in, out);

    EXPECT_EQ(out.version, aurora::ImageAssetData::CURRENT_VERSION);
    EXPECT_EQ(out.type, aurora::ImageAssetType::TEXTURE_2D);
    EXPECT_EQ(out.format, aurora::PixelFormat::RGBA8_UNORM);
    EXPECT_EQ(out.width, 4u);
    EXPECT_EQ(out.height, 4u);
    EXPECT_EQ(out.arrayLayers, 1u);
    ASSERT_EQ(out.slices.size(), 1u);
    EXPECT_EQ(out.slices[0].size, 16u);
    EXPECT_EQ(out.dataSize, in.dataSize);
    EXPECT_EQ(out.fallbackMip, in.fallbackMip);
    EXPECT_EQ(out.fallbackBytes, in.fallbackBytes);
    EXPECT_EQ(out.streamingPriority, in.streamingPriority);
    EXPECT_EQ(out.alwaysResident, in.alwaysResident);
    EXPECT_FLOAT_EQ(out.mipBias, in.mipBias);
    ASSERT_EQ(out.slices.size(), 1u);
    EXPECT_EQ(out.slices[0].offset, in.slices[0].offset);
}

TEST(ImageAssetTest, RoundTrip2DArray)
{
    const auto in = MakeData(aurora::ImageAssetType::TEXTURE_2D_ARRAY, 8, 8, 1, 4);

    aurora::ImageAssetData out;
    RoundTrip(in, out);

    EXPECT_EQ(out.type, aurora::ImageAssetType::TEXTURE_2D_ARRAY);
    EXPECT_EQ(out.arrayLayers, 4u);
    EXPECT_EQ(out.dataSize, in.dataSize);
    EXPECT_EQ(out.fallbackMip, in.fallbackMip);
    EXPECT_EQ(out.fallbackBytes, in.fallbackBytes);
    EXPECT_EQ(out.streamingPriority, in.streamingPriority);
    EXPECT_EQ(out.alwaysResident, in.alwaysResident);
    EXPECT_FLOAT_EQ(out.mipBias, in.mipBias);
    ASSERT_EQ(out.slices.size(), 1u);
    EXPECT_EQ(out.slices[0].offset, in.slices[0].offset);
}

TEST(ImageAssetTest, RoundTrip3D)
{
    const auto in = MakeData(aurora::ImageAssetType::TEXTURE_3D, 4, 4, 8, 1);

    aurora::ImageAssetData out;
    RoundTrip(in, out);

    EXPECT_EQ(out.type, aurora::ImageAssetType::TEXTURE_3D);
    EXPECT_EQ(out.depth, 8u);
    EXPECT_EQ(out.dataSize, in.dataSize);
    EXPECT_EQ(out.fallbackMip, in.fallbackMip);
    EXPECT_EQ(out.fallbackBytes, in.fallbackBytes);
    EXPECT_EQ(out.streamingPriority, in.streamingPriority);
    EXPECT_EQ(out.alwaysResident, in.alwaysResident);
    EXPECT_FLOAT_EQ(out.mipBias, in.mipBias);
    ASSERT_EQ(out.slices.size(), 1u);
    EXPECT_EQ(out.slices[0].offset, in.slices[0].offset);
}

TEST(ImageAssetTest, RoundTripCube)
{
    const auto in = MakeData(aurora::ImageAssetType::TEXTURE_CUBE, 16, 16, 1, 6);

    aurora::ImageAssetData out;
    RoundTrip(in, out);

    EXPECT_EQ(out.type, aurora::ImageAssetType::TEXTURE_CUBE);
    EXPECT_EQ(out.arrayLayers, 6u);
    EXPECT_EQ(out.dataSize, in.dataSize);
    EXPECT_EQ(out.fallbackMip, in.fallbackMip);
    EXPECT_EQ(out.fallbackBytes, in.fallbackBytes);
    EXPECT_EQ(out.streamingPriority, in.streamingPriority);
    EXPECT_EQ(out.alwaysResident, in.alwaysResident);
    EXPECT_FLOAT_EQ(out.mipBias, in.mipBias);
    ASSERT_EQ(out.slices.size(), 1u);
    EXPECT_EQ(out.slices[0].offset, in.slices[0].offset);
}

TEST(ImageAssetTest, VersionMismatchRejected)
{
    aurora::ImageAssetData in = MakeData(aurora::ImageAssetType::TEXTURE_2D, 4, 4, 1, 1);
    in.version                = aurora::ImageAssetData::CURRENT_VERSION + 1;

    aurora::ImageAssetData out;
    RoundTrip(in, out);

    // Failed decoding preserves the original output.
    EXPECT_EQ(out.format, aurora::PixelFormat::UNDEFINED);
    EXPECT_EQ(out.dataSize, 0u);
    EXPECT_TRUE(out.slices.empty());
}

TEST(ImageAssetTest, CheckedDecodeRejectsEnumsCountsAndTruncationWithoutReplacingOutput)
{
    const auto          valid = MakeData(aurora::ImageAssetType::TEXTURE_2D, 2, 2, 1, 1);
    OMemoryArchive      encoded;
    BinaryOutputArchive writer(encoded);
    valid.Save(writer);
    const std::string bytes(encoded.Data(), encoded.Size());
    const auto        reject = [&](size_t offset, uint32_t value, size_t trim = 0) {
        auto malformed = bytes;
        std::memcpy(malformed.data() + offset, &value, sizeof(value));
        malformed.resize(malformed.size() - trim);
        IMemoryArchive     input(malformed.data(), malformed.size());
        BinaryInputArchive reader(input);
        auto               output = valid;
        output.width              = 123;
        output.rawData            = {9};
        output.Load(reader);
        EXPECT_FALSE(reader.IsValid());
        EXPECT_EQ(output.width, 123U);
        EXPECT_EQ(output.rawData, std::vector<uint8_t>{9});
    };
    reject(0, aurora::ImageAssetData::CURRENT_VERSION + 1);
    reject(4, uint32_t(aurora::PixelFormat::MAX));
    reject(4, std::numeric_limits<uint32_t>::max());
    reject(8, uint32_t(aurora::ImageAssetType::END));
    reject(8, std::numeric_limits<uint32_t>::max());
    reject(32, 65537);
    reject(32, std::numeric_limits<uint32_t>::max());
    reject(32, 1, 1);
}

TEST(ImageAssetTest, CheckedTextureAdmissionValidatesCompleteSubresourcesAndPreservesFailedReferences)
{
    auto                               data = MakeData(aurora::ImageAssetType::TEXTURE_2D, 2, 2, 1, 1);
    std::vector<uint8_t>               bulk(16, 7);
    std::vector<AssetProductReference> references;
    ASSERT_TRUE(AssetTraits<aurora::Texture>::ValidateTransient(data, bulk, references));
    const auto sentinel = Uuid::Create();
    const auto reject   = [&](const aurora::ImageAssetData &invalid) {
        references = {{sentinel, "Sentinel"}};
        EXPECT_FALSE(AssetTraits<aurora::Texture>::ValidateTransient(invalid, bulk, references));
        ASSERT_EQ(references.size(), 1U);
        EXPECT_EQ(references[0].uuid, sentinel);
    };
    auto invalid     = data;
    invalid.dataSize = 15;
    reject(invalid);
    invalid                  = data;
    invalid.slices[0].offset = 1;
    reject(invalid);
    invalid                    = data;
    invalid.slices[0].mipLevel = 32;
    reject(invalid);
    invalid                 = data;
    invalid.slices[0].depth = 1;
    reject(invalid);
    invalid = data;
    invalid.slices.push_back(invalid.slices[0]);
    reject(invalid);
    invalid       = data;
    invalid.width = 4;
    reject(invalid);
    invalid           = data;
    invalid.mipLevels = 3;
    reject(invalid);
    invalid        = data;
    invalid.format = aurora::PixelFormat::D32;
    reject(invalid);
    invalid         = data;
    invalid.rawData = bulk;
    reject(invalid);
    data.format = aurora::PixelFormat::ASTC_6x6_SRGB_BLOCK;
    data.width = data.height = 6;
    ASSERT_TRUE(AssetTraits<aurora::Texture>::ValidateTransient(data, bulk, references));
    data.type        = aurora::ImageAssetType::TEXTURE_CUBE;
    data.arrayLayers = 6;
    data.dataSize    = 96;
    data.slices.clear();
    for (uint32_t face = 0; face < 6; ++face)
        data.slices.push_back({face * 16, 16, 0, face, 0});
    bulk.resize(96);
    ASSERT_TRUE(AssetTraits<aurora::Texture>::ValidateTransient(data, bulk, references));
    data.slices[5].layer = 0;
    EXPECT_FALSE(AssetTraits<aurora::Texture>::ValidateTransient(data, bulk, references));
}

TEST(ImageAssetTest, CheckedReadyTextureClonesKeepIndependentMetadataAndSharedSealedPixels)
{
    AssetManager manager;
    manager.RegisterAssetHandler<aurora::Texture>();
    const auto fresh = std::static_pointer_cast<Asset<aurora::Texture>>(manager.CreateBuildAsset(Uuid::Create(), Name("AuroraTexture")));
    fresh->Data()    = MakeData(aurora::ImageAssetType::TEXTURE_2D, 2, 2, 1, 1);
    const std::vector<uint8_t> pixels(16, 19);
    fresh->AddBulk(pixels.data(), pixels.size());
    std::shared_ptr<const ImmutableAssetBulk> sealed;
    ASSERT_TRUE(manager.SealTransientBulk(fresh, sealed));
    const auto prepared = std::static_pointer_cast<Asset<aurora::Texture>>(manager.CreateBuildAsset(fresh->GetUuid(), Name("AuroraTexture")));
    prepared->Data()    = fresh->Data();
    ASSERT_TRUE(prepared->SetImmutableBulk(sealed));
    std::vector<AssetPtr>         first, second;
    const std::array<AssetPtr, 1> batch{prepared};
    ASSERT_TRUE(manager.AdmitTransientProducts(batch, first));
    AssetPtr clone;
    ASSERT_TRUE(manager.CloneBuildAsset(first[0], fresh->GetUuid(), clone));
    ASSERT_TRUE(manager.AdmitTransientProducts(std::span(&clone, 1), second));
    EXPECT_NE(first[0], second[0]);
    EXPECT_EQ(first[0]->GetImmutableBulk(), second[0]->GetImmutableBulk());
    EXPECT_EQ(second[0]->ReadBulk(0, pixels.size()), pixels);
    ASSERT_EQ(second[0]->GetType(), Name("AuroraTexture"));
    std::static_pointer_cast<Asset<aurora::Texture>>(second[0])->Data().width = 1;
    EXPECT_EQ(std::static_pointer_cast<Asset<aurora::Texture>>(first[0])->Data().width, 2U);
}
