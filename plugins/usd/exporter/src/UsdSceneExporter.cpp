#include <usd/UsdSceneExporter.h>

#include <content/scene/SceneLayer.h>
#include <content/scene/SceneStage.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <usd/UsdSceneStage.h>
#include <usd/UsdSchemaExporter.h>
#include <usd/UsdTypes.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <set>
#include <unordered_map>

namespace sky::usd {
    namespace fs = std::filesystem;

    namespace {
        std::string StripKnownWorldExt(std::string relPath)
        {
            std::replace(relPath.begin(), relPath.end(), '\\', '/');
            constexpr std::string_view kLayerExt  = ".layer.world";
            constexpr std::string_view kPrefabExt = ".prefab.world";
            constexpr std::string_view kWorldExt  = ".world";
            if (relPath.size() > kLayerExt.size() &&
                relPath.compare(relPath.size() - kLayerExt.size(), kLayerExt.size(), kLayerExt) == 0) {
                return relPath.substr(0, relPath.size() - kLayerExt.size()) + ".usda";
            }
            if (relPath.size() > kPrefabExt.size() &&
                relPath.compare(relPath.size() - kPrefabExt.size(), kPrefabExt.size(), kPrefabExt) == 0) {
                return relPath.substr(0, relPath.size() - kPrefabExt.size()) + ".usda";
            }
            if (relPath.size() > kWorldExt.size() &&
                relPath.compare(relPath.size() - kWorldExt.size(), kWorldExt.size(), kWorldExt) == 0) {
                return relPath.substr(0, relPath.size() - kWorldExt.size()) + ".usda";
            }
            return relPath + ".usda";
        }

        std::string NormalizePathKey(const std::string &path)
        {
            std::error_code ec;
            const auto      canon = fs::weakly_canonical(path, ec);
            return ec ? fs::path(path).lexically_normal().generic_string() : canon.generic_string();
        }

        std::string RelativeGenericPath(const std::string &fromDir, const fs::path &target)
        {
            std::error_code ec;
            const fs::path  rel = fs::relative(target, fromDir.empty() ? fs::current_path() : fs::path(fromDir), ec);
            return (!ec && !rel.empty()) ? rel.generic_string() : target.generic_string();
        }

        void WriteSceneValueJson(const scene::SceneValue &value, rapidjson::Writer<rapidjson::StringBuffer> &writer)
        {
            if (value.IsNull()) {
                writer.Null();
            } else if (const auto *b = std::get_if<bool>(&value.data)) {
                writer.Bool(*b);
            } else if (const auto *i = std::get_if<int64_t>(&value.data)) {
                writer.Int64(*i);
            } else if (const auto *u = std::get_if<uint64_t>(&value.data)) {
                writer.Uint64(*u);
            } else if (const auto *d = std::get_if<double>(&value.data)) {
                writer.Double(std::isfinite(*d) ? *d : 0.0);
            } else if (const auto *s = std::get_if<std::string>(&value.data)) {
                writer.String(s->c_str(), static_cast<rapidjson::SizeType>(s->size()));
            } else if (const auto *ref = std::get_if<scene::SceneAssetRef>(&value.data)) {
                writer.StartObject();
                writer.Key("$asset");
                writer.String(ref->path.c_str(), static_cast<rapidjson::SizeType>(ref->path.size()));
                writer.EndObject();
            } else if (const auto *arr = std::get_if<scene::SceneValueArray>(&value.data)) {
                writer.StartArray();
                for (const auto &elem : *arr) {
                    WriteSceneValueJson(elem, writer);
                }
                writer.EndArray();
            } else if (const auto *obj = std::get_if<scene::SceneValueObject>(&value.data)) {
                writer.StartObject();
                for (const auto &[k, v] : *obj) {
                    writer.Key(k.c_str(), static_cast<rapidjson::SizeType>(k.size()));
                    WriteSceneValueJson(v, writer);
                }
                writer.EndObject();
            }
        }

        std::string EncodeSceneValueJson(const scene::SceneValue &value)
        {
            rapidjson::StringBuffer                    buf;
            rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
            WriteSceneValueJson(value, writer);
            return std::string(buf.GetString(), buf.GetSize());
        }

        bool TryConvertSimpleArrayToUsdValue(const scene::SceneValueArray &arr, UsdValue &out)
        {
            if (arr.empty()) {
                return false;
            }
            bool allBool   = true;
            bool allInt    = true;
            bool allUint   = true;
            bool allNum    = true;
            bool anyDouble = false;
            bool allStr    = true;
            bool allAsset  = true;

            for (const auto &elem : arr) {
                allBool  = allBool && elem.IsBool();
                allInt   = allInt && elem.IsInt64();
                allUint  = allUint && elem.IsUint64();
                allNum   = allNum && elem.IsNumber();
                anyDouble = anyDouble || elem.IsDouble();
                allStr   = allStr && elem.IsString();
                allAsset = allAsset && elem.IsAssetRef();
            }

            if (allBool) {
                std::vector<bool> v;
                v.reserve(arr.size());
                for (const auto &e : arr) {
                    v.push_back(std::get<bool>(e.data));
                }
                out = std::move(v);
                return true;
            }
            if (allInt) {
                std::vector<int64_t> v;
                v.reserve(arr.size());
                for (const auto &e : arr) {
                    v.push_back(std::get<int64_t>(e.data));
                }
                out = std::move(v);
                return true;
            }
            if (allUint) {
                std::vector<uint64_t> v;
                v.reserve(arr.size());
                for (const auto &e : arr) {
                    v.push_back(std::get<uint64_t>(e.data));
                }
                out = std::move(v);
                return true;
            }
            if (allNum) {
                auto readD = [](const scene::SceneValue &e) -> double {
                    if (const auto *d = std::get_if<double>(&e.data))
                        return *d;
                    if (const auto *i = std::get_if<int64_t>(&e.data))
                        return static_cast<double>(*i);
                    if (const auto *u = std::get_if<uint64_t>(&e.data))
                        return static_cast<double>(*u);
                    return 0.0;
                };
                if (anyDouble && arr.size() == 2) {
                    out = Vector2{static_cast<float>(readD(arr[0])), static_cast<float>(readD(arr[1]))};
                    return true;
                }
                if (anyDouble && arr.size() == 3) {
                    out = Vector3{static_cast<float>(readD(arr[0])), static_cast<float>(readD(arr[1])),
                                  static_cast<float>(readD(arr[2]))};
                    return true;
                }
                if (anyDouble && arr.size() == 4) {
                    out = Vector4{static_cast<float>(readD(arr[0])), static_cast<float>(readD(arr[1])),
                                  static_cast<float>(readD(arr[2])), static_cast<float>(readD(arr[3]))};
                    return true;
                }
                std::vector<double> v;
                v.reserve(arr.size());
                for (const auto &e : arr) {
                    v.push_back(readD(e));
                }
                out = std::move(v);
                return true;
            }
            if (allStr) {
                std::vector<std::string> v;
                v.reserve(arr.size());
                for (const auto &e : arr) {
                    v.push_back(std::get<std::string>(e.data));
                }
                out = std::move(v);
                return true;
            }
            if (allAsset) {
                std::vector<UsdAssetPath> v;
                v.reserve(arr.size());
                for (const auto &e : arr) {
                    v.push_back({std::get<scene::SceneAssetRef>(e.data).path});
                }
                out = std::move(v);
                return true;
            }
            return false;
        }

        bool WriteSceneValueAsUsdAttrs(UsdSceneStage           &usdStage,
                                       const std::string       &primPath,
                                       const std::string       &attrName,
                                       const scene::SceneValue &value,
                                       std::string             &error)
        {
            if (value.IsNull()) {
                if (const auto s = usdStage.SetAttribute(primPath, attrName + ":__null", true); !s) {
                    error = s.message;
                    return false;
                }
                return true;
            }
            if (const auto *b = std::get_if<bool>(&value.data)) {
                const auto s = usdStage.SetAttribute(primPath, attrName, *b);
                if (!s) {
                    error = s.message;
                    return false;
                }
                return true;
            }
            if (const auto *i = std::get_if<int64_t>(&value.data)) {
                const auto s = usdStage.SetAttribute(primPath, attrName, *i);
                if (!s) {
                    error = s.message;
                    return false;
                }
                return true;
            }
            if (const auto *u = std::get_if<uint64_t>(&value.data)) {
                const auto s = usdStage.SetAttribute(primPath, attrName, *u);
                if (!s) {
                    error = s.message;
                    return false;
                }
                return true;
            }
            if (const auto *d = std::get_if<double>(&value.data)) {
                const auto s = usdStage.SetAttribute(primPath, attrName, *d);
                if (!s) {
                    error = s.message;
                    return false;
                }
                return true;
            }
            if (const auto *str = std::get_if<std::string>(&value.data)) {
                const auto s = usdStage.SetAttribute(primPath, attrName, *str);
                if (!s) {
                    error = s.message;
                    return false;
                }
                return true;
            }
            if (const auto *ref = std::get_if<scene::SceneAssetRef>(&value.data)) {
                const auto s = usdStage.SetAttribute(primPath, attrName, UsdAssetPath{ref->path});
                if (!s) {
                    error = s.message;
                    return false;
                }
                return true;
            }
            if (const auto *arr = std::get_if<scene::SceneValueArray>(&value.data)) {
                UsdValue converted;
                if (TryConvertSimpleArrayToUsdValue(*arr, converted)) {
                    const auto s = usdStage.SetAttribute(primPath, attrName, converted);
                    if (!s) {
                        error = s.message;
                        return false;
                    }
                    return true;
                }
                const auto s = usdStage.SetAttribute(primPath, attrName + ":__json", EncodeSceneValueJson(value));
                if (!s) {
                    error = s.message;
                    return false;
                }
                return true;
            }
            if (const auto *obj = std::get_if<scene::SceneValueObject>(&value.data)) {
                if (obj->empty()) {
                    const auto s = usdStage.SetAttribute(primPath, attrName + ":__emptyObject", true);
                    if (!s) {
                        error = s.message;
                        return false;
                    }
                    return true;
                }
                for (const auto &[k, v] : *obj) {
                    if (!WriteSceneValueAsUsdAttrs(usdStage, primPath, attrName + ":" + k, v, error)) {
                        return false;
                    }
                }
                return true;
            }
            return true;
        }

        bool WriteComponentFieldsAsCustomAttrs(UsdSceneStage                 &usdStage,
                                               const std::string             &primPath,
                                               const std::string             &compName,
                                               const std::optional<bool>     &present,
                                               const scene::SceneValueObject &fields,
                                               std::string                   &error)
        {
            const std::string prefix = "sky:comp:" + compName;
            if (present.has_value()) {
                if (const auto s = usdStage.SetAttribute(primPath, prefix + ":present", *present); !s) {
                    error = s.message;
                    return false;
                }
            }
            for (const auto &[fieldName, fieldVal] : fields) {
                if (!WriteSceneValueAsUsdAttrs(usdStage, primPath, prefix + ":" + fieldName, fieldVal, error)) {
                    return false;
                }
            }
            return true;
        }

        bool WriteWorldConfigAsCustomAttrs(UsdSceneStage                 &usdStage,
                                           const std::string             &subSystemName,
                                           const std::optional<bool>     &present,
                                           const std::optional<bool>     &enabled,
                                           const scene::SceneValueObject &fields,
                                           std::string                   &error)
        {
            constexpr const char *kCfgScope = "/__SkyWorldConfig";
            if (const auto s = usdStage.EnsureScope(kCfgScope); !s) {
                error = s.message;
                return false;
            }
            const std::string prefix = "sky:cfg:" + subSystemName;
            if (present.has_value()) {
                if (const auto s = usdStage.SetAttribute(kCfgScope, prefix + ":present", *present); !s) {
                    error = s.message;
                    return false;
                }
            }
            if (enabled.has_value()) {
                if (const auto s = usdStage.SetAttribute(kCfgScope, prefix + ":enabled", *enabled); !s) {
                    error = s.message;
                    return false;
                }
            }
            for (const auto &[fieldName, fieldVal] : fields) {
                if (!WriteSceneValueAsUsdAttrs(usdStage, kCfgScope, prefix + ":" + fieldName, fieldVal, error)) {
                    return false;
                }
            }
            return true;
        }

        struct LayeredExportContext {
            const scene::SceneStage         &stage;
            const scene::SceneExportOptions &options;
            UsdAssetExportCache             &cache;
            std::string                      sourceRootDir;
            std::unordered_map<std::string, std::string> exportedPrefabs; // normalized src abs path -> exported abs usd path
            std::set<std::string>            visitingPrefabs;
            std::string                      error;

            std::string ExportPrefabIfNeeded(const std::string &prefabAbsPath)
            {
                const std::string key = NormalizePathKey(prefabAbsPath);
                if (const auto it = exportedPrefabs.find(key); it != exportedPrefabs.end()) {
                    return it->second;
                }
                if (!visitingPrefabs.insert(key).second) {
                    cache.warnings.push_back("Cyclic prefab reference skipped during USD export: " + prefabAbsPath);
                    return {};
                }

                scene::SceneLayerData prefabLayer;
                if (const auto s = scene::LoadSceneLayerFile(prefabAbsPath, prefabLayer); !s) {
                    cache.warnings.push_back("Could not load referenced prefab '" + prefabAbsPath + "': " + s.message);
                    visitingPrefabs.erase(key);
                    return {};
                }

                std::error_code ec;
                fs::path        relFromSrc = fs::relative(prefabAbsPath, sourceRootDir, ec);
                std::string     relStr;
                if (!ec && !relFromSrc.empty() && relFromSrc.generic_string().rfind("..", 0) != 0) {
                    relStr = StripKnownWorldExt(relFromSrc.generic_string());
                } else {
                    relStr = "prefabs/" + StripKnownWorldExt(fs::path(prefabAbsPath).filename().string());
                }
                const fs::path dstAbs = fs::path(cache.outputDir) / relStr;
                exportedPrefabs.emplace(key, dstAbs.string());

                if (!ExportSingleLayer(prefabLayer, prefabAbsPath, dstAbs.string(), false, true)) {
                    visitingPrefabs.erase(key);
                    return {};
                }
                visitingPrefabs.erase(key);
                return dstAbs.string();
            }

            bool ExportSingleLayer(const scene::SceneLayerData &layerData,
                                   const std::string           &sourceAbsPath,
                                   const std::string           &targetUsdAbsPath,
                                   bool                         isSubLayer,
                                   bool                         isPrefabRoot)
            {
                const std::string targetDir = fs::path(targetUsdAbsPath).parent_path().string();

                // Export local sublayers first (strongest first), skipping muted sublayers with a warning.
                std::vector<std::string> mappedSubLayers;
                for (const auto &subRel : layerData.subLayers) {
                    const std::string subSrcAbs = stage.ResolveLayerRelativePath(sourceAbsPath, subRel);
                    if (stage.IsLayerMuted(subSrcAbs) || stage.IsLayerMuted(subRel)) {
                        cache.warnings.push_back("Skipped muted sublayer during USD export: " + subRel);
                        continue;
                    }
                    const std::string subUsdRel = StripKnownWorldExt(subRel);
                    const fs::path    subDstAbs = fs::path(targetDir) / subUsdRel;

                    const scene::SceneLayerData *subDataPtr = stage.GetLayerData(subSrcAbs);
                    scene::SceneLayerData        loadedSub;
                    if (!subDataPtr) {
                        if (const auto s = scene::LoadSceneLayerFile(subSrcAbs, loadedSub); !s) {
                            cache.warnings.push_back("Sublayer '" + subRel + "' could not be loaded: " + s.message);
                            continue;
                        }
                        subDataPtr = &loadedSub;
                    }
                    if (!ExportSingleLayer(*subDataPtr, subSrcAbs, subDstAbs.string(), true, false)) {
                        return false;
                    }
                    mappedSubLayers.push_back(subUsdRel);
                }

                // Assembly root with sublayers and no local prim/config opinions -> pure USD Assembly Root.
                if (!isSubLayer && !isPrefabRoot && !mappedSubLayers.empty() && layerData.prims.empty() &&
                    layerData.worldConfig.empty()) {
                    std::unique_ptr<UsdSceneStage> rootStage;
                    if (const auto s = UsdSceneStage::CreateAssemblyRoot(targetUsdAbsPath, layerData.defaultPrim, mappedSubLayers, rootStage);
                        !s) {
                        error = s.message;
                        return false;
                    }
                    cache.writtenFiles.push_back(targetUsdAbsPath);
                    return true;
                }

                std::unique_ptr<UsdSceneStage> usdStage;
                if (isSubLayer) {
                    if (const auto s = UsdSceneStage::CreateSubLayerFile(targetUsdAbsPath, usdStage); !s) {
                        error = s.message;
                        return false;
                    }
                } else {
                    if (const auto s = UsdSceneStage::CreateAssemblyRoot(targetUsdAbsPath, layerData.defaultPrim, mappedSubLayers, usdStage);
                        !s) {
                        error = s.message;
                        return false;
                    }
                }

                // Author prims in parent-first depth order so ancestor defs/overs exist before children.
                std::vector<std::string> sortedPaths;
                sortedPaths.reserve(layerData.prims.size());
                for (const auto &[path, spec] : layerData.prims) {
                    (void)spec;
                    sortedPaths.push_back(path);
                }
                std::sort(sortedPaths.begin(), sortedPaths.end(), [](const std::string &a, const std::string &b) {
                    const auto depthA = std::count(a.begin(), a.end(), '/');
                    const auto depthB = std::count(b.begin(), b.end(), '/');
                    return depthA != depthB ? depthA < depthB : a < b;
                });

                auto *schemaReg = UsdSchemaExporterRegistry::Get();
                for (const auto &primPath : sortedPaths) {
                    const auto &spec    = layerData.prims.at(primPath);
                    const bool  isOver  = (spec.specifier == scene::PrimSpecifier::OVER);
                    const std::string baseType = isOver ? "" : "Xform";
                    if (const auto s = usdStage->DefinePrimAtPath(primPath, baseType, isOver); !s) {
                        error = s.message;
                        return false;
                    }
                    if (spec.uuid.has_value() && *spec.uuid) {
                        if (const auto s = usdStage->SetPrimUuid(primPath, *spec.uuid); !s) {
                            error = s.message;
                            return false;
                        }
                    }
                    if (spec.displayName.has_value()) {
                        if (const auto s = usdStage->SetDisplayName(primPath, *spec.displayName); !s) {
                            error = s.message;
                            return false;
                        }
                    }
                    if (spec.active.has_value()) {
                        if (const auto s = usdStage->SetPrimActive(primPath, *spec.active); !s) {
                            error = s.message;
                            return false;
                        }
                    }
                    if (spec.transform.translate.has_value()) {
                        if (const auto s = usdStage->SetTranslate(primPath, *spec.transform.translate); !s) {
                            error = s.message;
                            return false;
                        }
                    }
                    if (spec.transform.orient.has_value()) {
                        if (const auto s = usdStage->SetOrient(primPath, *spec.transform.orient); !s) {
                            error = s.message;
                            return false;
                        }
                    }
                    if (spec.transform.scale.has_value()) {
                        if (const auto s = usdStage->SetScale(primPath, *spec.transform.scale); !s) {
                            error = s.message;
                            return false;
                        }
                    }

                    // Export referenced prefabs and bind USD references (from ListOp explicit/prepend/append items).
                    const auto exportRefList = [&](const std::vector<scene::SceneReference> &refs) -> bool {
                        for (const auto &ref : refs) {
                            if (ref.asset.empty()) {
                                continue;
                            }
                            const std::string refSrcAbs = stage.ResolveLayerRelativePath(sourceAbsPath, ref.asset);
                            const std::string refUsdAbs = ExportPrefabIfNeeded(refSrcAbs);
                            if (!refUsdAbs.empty()) {
                                const std::string relToLayer = RelativeGenericPath(targetDir, refUsdAbs);
                                if (const auto s = usdStage->AddReference(primPath, relToLayer, ref.primPath); !s) {
                                    error = s.message;
                                    return false;
                                }
                            }
                        }
                        return true;
                    };
                    if (spec.references.explicitMode) {
                        if (!exportRefList(spec.references.explicitItems)) {
                            return false;
                        }
                    } else {
                        if (!exportRefList(spec.references.prependItems) || !exportRefList(spec.references.appendItems)) {
                            return false;
                        }
                    }

                    bool primTypeClaimed = !spec.references.Empty();
                    for (const auto &[compName, compSpec] : spec.components) {
                        if (compName == "TransformComponent") {
                            continue;
                        }
                        const bool isPresent = !compSpec.present.has_value() || *compSpec.present;
                        if (isPresent && schemaReg != nullptr) {
                            if (const auto exporter = schemaReg->Find(compName)) {
                                UsdSchemaExportContext sCtx{*usdStage, primPath, targetDir, compName,
                                                            compSpec.fields, isOver, primTypeClaimed, cache};
                                if (!exporter->ExportComponent(sCtx, error)) {
                                    return false;
                                }
                                primTypeClaimed = sCtx.primTypeClaimed;
                            }
                        }
                        if (options.exportCustomComponents) {
                            if (!WriteComponentFieldsAsCustomAttrs(*usdStage, primPath, compName, compSpec.present,
                                                                   compSpec.fields, error)) {
                                return false;
                            }
                        }
                    }
                }

                if (options.exportCustomComponents) {
                    for (const auto &[subName, cfgSpec] : layerData.worldConfig) {
                        if (!WriteWorldConfigAsCustomAttrs(*usdStage, subName, cfgSpec.present, cfgSpec.enabled,
                                                           cfgSpec.fields, error)) {
                            return false;
                        }
                    }
                }

                if (!isSubLayer && !layerData.defaultPrim.empty()) {
                    (void)usdStage->SetDefaultPrim(layerData.defaultPrim);
                }
                if (const auto s = usdStage->Save(); !s) {
                    error = s.message;
                    return false;
                }
                cache.writtenFiles.push_back(targetUsdAbsPath);
                return true;
            }
        };

        bool IsIdentityTransform(const Transform &t)
        {
            return t.translation.x == 0.0F && t.translation.y == 0.0F && t.translation.z == 0.0F && t.rotation.w == 1.0F &&
                   t.rotation.x == 0.0F && t.rotation.y == 0.0F && t.rotation.z == 0.0F && t.scale.x == 1.0F &&
                   t.scale.y == 1.0F && t.scale.z == 1.0F;
        }
    } // namespace

    std::string UsdSceneExporter::FormatId() const
    {
        return "usd";
    }

    std::string UsdSceneExporter::DisplayName() const
    {
        return "Universal Scene Description (USD)";
    }

    std::vector<std::string> UsdSceneExporter::Extensions() const
    {
        return {".usda", ".usd"};
    }

    scene::SceneExportResult UsdSceneExporter::ExportStage(const scene::SceneStage         &stage,
                                                           const scene::SceneExportOptions &options) const
    {
        scene::SceneExportResult result;
        if (const auto ready = CheckSdkReady(); !ready) {
            result.error = ready.message;
            return result;
        }
        if (options.outputPath.empty()) {
            result.error = "USD export output path is empty";
            return result;
        }
        if (options.mode >= scene::SceneExportMode::END) {
            result.error = "Invalid USD export mode";
            return result;
        }

        UsdSchemaExporterRegistry::Get()->EnsureBuiltinExporters();

        const fs::path outPath(options.outputPath);
        const fs::path outDir = outPath.parent_path().empty() ? fs::current_path() : outPath.parent_path();

        UsdAssetExportCache cache;
        cache.outputDir        = outDir.string();
        cache.projectDirectory = options.projectDirectory;
        cache.exportMeshes     = options.exportMeshes;
        cache.exportMaterials  = options.exportMaterials;
        cache.copyTextures     = options.copyTextures;
        cache.inlineAssets     = (options.mode == scene::SceneExportMode::FLATTENED);

        if (options.mode == scene::SceneExportMode::LAYERED) {
            const auto *rootData = stage.GetRootLayerData();
            if (!rootData) {
                result.error = "Scene stage has no root layer data";
                return result;
            }
            const std::string srcRootPath = stage.GetRootLayerPath();
            const std::string srcRootDir  = fs::path(srcRootPath).parent_path().string();

            LayeredExportContext ctx{stage, options, cache, srcRootDir, {}, {}, {}};
            if (!ctx.ExportSingleLayer(*rootData, srcRootPath, outPath.string(), false, false)) {
                result.error    = ctx.error;
                result.warnings = std::move(cache.warnings);
                return result;
            }
            result.ok           = true;
            result.writtenFiles = std::move(cache.writtenFiles);
            result.warnings     = std::move(cache.warnings);
            return result;
        }

        // FLATTENED mode: single self-contained .usda with composed prims and inline assets under /World/_Assets.
        std::unique_ptr<UsdSceneStage> usdStage;
        if (const auto s = UsdSceneStage::CreateAssemblyRoot(outPath.string(), "/World", {}, usdStage); !s) {
            result.error = s.message;
            return result;
        }
        if (const auto s = usdStage->DefinePrimAtPath("/World", "Xform", false); !s) {
            result.error = s.message;
            return result;
        }
        (void)usdStage->SetDefaultPrim("/World");

        auto prims = stage.CollectPrims();
        std::sort(prims.begin(), prims.end(), [](const scene::ComposedPrim &a, const scene::ComposedPrim &b) {
            const auto dA = std::count(a.path.begin(), a.path.end(), '/');
            const auto dB = std::count(b.path.begin(), b.path.end(), '/');
            return dA != dB ? dA < dB : a.path < b.path;
        });

        auto       *schemaReg = UsdSchemaExporterRegistry::Get();
        std::string error;
        for (const auto &prim : prims) {
            if (const auto s = usdStage->DefinePrimAtPath(prim.path, "Xform", false); !s) {
                result.error = s.message;
                return result;
            }
            if (prim.uuid) {
                if (const auto s = usdStage->SetPrimUuid(prim.path, prim.uuid); !s) {
                    result.error = s.message;
                    return result;
                }
            }
            const std::string leaf = scene::PrimLeafName(prim.path);
            if (!prim.name.empty() && prim.name != leaf) {
                if (const auto s = usdStage->SetDisplayName(prim.path, prim.name); !s) {
                    result.error = s.message;
                    return result;
                }
            }
            if (!IsIdentityTransform(prim.transform.local)) {
                if (const auto s = usdStage->SetTransform(prim.path, prim.transform.local); !s) {
                    result.error = s.message;
                    return result;
                }
            }

            bool primTypeClaimed = false;
            for (const auto &[compName, fields] : prim.components) {
                if (compName == "TransformComponent") {
                    continue;
                }
                if (schemaReg != nullptr) {
                    if (const auto exporter = schemaReg->Find(compName)) {
                        UsdSchemaExportContext sCtx{*usdStage, prim.path, cache.outputDir, compName,
                                                    fields, false, primTypeClaimed, cache};
                        if (!exporter->ExportComponent(sCtx, error)) {
                            result.error    = error;
                            result.warnings = std::move(cache.warnings);
                            return result;
                        }
                        primTypeClaimed = sCtx.primTypeClaimed;
                    }
                }
                if (options.exportCustomComponents) {
                    if (!WriteComponentFieldsAsCustomAttrs(*usdStage, prim.path, compName, true, fields, error)) {
                        result.error    = error;
                        result.warnings = std::move(cache.warnings);
                        return result;
                    }
                }
            }
        }

        if (options.exportCustomComponents) {
            for (const auto &cfg : stage.CollectWorldConfigs()) {
                if (!WriteWorldConfigAsCustomAttrs(*usdStage, cfg.name, true, cfg.enabled, cfg.fields, error)) {
                    result.error    = error;
                    result.warnings = std::move(cache.warnings);
                    return result;
                }
            }
        }

        if (const auto s = usdStage->Save(); !s) {
            result.error    = s.message;
            result.warnings = std::move(cache.warnings);
            return result;
        }
        cache.writtenFiles.push_back(outPath.string());

        result.ok           = true;
        result.writtenFiles = std::move(cache.writtenFiles);
        result.warnings     = std::move(cache.warnings);
        return result;
    }

} // namespace sky::usd
