//
// Texture resource tests: compile + metadata of the texture types, the atlas
// packer, and device-backed create/upload smoke.
//

#include <aurora/resource/Texture.h>
#include <aurora/resource/TextureAtlas.h>

#include "AuroraTestHelper.h"

#include <gtest/gtest.h>

using namespace sky::aurora;
using namespace sky::aurora::test;

TEST_F(AuroraVulkanTest, TextureLazyCreateAndUpload)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    Texture2D tex;
    ASSERT_TRUE(tex.Init(device, PixelFormat::RGBA8_UNORM, {16, 16}));
    EXPECT_FALSE(tex.IsCreated());
    EXPECT_EQ(tex.GetImage(), nullptr);

    std::vector<uint8_t> data(16 * 16 * 4, 0x42);
    ASSERT_TRUE(tex.Upload(data.data(), data.size()));

    EXPECT_TRUE(tex.IsCreated());
    EXPECT_NE(tex.GetImage(), nullptr);
    EXPECT_EQ(tex.GetMipLevels(), 1u);
    EXPECT_EQ(tex.GetFormat(), PixelFormat::RGBA8_UNORM);

    tex.WaitUploadComplete();
    EXPECT_TRUE(tex.IsUploadComplete());
}

TEST_F(AuroraVulkanTest, TextureAtlasAllocateAndUpload)
{
    auto *device = GetDevice();
    ASSERT_NE(device, nullptr);

    TextureAtlas atlas;
    ASSERT_TRUE(atlas.Init(device, PixelFormat::RGBA8_UNORM, {64, 64}));

    auto page = atlas.Allocate(16, 16);
    ASSERT_TRUE(page.first);
    EXPECT_EQ(page.second.x, 0u);
    EXPECT_EQ(page.second.y, 0u);

    std::vector<uint8_t> data(16 * 16 * 4, 0x11);
    ASSERT_TRUE(atlas.Upload(page.second, data.data(), data.size()));
    EXPECT_TRUE(atlas.IsCreated());

    atlas.SetAllocator(std::make_unique<TextureLinearAllocator>(64, 64));
    auto page2 = atlas.Allocate(16, 16);
    ASSERT_TRUE(page2.first);
    EXPECT_EQ(page2.second.x, 0u);
    EXPECT_EQ(page2.second.y, 0u);
}
