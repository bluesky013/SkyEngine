//
// Created by blues on 2026/10/2.
//

#include <framework/asset/CookConfig.h>

#include <core/logger/Logger.h>

#include <algorithm>
#include <cctype>
#include <rapidjson/document.h>
#include <unordered_set>

static const char *TAG = "CookConfig";

namespace sky {

    namespace {

        std::string ToLowerAscii(std::string_view text)
        {
            std::string out(text);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return out;
        }

        // Scalar -> string for cook override transport. Non-scalars return false and are ignored.
        bool ScalarToString(const rapidjson::Value &value, std::string &out)
        {
            if (value.IsBool()) {
                out = value.GetBool() ? "true" : "false";
                return true;
            }
            if (value.IsInt()) {
                out = std::to_string(value.GetInt());
                return true;
            }
            if (value.IsUint()) {
                out = std::to_string(value.GetUint());
                return true;
            }
            if (value.IsInt64()) {
                out = std::to_string(value.GetInt64());
                return true;
            }
            if (value.IsUint64()) {
                out = std::to_string(value.GetUint64());
                return true;
            }
            if (value.IsDouble()) {
                out = std::to_string(value.GetDouble());
                return true;
            }
            if (value.IsString()) {
                out = value.GetString();
                return true;
            }
            return false;
        }

        std::vector<std::string> ParseAssetTargets(const std::string &assetCookJson)
        {
            std::vector<std::string> result;
            if (assetCookJson.empty()) {
                return result;
            }

            rapidjson::Document cook;
            cook.Parse<rapidjson::kParseCommentsFlag>(assetCookJson.c_str(), assetCookJson.size());
            if (!cook.HasParseError() && cook.IsObject() && cook.HasMember("targets") && cook["targets"].IsArray()) {
                for (const auto &target : cook["targets"].GetArray()) {
                    if (target.IsString()) {
                        result.emplace_back(target.GetString());
                    }
                }
            }
            return result;
        }

        bool ValidateTargetInheritance(const std::map<std::string, CookTarget> &targets, const std::unordered_map<std::string, std::string> &lookup)
        {
            for (const auto &[name, def] : targets) {
                if (def.extends.empty()) {
                    continue;
                }
                std::unordered_set<std::string> visited;
                visited.insert(ToLowerAscii(name));
                std::string current = ToLowerAscii(def.extends);
                while (!current.empty()) {
                    if (!visited.insert(current).second) {
                        LOG_W(TAG, "Cyclic target extends detected at '%s'", name.c_str());
                        return false;
                    }
                    const auto canon = lookup.find(current);
                    if (canon == lookup.end()) {
                        LOG_W(TAG, "Target '%s' extends unknown parent '%s'", name.c_str(), current.c_str());
                        return false;
                    }
                    const auto parentIt = targets.find(canon->second);
                    if (parentIt == targets.end()) {
                        return false;
                    }
                    current = ToLowerAscii(parentIt->second.extends);
                }
            }
            return true;
        }

    } // namespace

    bool CookConfig::Parse(const std::string &text)
    {
        rapidjson::Document doc;
        doc.Parse<rapidjson::kParseCommentsFlag>(text.c_str(), text.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            LOG_W(TAG, "Failed to parse cook config");
            return false;
        }

        std::unordered_map<std::string, std::string>              parsedPlatforms;
        std::map<std::string, CookTarget>                         parsedTargets;
        std::unordered_map<std::string, std::string>              parsedLookup;
        std::vector<std::string>                                  parsedBundles;
        std::unordered_map<std::string, std::vector<std::string>> parsedPresets;
        std::unordered_map<std::string, std::vector<std::string>> parsedDistributions;

        if (doc.HasMember("platforms") && doc["platforms"].IsObject()) {
            for (auto iter = doc["platforms"].MemberBegin(); iter != doc["platforms"].MemberEnd(); ++iter) {
                if (iter->value.IsString()) {
                    parsedPlatforms[ToLowerAscii(iter->name.GetString())] = iter->value.GetString();
                }
            }
        }

        if (doc.HasMember("targets") && doc["targets"].IsObject()) {
            for (auto iter = doc["targets"].MemberBegin(); iter != doc["targets"].MemberEnd(); ++iter) {
                if (!iter->value.IsObject()) {
                    continue;
                }

                CookTarget        target;
                const std::string targetName = iter->name.GetString();
                for (auto field = iter->value.MemberBegin(); field != iter->value.MemberEnd(); ++field) {
                    const std::string key = field->name.GetString();
                    if (key == "bundle" && field->value.IsString()) {
                        target.bundle = field->value.GetString();
                    } else if (key == "platform" && field->value.IsString()) {
                        target.platform = field->value.GetString();
                    } else if (key == "extends" && field->value.IsString()) {
                        target.extends = field->value.GetString();
                    } else if (field->value.IsObject()) {
                        auto &domainMap = target.domainSettings[key];
                        for (auto s = field->value.MemberBegin(); s != field->value.MemberEnd(); ++s) {
                            std::string val;
                            if (s->name.IsString() && ScalarToString(s->value, val)) {
                                domainMap[s->name.GetString()] = std::move(val);
                            }
                        }
                    }
                }
                parsedLookup[ToLowerAscii(targetName)] = targetName;
                parsedTargets[targetName]              = std::move(target);
            }
        }

        if (!ValidateTargetInheritance(parsedTargets, parsedLookup)) {
            return false;
        }

        if (doc.HasMember("bundles") && doc["bundles"].IsArray()) {
            for (const auto &bundle : doc["bundles"].GetArray()) {
                if (bundle.IsString()) {
                    parsedBundles.emplace_back(bundle.GetString());
                }
            }
        }

        if (doc.HasMember("presets") && doc["presets"].IsObject()) {
            for (auto iter = doc["presets"].MemberBegin(); iter != doc["presets"].MemberEnd(); ++iter) {
                if (!iter->value.IsArray()) {
                    continue;
                }
                auto &list = parsedPresets[ToLowerAscii(iter->name.GetString())];
                for (const auto &bundle : iter->value.GetArray()) {
                    if (bundle.IsString()) {
                        list.emplace_back(bundle.GetString());
                    }
                }
            }
        }

        if (doc.HasMember("distributions") && doc["distributions"].IsObject()) {
            for (auto iter = doc["distributions"].MemberBegin(); iter != doc["distributions"].MemberEnd(); ++iter) {
                if (!iter->value.IsArray()) {
                    continue;
                }
                auto &list = parsedDistributions[iter->name.GetString()];
                for (const auto &bundle : iter->value.GetArray()) {
                    if (bundle.IsString()) {
                        list.emplace_back(bundle.GetString());
                    }
                }
            }
        }

        platformTargets = std::move(parsedPlatforms);
        targets         = std::move(parsedTargets);
        targetLookup    = std::move(parsedLookup);
        bundles         = std::move(parsedBundles);
        presets         = std::move(parsedPresets);
        distributions   = std::move(parsedDistributions);
        return true;
    }

    std::map<std::string, std::string>
    CookConfig::GetEffectiveTargetSettings(const std::string &assetCookJson, const std::string &target, const std::string &domain) const
    {
        auto result = domain.empty() ? std::map<std::string, std::string>{} : ResolveTargetDomainSettings(target, domain);
        for (auto &[k, v] : GetTargetSettings(assetCookJson, target)) {
            result[k] = std::move(v);
        }
        return result;
    }

    std::vector<std::string> CookConfig::GetPresetBundles(const std::string &platform) const
    {
        const auto iter = presets.find(ToLowerAscii(platform));
        return iter != presets.end() ? iter->second : std::vector<std::string>{};
    }

    std::vector<std::string> CookConfig::GetDistributionBundles(const std::string &distribution) const
    {
        const auto iter = distributions.find(distribution);
        return iter != distributions.end() ? iter->second : std::vector<std::string>{};
    }

    std::vector<std::string> CookConfig::GetDeclaredTargets() const
    {
        std::vector<std::string> out;
        out.reserve(targets.size());
        for (const auto &[name, def] : targets) {
            out.push_back(name);
        }
        return out;
    }

    std::string CookConfig::ResolveTargetForPlatform(const std::string &platform) const
    {
        const auto iter = platformTargets.find(ToLowerAscii(platform));
        return iter != platformTargets.end() ? iter->second : std::string{};
    }

    const CookTarget *CookConfig::FindTarget(const std::string &name) const
    {
        if (const auto exact = targets.find(name); exact != targets.end()) {
            return &exact->second;
        }
        const auto lower = targetLookup.find(ToLowerAscii(name));
        if (lower == targetLookup.end()) {
            return nullptr;
        }
        const auto iter = targets.find(lower->second);
        return iter != targets.end() ? &iter->second : nullptr;
    }

    std::map<std::string, std::string> CookConfig::ResolveTargetDomainSettings(const std::string &targetName, const std::string &domain) const
    {
        std::vector<const CookTarget *> chain;
        const CookTarget               *current = FindTarget(targetName);
        while (current != nullptr) {
            chain.push_back(current);
            current = current->extends.empty() ? nullptr : FindTarget(current->extends);
        }
        const std::string                  lowerDomain = ToLowerAscii(domain);
        std::map<std::string, std::string> merged;
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            for (const auto &[domKey, domMap] : (*it)->domainSettings) {
                if (ToLowerAscii(domKey) != lowerDomain) {
                    continue;
                }
                for (const auto &[k, v] : domMap) {
                    merged[k] = v;
                }
            }
        }
        return merged;
    }

    std::string CookConfig::ResolveTarget(const std::string &assetCookJson) const
    {
        auto assetTargets = ParseAssetTargets(assetCookJson);
        if (!assetTargets.empty()) {
            return assetTargets.front();
        }

        auto resolved = ResolveTargetForPlatform(activePlatform);
        return resolved.empty() ? std::string("common") : resolved;
    }

    std::vector<std::string> CookConfig::GetTargets(const std::string &assetCookJson) const
    {
        return GetTargets(assetCookJson, activePlatform);
    }

    std::vector<std::string> CookConfig::GetTargets(const std::string &assetCookJson, const std::string &platform) const
    {
        auto result = ParseAssetTargets(assetCookJson);
        if (result.empty() && !targets.empty()) {
            const std::string key = ToLowerAscii(platform);
            if (!key.empty()) {
                if (const auto exact = targetLookup.find(key); exact != targetLookup.end()) {
                    result.push_back(exact->second);
                } else {
                    for (const auto &[name, target] : targets) {
                        if (!target.platform.empty() && ToLowerAscii(target.platform) == key) {
                            result.push_back(name);
                        }
                    }
                    if (result.empty()) {
                        if (const auto platIt = platformTargets.find(key); platIt != platformTargets.end()) {
                            result.push_back(platIt->second);
                        }
                    }
                }
            }
            if (result.empty()) {
                for (const auto &[name, target] : targets) {
                    result.push_back(name);
                }
            }
        }
        if (result.empty()) {
            result = GetPresetBundles(platform);
        }
        return result;
    }

    std::string CookConfig::ResolveBundleForTarget(const std::string &target) const
    {
        const CookTarget *found = FindTarget(target);
        return found != nullptr ? found->bundle : target;
    }

    std::map<std::string, std::string> CookConfig::GetTargetSettings(const std::string &assetCookJson, const std::string &target) const
    {
        std::map<std::string, std::string> result;
        if (assetCookJson.empty() || target.empty()) {
            return result;
        }

        rapidjson::Document cook;
        cook.Parse<rapidjson::kParseCommentsFlag>(assetCookJson.c_str(), assetCookJson.size());
        if (cook.HasParseError() || !cook.IsObject() || !cook.HasMember("settings") || !cook["settings"].IsObject()) {
            return result;
        }

        const auto &settings = cook["settings"];
        if (!settings.HasMember(target.c_str()) || !settings[target.c_str()].IsObject()) {
            return result;
        }

        for (auto iter = settings[target.c_str()].MemberBegin(); iter != settings[target.c_str()].MemberEnd(); ++iter) {
            std::string value;
            if (iter->name.IsString() && ScalarToString(iter->value, value)) {
                result[iter->name.GetString()] = std::move(value);
            }
        }
        return result;
    }

} // namespace sky
