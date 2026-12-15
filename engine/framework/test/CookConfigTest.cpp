//
// Created by blues on 2026/10/2.
//

#include <gtest/gtest.h>

#include <framework/asset/CookConfig.h>

using namespace sky;

TEST(CookConfigTest, ProjectConfigAndResolution)
{
    CookConfig config;

    const std::string json = R"({
        // comments are allowed (JSONC)
        "platforms": { "windows": "pc_bc", "ios": "mobile_astc" },
        "targets": {
            "pc_bc": { "bundle": "tex_pc", "texture": { "format": "bc7", "mips": true } },
            "mobile_astc": { "bundle": "tex_mobile" }
        }
    })";

    ASSERT_TRUE(config.Parse(json));

    EXPECT_EQ(config.ResolveTargetForPlatform("windows"), "pc_bc");
    EXPECT_EQ(config.ResolveTargetForPlatform("ios"), "mobile_astc");
    EXPECT_EQ(config.ResolveTargetForPlatform("linux"), "");

    const auto *pc = config.FindTarget("pc_bc");
    ASSERT_NE(pc, nullptr);
    EXPECT_EQ(pc->bundle, "tex_pc");

    // Asset-level override wins.
    EXPECT_EQ(config.ResolveTarget(R"({"targets":["mobile_astc"]})"), "mobile_astc");

    // No preset/override -> primary bundle.
    EXPECT_EQ(config.ResolveTarget(""), "common");

    // Active platform preset applies when the asset has no override.
    config.SetActivePlatform("windows");
    EXPECT_EQ(config.ResolveTarget(R"({})"), "pc_bc");
}

TEST(CookConfigTest, BundlesAndPresets)
{
    CookConfig config;

    const std::string json = R"({
        "bundles": ["common", "tex_pc", "tex_mobile", "tex_low", "tex_hd"],
        "presets": { "windows": ["common", "tex_pc"], "ios": ["common", "tex_mobile"] },
        "distributions": { "game-normal": ["common", "tex_low"], "game-hd": ["common", "tex_hd"] }
    })";

    ASSERT_TRUE(config.Parse(json));
    EXPECT_EQ(config.GetBundles().size(), 5U);

    const auto win = config.GetPresetBundles("windows");
    ASSERT_EQ(win.size(), 2U);
    EXPECT_EQ(win[1], "tex_pc");

    EXPECT_TRUE(config.GetPresetBundles("linux").empty());

    // Two distributions on the same platform pick different bundles (normal vs HD).
    const auto normal = config.GetDistributionBundles("game-normal");
    ASSERT_EQ(normal.size(), 2U);
    EXPECT_EQ(normal[1], "tex_low");
    const auto hd = config.GetDistributionBundles("game-hd");
    ASSERT_EQ(hd.size(), 2U);
    EXPECT_EQ(hd[1], "tex_hd");
    EXPECT_TRUE(config.GetDistributionBundles("unknown").empty());
}

TEST(CookConfigTest, AssetTargetSettingsOverride)
{
    CookConfig config;

    // Sparse per-target overrides; non-scalar values and unknown targets are ignored.
    const std::string cook = R"({
        "targets": ["common", "tex_mobile"],
        "settings": {
            "tex_mobile": { "encode": "ASTC", "block": 4, "maxSize": 512, "generateMip": false, "extra": { "nested": 1 } },
            "tex_pc": { "quality": "SLOW" }
        }
    })";

    const auto targets = config.GetTargets(cook);
    ASSERT_EQ(targets.size(), 2u);

    const auto mobile = config.GetTargetSettings(cook, "tex_mobile");
    EXPECT_EQ(mobile.at("encode"), "ASTC");
    EXPECT_EQ(mobile.at("block"), "4");
    EXPECT_EQ(mobile.at("maxSize"), "512");
    EXPECT_EQ(mobile.at("generateMip"), "false");
    EXPECT_EQ(mobile.count("extra"), 0u); // non-scalar ignored

    const auto pc = config.GetTargetSettings(cook, "tex_pc");
    EXPECT_EQ(pc.at("quality"), "SLOW");

    EXPECT_TRUE(config.GetTargetSettings(cook, "unknown").empty());
    EXPECT_TRUE(config.GetTargetSettings("", "tex_mobile").empty());
}

TEST(CookConfigTest, TargetInheritanceCaseInsensitiveAndClearDistributions)
{
    CookConfig config;

    const std::string json = R"({
        "platforms": { "Android": "android", "HarmonyOS": "harmonyos" },
        "targets": {
            "android": {
                "platform": "android",
                "bundle": "tex_mobile",
                "texture": { "encode": "ASTC", "maxSize": 1024, "mips": true }
            },
            "android_hd": {
                "extends": "android",
                "platform": "android",
                "bundle": "tex_mobile_hd",
                "texture": { "maxSize": 2048 }
            },
            "harmonyos": {
                "extends": "android",
                "platform": "harmonyos",
                "bundle": "tex_mobile"
            }
        },
        "presets": { "Android": ["common", "tex_mobile"], "HarmonyOS": ["common", "tex_mobile"] },
        "distributions": { "dist-a": ["common"] }
    })";
    ASSERT_TRUE(config.Parse(json));

    EXPECT_EQ(config.ResolveTargetForPlatform("android"), "android");
    EXPECT_EQ(config.ResolveTargetForPlatform("ANDROID"), "android");
    EXPECT_EQ(config.ResolveTargetForPlatform("harmonyos"), "harmonyos");
    EXPECT_EQ(config.GetPresetBundles("android").size(), 2U);
    EXPECT_EQ(config.GetPresetBundles("HARMONYOS").size(), 2U);
    ASSERT_NE(config.FindTarget("ANDROID_HD"), nullptr);
    EXPECT_EQ(config.ResolveBundleForTarget("android_hd"), "tex_mobile_hd");

    const auto hdTex = config.ResolveTargetDomainSettings("android_hd", "texture");
    EXPECT_EQ(hdTex.at("encode"), "ASTC");
    EXPECT_EQ(hdTex.at("maxSize"), "2048");
    EXPECT_EQ(hdTex.at("mips"), "true");

    // GetTargets filters by exact target name or platform name.
    const auto exactTarget = config.GetTargets("", "android_hd");
    ASSERT_EQ(exactTarget.size(), 1U);
    EXPECT_EQ(exactTarget[0], "android_hd");
    const auto androidTargets = config.GetTargets("", "android");
    ASSERT_EQ(androidTargets.size(), 1U);
    EXPECT_EQ(androidTargets[0], "android");
    const auto harmonyTargets = config.GetTargets("", "harmonyos");
    ASSERT_EQ(harmonyTargets.size(), 1U);
    EXPECT_EQ(harmonyTargets[0], "harmonyos");

    // GetEffectiveTargetSettings merges inherited domainSettings (case-insensitive domain) + sparse overrides.
    const auto merged = config.GetEffectiveTargetSettings(R"({"settings":{"android_hd":{"maxSize":512,"quality":"FAST"}}})", "android_hd", "Texture");
    EXPECT_EQ(merged.at("encode"), "ASTC");
    EXPECT_EQ(merged.at("maxSize"), "512");
    EXPECT_EQ(merged.at("quality"), "FAST");
    EXPECT_EQ(merged.at("mips"), "true");

    // Cyclic extends must fail without clobbering previously valid config.
    const std::string cyclic = R"({
        "targets": {
            "a": { "extends": "b" },
            "b": { "extends": "a" }
        }
    })";
    EXPECT_FALSE(config.Parse(cyclic));
    EXPECT_EQ(config.ResolveTargetForPlatform("android"), "android");
    EXPECT_EQ(config.GetDistributionBundles("dist-a").size(), 1U);

    // Re-parsing without distributions must clear stale distributions.
    ASSERT_TRUE(config.Parse(R"({"bundles":["common"]})"));
    EXPECT_TRUE(config.GetDistributionBundles("dist-a").empty());
}
