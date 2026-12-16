#include <usd/UsdSceneImporter.h>

#include <content/scene/SceneStage.h>
#include <rapidjson/document.h>
#include <usd/UsdSceneStage.h>
#include <usd/UsdTypes.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <unordered_map>

namespace sky::usd {
    namespace fs = std::filesystem;

    namespace {
        constexpr float DEG_TO_RAD = 0.017453292519943295F;

        scene::SceneValue DecodeJsonValue(const rapidjson::Value &v)
        {
            if (v.IsNull()) {
                return scene::SceneValue{};
            }
            if (v.IsBool()) {
                return scene::SceneValue(v.GetBool());
            }
            if (v.IsInt64()) {
                return scene::SceneValue(v.GetInt64());
            }
            if (v.IsUint64()) {
                return scene::SceneValue(v.GetUint64());
            }
            if (v.IsDouble()) {
                return scene::SceneValue(v.GetDouble());
            }
            if (v.IsString()) {
                return scene::SceneValue(std::string(v.GetString(), v.GetStringLength()));
            }
            if (v.IsArray()) {
                scene::SceneValueArray arr;
                arr.reserve(v.Size());
                for (const auto &elem : v.GetArray()) {
                    arr.push_back(DecodeJsonValue(elem));
                }
                return scene::SceneValue(std::move(arr));
            }
            if (v.IsObject()) {
                if (v.MemberCount() == 1 && v.HasMember("$asset") && v["$asset"].IsString()) {
                    return scene::SceneValue(scene::SceneAssetRef{std::string(v["$asset"].GetString(), v["$asset"].GetStringLength())});
                }
                scene::SceneValueObject obj;
                for (auto it = v.MemberBegin(); it != v.MemberEnd(); ++it) {
                    obj.emplace(std::string(it->name.GetString(), it->name.GetStringLength()), DecodeJsonValue(it->value));
                }
                return scene::SceneValue(std::move(obj));
            }
            return scene::SceneValue{};
        }

        scene::SceneValue UsdValueToSceneValue(const UsdValue &val)
        {
            return std::visit(
                [](const auto &v) -> scene::SceneValue {
                    using T = std::decay_t<decltype(v)>;
                    if constexpr (std::is_same_v<T, bool>) {
                        return scene::SceneValue(v);
                    } else if constexpr (std::is_same_v<T, int32_t> || std::is_same_v<T, int64_t>) {
                        return scene::SceneValue(static_cast<int64_t>(v));
                    } else if constexpr (std::is_same_v<T, uint32_t> || std::is_same_v<T, uint64_t>) {
                        return scene::SceneValue(static_cast<uint64_t>(v));
                    } else if constexpr (std::is_same_v<T, float> || std::is_same_v<T, double>) {
                        return scene::SceneValue(static_cast<double>(v));
                    } else if constexpr (std::is_same_v<T, std::string>) {
                        return scene::SceneValue(v);
                    } else if constexpr (std::is_same_v<T, UsdAssetPath>) {
                        return scene::SceneValue(scene::SceneAssetRef{v.path});
                    } else if constexpr (std::is_same_v<T, Vector2>) {
                        return scene::SceneValue(scene::SceneValueArray{scene::SceneValue(v.x), scene::SceneValue(v.y)});
                    } else if constexpr (std::is_same_v<T, Vector3>) {
                        return scene::SceneValue(
                            scene::SceneValueArray{scene::SceneValue(v.x), scene::SceneValue(v.y), scene::SceneValue(v.z)});
                    } else if constexpr (std::is_same_v<T, Vector4>) {
                        return scene::SceneValue(scene::SceneValueArray{scene::SceneValue(v.x), scene::SceneValue(v.y),
                                                                        scene::SceneValue(v.z), scene::SceneValue(v.w)});
                    } else if constexpr (std::is_same_v<T, Quaternion>) {
                        return scene::SceneValue(scene::SceneValueArray{scene::SceneValue(v.w), scene::SceneValue(v.x),
                                                                        scene::SceneValue(v.y), scene::SceneValue(v.z)});
                    } else if constexpr (std::is_same_v<T, std::vector<bool>>) {
                        scene::SceneValueArray arr;
                        arr.reserve(v.size());
                        for (const bool b : v) {
                            arr.emplace_back(b);
                        }
                        return scene::SceneValue(std::move(arr));
                    } else if constexpr (std::is_same_v<T, std::vector<int32_t>> || std::is_same_v<T, std::vector<int64_t>>) {
                        scene::SceneValueArray arr;
                        arr.reserve(v.size());
                        for (const auto n : v) {
                            arr.emplace_back(static_cast<int64_t>(n));
                        }
                        return scene::SceneValue(std::move(arr));
                    } else if constexpr (std::is_same_v<T, std::vector<uint32_t>> || std::is_same_v<T, std::vector<uint64_t>>) {
                        scene::SceneValueArray arr;
                        arr.reserve(v.size());
                        for (const auto n : v) {
                            arr.emplace_back(static_cast<uint64_t>(n));
                        }
                        return scene::SceneValue(std::move(arr));
                    } else if constexpr (std::is_same_v<T, std::vector<float>> || std::is_same_v<T, std::vector<double>>) {
                        scene::SceneValueArray arr;
                        arr.reserve(v.size());
                        for (const auto n : v) {
                            arr.emplace_back(static_cast<double>(n));
                        }
                        return scene::SceneValue(std::move(arr));
                    } else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
                        scene::SceneValueArray arr;
                        arr.reserve(v.size());
                        for (const auto &s : v) {
                            arr.emplace_back(s);
                        }
                        return scene::SceneValue(std::move(arr));
                    } else if constexpr (std::is_same_v<T, std::vector<UsdAssetPath>>) {
                        scene::SceneValueArray arr;
                        arr.reserve(v.size());
                        for (const auto &a : v) {
                            arr.emplace_back(scene::SceneAssetRef{a.path});
                        }
                        return scene::SceneValue(std::move(arr));
                    } else if constexpr (std::is_same_v<T, std::vector<Vector2>>) {
                        scene::SceneValueArray arr;
                        arr.reserve(v.size());
                        for (const auto &e : v) {
                            arr.emplace_back(scene::SceneValueArray{scene::SceneValue(e.x), scene::SceneValue(e.y)});
                        }
                        return scene::SceneValue(std::move(arr));
                    } else if constexpr (std::is_same_v<T, std::vector<Vector3>>) {
                        scene::SceneValueArray arr;
                        arr.reserve(v.size());
                        for (const auto &e : v) {
                            arr.emplace_back(
                                scene::SceneValueArray{scene::SceneValue(e.x), scene::SceneValue(e.y), scene::SceneValue(e.z)});
                        }
                        return scene::SceneValue(std::move(arr));
                    } else if constexpr (std::is_same_v<T, std::vector<Vector4>>) {
                        scene::SceneValueArray arr;
                        arr.reserve(v.size());
                        for (const auto &e : v) {
                            arr.emplace_back(scene::SceneValueArray{scene::SceneValue(e.x), scene::SceneValue(e.y),
                                                                    scene::SceneValue(e.z), scene::SceneValue(e.w)});
                        }
                        return scene::SceneValue(std::move(arr));
                    } else {
                        scene::SceneValueArray arr;
                        arr.reserve(v.size());
                        for (const auto &e : v) {
                            arr.emplace_back(scene::SceneValueArray{scene::SceneValue(e.w), scene::SceneValue(e.x),
                                                                    scene::SceneValue(e.y), scene::SceneValue(e.z)});
                        }
                        return scene::SceneValue(std::move(arr));
                    }
                },
                val);
        }

        void InsertNestedField(scene::SceneValueObject &root, std::string_view dottedPath, scene::SceneValue value)
        {
            scene::SceneValueObject *cursor = &root;
            while (!dottedPath.empty()) {
                const size_t sep = dottedPath.find(':');
                if (sep == std::string_view::npos) {
                    (*cursor)[std::string(dottedPath)] = std::move(value);
                    return;
                }
                const std::string seg(dottedPath.substr(0, sep));
                dottedPath.remove_prefix(sep + 1);
                auto &slot = (*cursor)[seg];
                if (!slot.IsObject()) {
                    slot = scene::SceneValue(scene::SceneValueObject{});
                }
                cursor = &std::get<scene::SceneValueObject>(slot.data);
            }
        }

        void ParsePrefixedAttributes(const UsdSceneStage                               &usdStage,
                                     const std::string                                 &primPath,
                                     const std::string                                 &prefix,
                                     std::map<std::string, scene::SceneComponentSpec>  &outGroups)
        {
            for (const auto &attrName : usdStage.ListAttributes(primPath, prefix)) {
                const std::string_view rest(attrName.data() + prefix.size(), attrName.size() - prefix.size());
                const size_t           colon = rest.find(':');
                if (colon == std::string_view::npos || colon == 0) {
                    continue;
                }
                const std::string      group(rest.substr(0, colon));
                const std::string_view fieldPath = rest.substr(colon + 1);
                if (fieldPath.empty()) {
                    continue;
                }
                UsdAttributeInfo info;
                if (!usdStage.ReadAttribute(primPath, attrName, info) || !info.exists) {
                    continue;
                }
                auto &spec = outGroups[group];
                if (fieldPath == "present") {
                    if (const auto *b = std::get_if<bool>(&info.value)) {
                        spec.present = *b;
                    }
                    continue;
                }
                if (fieldPath.size() > 7 && fieldPath.ends_with(":__json")) {
                    if (const auto *jsonStr = std::get_if<std::string>(&info.value)) {
                        rapidjson::Document doc;
                        doc.Parse(jsonStr->c_str(), jsonStr->size());
                        if (!doc.HasParseError()) {
                            InsertNestedField(spec.fields, fieldPath.substr(0, fieldPath.size() - 7), DecodeJsonValue(doc));
                        }
                    }
                    continue;
                }
                if (fieldPath.size() > 7 && fieldPath.ends_with(":__null")) {
                    InsertNestedField(spec.fields, fieldPath.substr(0, fieldPath.size() - 7), scene::SceneValue{});
                    continue;
                }
                if (fieldPath.size() > 14 && fieldPath.ends_with(":__emptyObject")) {
                    InsertNestedField(spec.fields, fieldPath.substr(0, fieldPath.size() - 14),
                                      scene::SceneValue(scene::SceneValueObject{}));
                    continue;
                }
                InsertNestedField(spec.fields, fieldPath, UsdValueToSceneValue(info.value));
            }
        }
    } // namespace

    std::string UsdSceneImporter::FormatId() const
    {
        return "usd";
    }

    std::string UsdSceneImporter::DisplayName() const
    {
        return "Universal Scene Description (USD)";
    }

    std::vector<std::string> UsdSceneImporter::Extensions() const
    {
        return {".usda", ".usd"};
    }

    scene::SceneImportResult UsdSceneImporter::ImportToLayeredWorld(const scene::SceneImportOptions &options) const
    {
        scene::SceneImportResult result;
        if (const auto ready = CheckSdkReady(); !ready) {
            result.error = ready.message;
            return result;
        }
        if (options.inputPath.empty() || options.outputWorldPath.empty()) {
            result.error = "USD import requires both inputPath and outputWorldPath";
            return result;
        }

        std::unique_ptr<UsdSceneStage> usdStage;
        if (const auto s = UsdSceneStage::Open(options.inputPath, usdStage); !s) {
            result.error = s.message;
            return result;
        }

        std::unique_ptr<scene::SceneStage> nativeStage;
        if (const auto s = scene::SceneStage::Create(options.outputWorldPath, nativeStage, true); !s) {
            result.error = s.message;
            return result;
        }

        auto prims = usdStage->CollectPrims();
        std::sort(prims.begin(), prims.end(), [](const UsdPrimInfo &a, const UsdPrimInfo &b) {
            const auto dA = std::count(a.path.begin(), a.path.end(), '/');
            const auto dB = std::count(b.path.begin(), b.path.end(), '/');
            return dA != dB ? dA < dB : a.path < b.path;
        });

        std::unordered_map<std::string, std::string> usdToNativePath;
        for (const auto &prim : prims) {
            // Skip internal asset/material scopes generated by flattened exports.
            if (prim.path.rfind("/World/_Assets", 0) == 0 || prim.path.rfind("/World/_Materials", 0) == 0) {
                continue;
            }
            if (prim.typeName == "Scope" || prim.typeName == "Material" || prim.typeName == "Shader" ||
                prim.typeName == "GeomSubset" || prim.typeName == "Skeleton") {
                continue;
            }

            std::string parentNative;
            if (!prim.parentPath.empty()) {
                if (const auto it = usdToNativePath.find(prim.parentPath); it != usdToNativePath.end()) {
                    parentNative = it->second;
                }
            }

            std::string createdPath;
            if (const auto s = nativeStage->CreatePrim(parentNative, prim.name, "Actor", prim.uuid, createdPath); !s) {
                result.error = s.message;
                return result;
            }
            usdToNativePath.emplace(prim.path, createdPath);

            if (const auto s = nativeStage->SetTransformSparse(createdPath, Transform::GetIdentity(), prim.local); !s) {
                result.error = s.message;
                return result;
            }

            // 1. Restore lossless sky:comp:* attributes first.
            std::map<std::string, scene::SceneComponentSpec> customComps;
            ParsePrefixedAttributes(*usdStage, prim.path, "sky:comp:", customComps);
            for (const auto &[compName, compSpec] : customComps) {
                if (compSpec.present.has_value() && !*compSpec.present) {
                    continue;
                }
                if (const auto s = nativeStage->SetComponentFields(createdPath, compName, compSpec.fields); !s) {
                    result.error = s.message;
                    return result;
                }
            }

            // 2. Fallback reconstruction from standard USD schemas when sky:comp:* was not present.
            if (prim.hasCamera && !customComps.contains("CameraComponent")) {
                scene::SceneValueObject fields;
                fields["fov"]   = scene::SceneValue(static_cast<double>(prim.camera.fovY * DEG_TO_RAD));
                fields["nearZ"] = scene::SceneValue(static_cast<double>(prim.camera.nearPlane));
                fields["farZ"]  = scene::SceneValue(static_cast<double>(prim.camera.farPlane));
                if (const auto s = nativeStage->SetComponentFields(createdPath, "CameraComponent", fields); !s) {
                    result.error = s.message;
                    return result;
                }
            }
            if (prim.hasDistantLight && !customComps.contains("DirectLightComponent")) {
                scene::SceneValueObject fields;
                fields["color"]     = scene::SceneValue(scene::SceneValueArray{
                    scene::SceneValue(prim.distantLight.color.x), scene::SceneValue(prim.distantLight.color.y),
                    scene::SceneValue(prim.distantLight.color.z)});
                fields["intensity"] = scene::SceneValue(static_cast<double>(prim.distantLight.intensity));
                if (const auto s = nativeStage->SetComponentFields(createdPath, "DirectLightComponent", fields); !s) {
                    result.error = s.message;
                    return result;
                }
            }
            if (prim.hasSphereLight) {
                if (prim.sphereLight.hasShaping && !customComps.contains("SpotLightComponent")) {
                    const double outerRad = static_cast<double>(prim.sphereLight.coneAngleDeg * DEG_TO_RAD);
                    const double innerRad = outerRad * std::clamp(1.0 - static_cast<double>(prim.sphereLight.coneSoftness), 0.0, 1.0);
                    scene::SceneValueObject fields;
                    fields["color"]          = scene::SceneValue(scene::SceneValueArray{
                        scene::SceneValue(prim.sphereLight.color.x), scene::SceneValue(prim.sphereLight.color.y),
                        scene::SceneValue(prim.sphereLight.color.z)});
                    fields["intensity"]      = scene::SceneValue(static_cast<double>(prim.sphereLight.intensity));
                    fields["outerConeAngle"] = scene::SceneValue(outerRad);
                    fields["innerConeAngle"] = scene::SceneValue(innerRad);
                    if (const auto s = nativeStage->SetComponentFields(createdPath, "SpotLightComponent", fields); !s) {
                        result.error = s.message;
                        return result;
                    }
                } else if (!prim.sphereLight.hasShaping && !customComps.contains("PointLightComponent")) {
                    scene::SceneValueObject fields;
                    fields["color"]     = scene::SceneValue(scene::SceneValueArray{
                        scene::SceneValue(prim.sphereLight.color.x), scene::SceneValue(prim.sphereLight.color.y),
                        scene::SceneValue(prim.sphereLight.color.z)});
                    fields["intensity"] = scene::SceneValue(static_cast<double>(prim.sphereLight.intensity));
                    if (const auto s = nativeStage->SetComponentFields(createdPath, "PointLightComponent", fields); !s) {
                        result.error = s.message;
                        return result;
                    }
                }
            }

            if (prim.typeName == "Mesh" && !customComps.contains("StaticMeshComponent") &&
                !customComps.contains("SkeletalMeshComponent")) {
                result.warnings.push_back("External USD Mesh prim '" + prim.path +
                                          "' imported as transform node only; import mesh geometry via the asset importer to bind a StaticMeshComponent");
            }
        }

        // 3. Restore /__SkyWorldConfig sky:cfg:* subsystem configurations.
        std::map<std::string, scene::SceneComponentSpec> worldCfgs;
        ParsePrefixedAttributes(*usdStage, "/__SkyWorldConfig", "sky:cfg:", worldCfgs);
        for (const auto &[subName, spec] : worldCfgs) {
            if (spec.present.has_value() && !*spec.present) {
                continue;
            }
            bool enabled = true;
            scene::SceneValueObject cleanedFields = spec.fields;
            if (const auto it = cleanedFields.find("enabled"); it != cleanedFields.end()) {
                if (const auto *b = std::get_if<bool>(&it->second.data)) {
                    enabled = *b;
                }
                cleanedFields.erase(it);
            }
            if (const auto s = nativeStage->SetWorldConfigEnabled(subName, enabled); !s) {
                result.error = s.message;
                return result;
            }
            if (!cleanedFields.empty()) {
                if (const auto s = nativeStage->SetWorldConfigFields(subName, cleanedFields); !s) {
                    result.error = s.message;
                    return result;
                }
            }
        }

        if (const auto s = nativeStage->Save(); !s) {
            result.error = s.message;
            return result;
        }
        result.ok           = true;
        result.writtenFiles = nativeStage->GetLocalLayerPaths();
        return result;
    }

} // namespace sky::usd
