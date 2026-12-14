//
// Created by blues on 2026/10/2.
//

#pragma once

#include <framework/asset/AssetCommon.h>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky {

    // Orthogonal cook target definition (platform / quality tier, optional inheritance & domain settings).
    struct CookTarget {
        ProductBundleKey                                          bundle = "common";
        std::string                                               platform;
        std::string                                               extends;
        std::map<std::string, std::map<std::string, std::string>> domainSettings;
    };

    // Project-level cook configuration (Target x Bundle) plus per-asset manifest overrides.
    class CookConfig {
    public:
        CookConfig() = default;

        // Project-level `configs/asset_cook.jsonc` or `configs/asset_build_presets.json` (JSONC).
        // Failed parses leave existing state unchanged.
        bool Parse(const std::string &text);

        void SetActivePlatform(std::string platform)
        {
            activePlatform = std::move(platform);
        }
        const std::string &GetActivePlatform() const
        {
            return activePlatform;
        }

        std::string       ResolveTargetForPlatform(const std::string &platform) const;
        const CookTarget *FindTarget(const std::string &name) const;

        // Effective domain settings for a target after applying its `extends` inheritance chain.
        std::map<std::string, std::string> ResolveTargetDomainSettings(const std::string &targetName, const std::string &domain) const;

        // assetCookJson: the optional `cook` block from the asset manifest entry.
        std::string ResolveTarget(const std::string &assetCookJson) const;

        // All targets to emit for an asset: the asset's override list, else the project's declared
        // targets, else the platform's preset bundles.
        std::vector<std::string> GetTargets(const std::string &assetCookJson) const;
        std::vector<std::string> GetTargets(const std::string &assetCookJson, const std::string &platform) const;

        // Product bundle a target resolves to (`targets[name].bundle`), or the target name itself.
        std::string ResolveBundleForTarget(const std::string &target) const;

        // Per-setting override for a target/bundle from the asset's `cook.settings[target]` (flat scalars only).
        std::map<std::string, std::string> GetTargetSettings(const std::string &assetCookJson, const std::string &target) const;

        // Target domainSettings (with `extends` inheritance) overlaid with per-asset `cook.settings[target]`.
        std::map<std::string, std::string>
        GetEffectiveTargetSettings(const std::string &assetCookJson, const std::string &target, const std::string &domain) const;

        const std::vector<std::string> &GetBundles() const
        {
            return bundles;
        }
        // Bundles for a platform preset (case-insensitive platform lookup).
        std::vector<std::string> GetPresetBundles(const std::string &platform) const;

        // Bundles for a distribution (export-preset name).
        std::vector<std::string> GetDistributionBundles(const std::string &distribution) const;

        // Declared target names in deterministic sorted order.
        std::vector<std::string> GetDeclaredTargets() const;

    private:
        std::string                                               activePlatform;
        std::unordered_map<std::string, std::string>              platformTargets; // lower(platform) -> target name
        std::map<std::string, CookTarget>                         targets;         // target name -> definition
        std::unordered_map<std::string, std::string>              targetLookup;    // lower(target) -> canonical name
        std::vector<std::string>                                  bundles;         // all product bundles
        std::unordered_map<std::string, std::vector<std::string>> presets;         // lower(platform) -> bundles
        std::unordered_map<std::string, std::vector<std::string>> distributions;   // distribution -> bundles
    };

} // namespace sky
