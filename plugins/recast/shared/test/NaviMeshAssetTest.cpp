//
// Created on 2026/09/21.
//

#include <navigation/NaviMeshAsset.h>

#include <core/archive/MemoryStreamArchive.h>
#include <core/file/FileSystem.h>
#include <framework/serialization/BinaryArchive.h>

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <limits>
#include <vector>

using namespace sky;
using namespace sky::ai;

namespace {

    FileSystemPtr CreateTestFileSystem()
    {
        const auto dir = (std::filesystem::temp_directory_path() / "sky_navmesh_asset_test").string();
        return new NativeFileSystem(FilePath(dir));
    }

    std::vector<char> Encode(const NaviMeshData &data)
    {
        OMemoryArchive      stream;
        BinaryOutputArchive archive(stream);
        data.Save(archive);
        EXPECT_TRUE(archive.IsValid());
        return {stream.Data(), stream.Data() + stream.Size()};
    }

    void PatchUInt32(std::vector<char> &bytes, size_t offset, uint32_t value)
    {
        ASSERT_LE(offset + sizeof(value), bytes.size());
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
    }

    void ExpectRejectedPreservingOutput(const std::vector<char> &bytes)
    {
        IMemoryArchive     stream(bytes.data(), bytes.size());
        BinaryInputArchive archive(stream);
        NaviMeshData       data;
        data.tiles.push_back({1, 2, 3, {4, 5}});
        data.fullData = {6, 7};
        data.Load(archive);
        EXPECT_FALSE(archive.IsValid());
        ASSERT_EQ(data.tiles.size(), 1u);
        EXPECT_EQ(data.tiles.front().data, (std::vector<uint8_t>{4, 5}));
        EXPECT_EQ(data.fullData, (std::vector<uint8_t>{6, 7}));
    }

} // namespace

TEST(NaviMeshAssetTest, SaveLoadRoundTripTiledV2AndLegacyV1)
{
    NaviMeshData src;
    src.mode               = NaviMeshExportMode::Tiled;
    src.params.version     = NaviMeshBuildParams::CURRENT_VERSION;
    src.params.agent       = NaviAgentConfig{1.8f, 0.4f, 45.f, 0.3f};
    src.params.resolution  = NaviMeshResolution{0.3f, 0.2f, 9.9f};
    src.params.tileVoxels  = 33;
    src.params.maxTiles    = 512;
    src.params.bounds.min  = Vector3(-50.f, -10.f, -50.f);
    src.params.bounds.max  = Vector3(50.f, 10.f, 50.f);
    src.tiles.push_back(NaviMeshTilePayload{1, 2, 0, {1, 2, 3, 4}});
    src.tiles.push_back(NaviMeshTilePayload{3, 4, 1, {5, 6}});
    src.offMeshLinks.push_back(
        NaviOffMeshLink{{0.f, 0.f, 0.f}, {5.f, 1.f, 0.f}, 0.6f, true, NaviAreaType::Jump, NAVI_FLAG_JUMP, 42u});

    auto fs   = CreateTestFileSystem();
    auto file = fs->CreateOrOpenFile(FilePath("nav.bin"));
    ASSERT_NE(file, nullptr);

    {
        auto                oa = file->WriteAsArchive();
        BinaryOutputArchive archive(*oa);
        src.Save(archive);
        EXPECT_TRUE(archive.IsValid());
    }

    NaviMeshData dst;
    {
        auto               ia = file->ReadAsArchive();
        BinaryInputArchive archive(*ia);
        dst.Load(archive);
        EXPECT_TRUE(archive.IsValid());
    }

    EXPECT_EQ(dst.mode, NaviMeshExportMode::Tiled);
    EXPECT_EQ(dst.params.version, NaviMeshBuildParams::CURRENT_VERSION);
    EXPECT_EQ(dst.params.tileVoxels, 33);
    EXPECT_EQ(dst.params.maxTiles, 512u);
    EXPECT_FLOAT_EQ(dst.params.agent.radius, 0.4f);
    EXPECT_FLOAT_EQ(dst.params.resolution.cellSize, 0.3f);
    EXPECT_FLOAT_EQ(dst.params.bounds.max.x, 50.f);

    ASSERT_EQ(dst.tiles.size(), 2u);
    EXPECT_EQ(dst.tiles[0].tx, 1);
    EXPECT_EQ(dst.tiles[0].ty, 2);
    EXPECT_EQ(dst.tiles[0].layer, 0u);
    EXPECT_EQ(dst.tiles[0].data, src.tiles[0].data);
    EXPECT_EQ(dst.tiles[1].layer, 1u);
    EXPECT_EQ(dst.tiles[1].data, src.tiles[1].data);

    ASSERT_EQ(dst.offMeshLinks.size(), 1u);
    EXPECT_FLOAT_EQ(dst.offMeshLinks[0].end.x, 5.f);
    EXPECT_EQ(dst.offMeshLinks[0].area, NaviAreaType::Jump);
    EXPECT_EQ(dst.offMeshLinks[0].userId, 42u);

    // Legacy v1 payload remains readable and computes rounded tileVoxels.
    NaviMeshData legacySrc = src;
    legacySrc.params.version = NaviMeshBuildParams::VERSION_V1;
    legacySrc.offMeshLinks.clear();
    const auto legacyBytes = Encode(legacySrc);
    NaviMeshData legacyDst;
    {
        IMemoryArchive     stream(legacyBytes.data(), legacyBytes.size());
        BinaryInputArchive archive(stream);
        legacyDst.Load(archive);
        EXPECT_TRUE(archive.IsValid());
    }
    EXPECT_EQ(legacyDst.params.version, NaviMeshBuildParams::VERSION_V1);
    EXPECT_EQ(legacyDst.params.tileVoxels, 33);
    EXPECT_EQ(legacyDst.params.maxTiles, NaviDefaults::MAX_TILES);
}

TEST(NaviMeshAssetTest, SaveLoadRoundTripFull)
{
    NaviMeshData src;
    src.mode     = NaviMeshExportMode::Full;
    src.fullData = {9, 8, 7, 6, 5};

    auto fs   = CreateTestFileSystem();
    auto file = fs->CreateOrOpenFile(FilePath("nav_full.bin"));
    ASSERT_NE(file, nullptr);

    {
        auto                oa = file->WriteAsArchive();
        BinaryOutputArchive archive(*oa);
        src.Save(archive);
        EXPECT_TRUE(archive.IsValid());
    }

    NaviMeshData dst;
    {
        auto               ia = file->ReadAsArchive();
        BinaryInputArchive archive(*ia);
        dst.Load(archive);
        EXPECT_TRUE(archive.IsValid());
    }

    EXPECT_EQ(dst.mode, NaviMeshExportMode::Full);
    EXPECT_TRUE(dst.tiles.empty());
    EXPECT_EQ(dst.fullData, src.fullData);
}

TEST(NaviMeshAssetTest, RejectsDeclaredTileCountBeforeAllocation)
{
    auto         bytes           = Encode({});
    // V2 trailer after tileCount: fullData size (u32) + offMeshLinks count (u32)
    const size_t tileCountOffset = bytes.size() - sizeof(uint32_t) * 3;
    PatchUInt32(bytes, tileCountOffset, std::numeric_limits<uint32_t>::max());
    ExpectRejectedPreservingOutput(bytes);

    PatchUInt32(bytes, tileCountOffset, 1);
    ExpectRejectedPreservingOutput(bytes);
}

TEST(NaviMeshAssetTest, RejectsTilePayloadSizeBeforeAllocation)
{
    NaviMeshData data;
    data.tiles.push_back({1, 2, 3, {4, 5, 6}});
    auto         bytes             = Encode(data);
    const size_t payloadSizeOffset = bytes.size() - sizeof(uint32_t) * 3 - data.tiles.front().data.size();
    PatchUInt32(bytes, payloadSizeOffset, std::numeric_limits<uint32_t>::max());
    ExpectRejectedPreservingOutput(bytes);
}

TEST(NaviMeshAssetTest, RejectsFullPayloadSizeBeforeAllocation)
{
    NaviMeshData data;
    data.mode                      = NaviMeshExportMode::Full;
    data.fullData                  = {1, 2, 3};
    auto         bytes             = Encode(data);
    const size_t payloadSizeOffset = bytes.size() - sizeof(uint32_t) * 2 - data.fullData.size();
    PatchUInt32(bytes, payloadSizeOffset, std::numeric_limits<uint32_t>::max());
    ExpectRejectedPreservingOutput(bytes);
}

TEST(NaviMeshAssetTest, RejectsDuplicateTileLayers)
{
    NaviMeshData data;
    data.tiles.push_back({1, 2, 3, {4, 5, 6}});
    data.tiles.push_back({1, 2, 4, {7, 8}});
    auto         bytes            = Encode(data);
    const size_t firstTileOffset  = Encode({}).size() - sizeof(uint32_t) * 2;
    const size_t secondTileOffset = firstTileOffset + sizeof(uint32_t) * 4 + data.tiles.front().data.size();
    PatchUInt32(bytes, secondTileOffset + sizeof(uint32_t) * 2, data.tiles.front().layer);
    ExpectRejectedPreservingOutput(bytes);
}

TEST(NaviMeshAssetTest, RejectsTruncationWithoutLeavingPartialData)
{
    NaviMeshData data;
    data.tiles.push_back({1, 2, 3, {4, 5, 6}});
    auto bytes = Encode(data);
    bytes.pop_back();
    ExpectRejectedPreservingOutput(bytes);

    bytes.resize(sizeof(uint32_t));
    ExpectRejectedPreservingOutput(bytes);
}

TEST(NaviMeshAssetTest, RejectsEndAndOutOfRangeModeAndUnsupportedVersion)
{
    auto bytes = Encode({});
    PatchUInt32(bytes, 0, static_cast<uint32_t>(NaviMeshExportMode::END));
    ExpectRejectedPreservingOutput(bytes);

    PatchUInt32(bytes, 0, 99u);
    ExpectRejectedPreservingOutput(bytes);

    bytes = Encode({});
    PatchUInt32(bytes, sizeof(uint32_t), 3u);
    ExpectRejectedPreservingOutput(bytes);
}

TEST(NaviMeshAssetTest, SaveRejectsInvalidModeAndDuplicateTileLayers)
{
    NaviMeshData        data;
    OMemoryArchive      stream;
    BinaryOutputArchive archive(stream);
    data.mode = NaviMeshExportMode::END;
    data.Save(archive);
    EXPECT_FALSE(archive.IsValid());
    EXPECT_EQ(stream.Size(), 0u);

    data.mode = NaviMeshExportMode::Tiled;
    data.tiles.push_back({1, 2, 3, {4}});
    data.tiles.push_back({1, 2, 3, {5}});
    OMemoryArchive      duplicateStream;
    BinaryOutputArchive duplicateArchive(duplicateStream);
    data.Save(duplicateArchive);
    EXPECT_FALSE(duplicateArchive.IsValid());
    EXPECT_EQ(duplicateStream.Size(), 0u);
}
