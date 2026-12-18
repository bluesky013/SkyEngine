//
// Mesh cook configuration parsing (see MeshBuildConfig.h).
//

#include <aurora/cook/mesh/MeshBuildConfig.h>

#include <algorithm>
#include <aurora/adaptor/assets/SceneAssets.h>
#include <aurora/cook/mesh/MeshProcess.h>
#include <aurora/cook/mesh/MeshSource.h>
#include <core/logger/Logger.h>
#include <framework/asset/AssetDataBase.h>
#include <rapidjson/document.h>
#include <set>

static const char *TAG = "AuroraMeshCook";

namespace sky::aurora::cook {

    MeshCookStatus ResolveMeshSourceMaterials(const MeshBuildConfig          &config,
                                              std::span<const CookMeshSource> sources,
                                              std::string_view                bindings,
                                              std::vector<std::vector<Uuid>> &out)
    {
        std::map<std::string, Uuid> named;
        if (!bindings.empty()) {
            rapidjson::Document document;
            document.Parse(bindings.data(), bindings.size());
            if (document.HasParseError() || !document.IsObject() || document.MemberCount() > 8192)
                return {MeshCookError::InvalidData, "materialBindings must be a bounded JSON object string"};
            for (const auto &entry : document.GetObject()) {
                if (!entry.value.IsString() || !entry.name.GetStringLength())
                    return {MeshCookError::InvalidData, "materialBindings requires nonempty names and UUID strings"};
                const std::string_view value(entry.value.GetString(), entry.value.GetStringLength());
                bool                   valid = value.size() == 36;
                for (size_t i = 0; valid && i < value.size(); ++i) {
                    const char ch = value[i];
                    valid         = (i == 8 || i == 13 || i == 18 || i == 23)
                                        ? ch == '-'
                                        : (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
                }
                if (!valid)
                    return {MeshCookError::InvalidData, "materialBindings contains an invalid UUID"};
                const auto id = Uuid::CreateFromString(value);
                if (!id || !named.emplace(std::string(entry.name.GetString(), entry.name.GetStringLength()), id).second)
                    return {MeshCookError::InvalidData, "materialBindings contains an empty UUID or duplicate name"};
            }
        }
        std::set<std::string>          used;
        std::vector<std::vector<Uuid>> candidate;
        for (const auto &source : sources) {
            if (source.materialNames.size() > 8192)
                return {MeshCookError::InvalidData, "Mesh material slots exceed the product limit"};
            std::vector<Uuid> supplied;
            if (!bindings.empty()) {
                for (const auto &name : source.materialNames) {
                    const auto found = named.find(name);
                    if (found == named.end())
                        return {MeshCookError::InvalidData, "materialBindings omits imported material: " + name};
                    supplied.push_back(found->second);
                    used.insert(name);
                }
            }
            std::vector<Uuid> slots;
            if (const auto status = ResolveMeshMaterials(config, static_cast<uint32_t>(source.materialNames.size()), supplied, slots); !status)
                return status;
            candidate.push_back(std::move(slots));
        }
        if (used.size() != named.size())
            return {MeshCookError::InvalidData, "materialBindings contains an unused material name"};
        out = std::move(candidate);
        return {};
    }

    MeshCookStatus ResolveMeshMaterials(const MeshBuildConfig &config, uint32_t slotCount, std::span<const Uuid> supplied, std::vector<Uuid> &out)
    {
        if (slotCount > 8192 || supplied.size() > 8192)
            return {MeshCookError::InvalidData, "Mesh material slots exceed the product limit"};
        if (!supplied.empty()) {
            if (supplied.size() < slotCount || std::any_of(supplied.begin(), supplied.end(), [](const Uuid &id) { return !id; }))
                return {MeshCookError::InvalidData, "Mesh material slots are incomplete"};
            out.assign(supplied.begin(), supplied.end());
            return {};
        }
        if (!slotCount) {
            out.clear();
            return {};
        }
        Uuid fallback = config.defaultMaterial;
        if (!fallback) {
            const auto source = AssetDataBase::Get()->FindAsset("engine", FilePath(scene_assets::UNLIT));
            if (!source)
                return {MeshCookError::InvalidData, "Engine default mesh material is unavailable; configure defaultMaterial"};
            fallback = source->uuid;
        }
        out.assign(slotCount, fallback);
        return {};
    }

    MeshCookStatus MeshBuildPresets::LoadJson(std::string_view text)
    {
        rapidjson::Document document;
        document.Parse(text.data(), text.size());
        if (document.HasParseError() || !document.IsObject())
            return {MeshCookError::InvalidData, "Mesh build presets must be a JSON object"};
        MeshBuildPresets candidate;
        candidate.bundles.clear();
        if (const auto entry = document.FindMember("defaultBundle"); entry != document.MemberEnd()) {
            if (!entry->value.IsString())
                return {MeshCookError::InvalidData, "Mesh defaultBundle must be a string"};
            candidate.defaultBundle = entry->value.GetString();
        }
        const auto bundlesEntry = document.FindMember("bundles");
        if (bundlesEntry == document.MemberEnd() || !bundlesEntry->value.IsObject())
            return {MeshCookError::InvalidData, "Mesh build presets require a bundles object"};
        for (const auto &entry : bundlesEntry->value.GetObject()) {
            if (!entry.value.IsObject())
                return {MeshCookError::InvalidData, "Mesh bundle settings must be an object"};
            MeshBuildConfig config;
            if (const auto material = entry.value.FindMember("defaultMaterial"); material != entry.value.MemberEnd()) {
                if (!material->value.IsString())
                    return {MeshCookError::InvalidData, "Mesh defaultMaterial must be a UUID string"};
                const std::string_view idText(material->value.GetString(), material->value.GetStringLength());
                if (!idText.empty()) {
                    if (idText.size() != 36 || idText[8] != '-' || idText[13] != '-' || idText[18] != '-' || idText[23] != '-')
                        return {MeshCookError::InvalidData, "Mesh defaultMaterial must be a valid material UUID"};
                    config.defaultMaterial = Uuid::CreateFromString(idText);
                    if (!config.defaultMaterial)
                        return {MeshCookError::InvalidData, "Mesh defaultMaterial must be a nonzero material UUID"};
                }
            }
            for (const auto &[name, value] :
                 {std::pair{"tangents", &config.tangents}, std::pair{"optimize", &config.optimize}, std::pair{"skinning", &config.skinning}}) {
                if (const auto setting = entry.value.FindMember(name); setting != entry.value.MemberEnd()) {
                    if (!setting->value.IsBool())
                        return {MeshCookError::InvalidData, std::string("Mesh setting must be boolean: ") + name};
                    *value = setting->value.GetBool();
                }
            }
            if (const auto setting = entry.value.FindMember("lodLevels"); setting != entry.value.MemberEnd()) {
                if (!setting->value.IsUint() || setting->value.GetUint() < 1 || setting->value.GetUint() > 8)
                    return {MeshCookError::InvalidData, "Mesh lodLevels must be an integer in [1, 8]"};
                config.lodLevels = setting->value.GetUint();
            }
            if (const auto setting = entry.value.FindMember("lodTargetRatio"); setting != entry.value.MemberEnd()) {
                if (!setting->value.IsNumber() || setting->value.GetDouble() <= 0.0 || setting->value.GetDouble() >= 1.0)
                    return {MeshCookError::InvalidData, "Mesh lodTargetRatio must be in (0, 1)"};
                config.lodTargetRatio = static_cast<float>(setting->value.GetDouble());
            }
            if (const auto setting = entry.value.FindMember("lodTargetError"); setting != entry.value.MemberEnd()) {
                if (!setting->value.IsNumber() || setting->value.GetDouble() <= 0.0 || setting->value.GetDouble() > 1.0)
                    return {MeshCookError::InvalidData, "Mesh lodTargetError must be in (0, 1]"};
                config.lodTargetError = static_cast<float>(setting->value.GetDouble());
            }
            if (const auto setting = entry.value.FindMember("lodDistanceScale"); setting != entry.value.MemberEnd()) {
                if (!setting->value.IsNumber() || setting->value.GetDouble() <= 0.0)
                    return {MeshCookError::InvalidData, "Mesh lodDistanceScale must be positive"};
                config.lodDistanceScale = static_cast<float>(setting->value.GetDouble());
            }
            candidate.bundles.emplace(entry.name.GetString(), std::move(config));
        }
        *this = std::move(candidate);
        return {};
    }

    const MeshBuildConfig *MeshBuildPresets::Resolve(const std::string &requested, std::string &resolvedKey) const
    {
        if (!requested.empty()) {
            auto iter = bundles.find(requested);
            if (iter != bundles.end()) {
                resolvedKey = iter->first;
                return &iter->second;
            }
            LOG_W(TAG, "unknown mesh bundle '%s', falling back to '%s'", requested.c_str(), defaultBundle.c_str());
        }

        auto iter = bundles.find(defaultBundle);
        if (iter != bundles.end()) {
            resolvedKey = iter->first;
            return &iter->second;
        }
        return nullptr;
    }

} // namespace sky::aurora::cook
