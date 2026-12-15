#include <aurora/renderer/streaming/TextureStreamingCvars.h>

#include <core/archive/StreamArchive.h>
#include <core/console/CVar.h>
#include <core/console/CommandRegistry.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>

#include <gtest/gtest.h>
#include <sstream>

using namespace sky;
using namespace sky::aurora;

namespace {
    class TextureStreamingCvarsTest : public ::testing::Test {
    protected:
        void SetUp() override
        {
            InitTextureStreamingCvars();
        }
        void TearDown() override
        {
            ShutdownTextureStreamingCvars();
        }
    };
} // namespace

TEST_F(TextureStreamingCvarsTest, RuntimeOverridesUpdateConfigAndShutdownCleansUpSymmetrically)
{
    auto *cmds = CommandRegistry::Get();
    auto *read = cmds->FindCVar("r.TextureStreaming.ReadMiB");
    ASSERT_NE(read, nullptr);
    ASSERT_TRUE(read->SetFromString("12"));
    EXPECT_EQ(LoadTextureStreamingConfig().readBytesPerFrame, 12ull * 1024 * 1024);
    read->ResetToDefault();
    EXPECT_EQ(LoadTextureStreamingConfig().readBytesPerFrame, 8ull * 1024 * 1024);

    auto *cap = cmds->FindCVar("r.TextureStreaming.ResidentCapMiB");
    ASSERT_NE(cap, nullptr);
    ASSERT_TRUE(cap->SetFromString("384"));
    EXPECT_EQ(LoadTextureStreamingConfig().residentCapOverrideBytes, 384ull * 1024 * 1024);
    cap->ResetToDefault();
    EXPECT_EQ(LoadTextureStreamingConfig().residentCapOverrideBytes, 0u);

    // Symmetric shutdown unregisters single-owner CVars cleanly; re-init succeeds without conflicts.
    ShutdownTextureStreamingCvars();
    EXPECT_EQ(cmds->FindCVar("r.TextureStreaming.ReadMiB"), nullptr);
    InitTextureStreamingCvars();
    EXPECT_NE(cmds->FindCVar("r.TextureStreaming.ReadMiB"), nullptr);
}

TEST_F(TextureStreamingCvarsTest, EnabledGateRoundTrips)
{
    auto *enabled = CommandRegistry::Get()->FindCVar("r.TextureStreaming");
    ASSERT_NE(enabled, nullptr);
    ASSERT_TRUE(enabled->SetFromString("false"));
    EXPECT_FALSE(TextureStreamingEnabled());
    enabled->ResetToDefault();
    EXPECT_TRUE(TextureStreamingEnabled());
}

TEST_F(TextureStreamingCvarsTest, CvarOverlayPreservesUntouchedBaseConfigFields)
{
    TextureStreamingConfig base;
    base.readBytesPerFrame    = 16ull * 1024 * 1024;
    base.downgradeFrames      = 15;
    base.minResidentFrames    = 45;
    base.targetTexelsPerPixel = 1.5F;
    base.mipBias              = 0.5F;

    // Untouched CVars do not overwrite custom project base config.
    auto applied = base;
    ApplyTextureStreamingCvarOverrides(applied);
    EXPECT_EQ(applied, base);

    // Modifying one CVar overrides only that field.
    auto *read = CommandRegistry::Get()->FindCVar("r.TextureStreaming.ReadMiB");
    ASSERT_NE(read, nullptr);
    ASSERT_TRUE(read->SetFromString("24"));

    applied = base;
    ApplyTextureStreamingCvarOverrides(applied);
    EXPECT_EQ(applied.readBytesPerFrame, 24ull * 1024 * 1024);
    EXPECT_EQ(applied.downgradeFrames, 15u);
    EXPECT_EQ(applied.minResidentFrames, 45u);
    EXPECT_FLOAT_EQ(applied.targetTexelsPerPixel, 1.5F);
    EXPECT_FLOAT_EQ(applied.mipBias, 0.5F);

    // Resetting the CVar back to default restores base project config.
    read->ResetToDefault();
    applied = base;
    ApplyTextureStreamingCvarOverrides(applied);
    EXPECT_EQ(applied, base);
}

TEST(TextureStreamingReflectionTest, ConfigReflectionAndJsonRoundTrip)
{
    auto *ctx  = SerializationContext::Get();
    auto *node = ctx->FindTypeById(TypeInfo<TextureStreamingConfig>::RegisteredId());
    ASSERT_NE(node, nullptr);
    EXPECT_NE(node->members.find("readBytesPerFrame"), node->members.end());
    EXPECT_NE(node->members.find("minResidentFrames"), node->members.end());
    EXPECT_NE(node->members.find("mipBias"), node->members.end());

    TextureStreamingConfig cfg;
    cfg.residentCapOverrideBytes  = 256ull * 1024 * 1024;
    cfg.minResidentFrames         = 45;
    cfg.downgradeFrames           = 20;
    cfg.memoryQueryIntervalFrames = 300;
    cfg.mipBias                   = 0.5F;

    std::string json;
    {
        std::ostringstream oss;
        OStreamArchive     stream(oss);
        JsonOutputArchive  out(stream);
        out.SaveValueObject(cfg);
        json = oss.str();
    }
    TextureStreamingConfig restored;
    {
        std::istringstream iss(json);
        IStreamArchive     stream(iss);
        JsonInputArchive   in(stream);
        in.LoadValueObject(restored);
    }
    EXPECT_EQ(restored, cfg);
}
