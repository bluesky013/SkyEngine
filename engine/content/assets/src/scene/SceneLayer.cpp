#include <content/scene/SceneLayer.h>

#include <core/file/FileIO.h>
#include <core/file/FileSystem.h>
#include <rapidjson/document.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <span>

namespace sky::scene {
    namespace fs = std::filesystem;

    namespace {
        bool IsFiniteFloat(double v)
        {
            return std::isfinite(v) && std::abs(v) <= static_cast<double>(std::numeric_limits<float>::max());
        }

        bool ParseFloatArray(const rapidjson::Value &arr, float *out, size_t expectedCount)
        {
            if (!arr.IsArray() || arr.Size() != expectedCount) {
                return false;
            }
            for (size_t i = 0; i < expectedCount; ++i) {
                if (!arr[static_cast<rapidjson::SizeType>(i)].IsNumber()) {
                    return false;
                }
                const double d = arr[static_cast<rapidjson::SizeType>(i)].GetDouble();
                if (!IsFiniteFloat(d)) {
                    return false;
                }
                out[i] = static_cast<float>(d);
            }
            return true;
        }

        SceneStatus ParseValue(const rapidjson::Value &val, SceneValue &out, uint32_t depth)
        {
            if (depth > SceneLayerData::MAX_DEPTH) {
                return {SceneError::PARSE_ERROR, {}, "Scene JSON value exceeds maximum nesting depth"};
            }
            if (val.IsNull()) {
                out = SceneValue{};
                return {};
            }
            if (val.IsBool()) {
                out = SceneValue(val.GetBool());
                return {};
            }
            if (val.IsInt64()) {
                out = SceneValue(val.GetInt64());
                return {};
            }
            if (val.IsUint64()) {
                out = SceneValue(val.GetUint64());
                return {};
            }
            if (val.IsNumber()) {
                const double d = val.GetDouble();
                if (!std::isfinite(d)) {
                    return {SceneError::PARSE_ERROR, {}, "Scene JSON contains non-finite number"};
                }
                out = SceneValue(d);
                return {};
            }
            if (val.IsString()) {
                out = SceneValue(std::string(val.GetString(), val.GetStringLength()));
                return {};
            }
            if (val.IsArray()) {
                if (val.Size() > SceneLayerData::MAX_ARRAY_ELEMS) {
                    return {SceneError::PARSE_ERROR, {}, "Scene JSON array exceeds maximum element budget"};
                }
                SceneValueArray arr;
                arr.reserve(val.Size());
                for (rapidjson::SizeType i = 0; i < val.Size(); ++i) {
                    SceneValue elem;
                    if (const auto status = ParseValue(val[i], elem, depth + 1); !status) {
                        return status;
                    }
                    arr.push_back(std::move(elem));
                }
                out = SceneValue(std::move(arr));
                return {};
            }
            if (val.IsObject()) {
                if (val.MemberCount() == 1 && val.HasMember("$asset") && val["$asset"].IsString()) {
                    const auto &asset = val["$asset"];
                    out = SceneValue(SceneAssetRef{std::string(asset.GetString(), asset.GetStringLength())});
                    return {};
                }
                if (val.MemberCount() > SceneLayerData::MAX_ARRAY_ELEMS) {
                    return {SceneError::PARSE_ERROR, {}, "Scene JSON object exceeds maximum member budget"};
                }
                SceneValueObject obj;
                for (auto it = val.MemberBegin(); it != val.MemberEnd(); ++it) {
                    SceneValue memberVal;
                    if (const auto status = ParseValue(it->value, memberVal, depth + 1); !status) {
                        return status;
                    }
                    obj.emplace(std::string(it->name.GetString(), it->name.GetStringLength()), std::move(memberVal));
                }
                out = SceneValue(std::move(obj));
                return {};
            }
            return {SceneError::PARSE_ERROR, {}, "Unsupported Scene JSON value"};
        }

        SceneStatus ParseReferences(const rapidjson::Value &arr, std::vector<SceneReference> &out)
        {
            if (!arr.IsArray() || arr.Size() > SceneLayerData::MAX_REFERENCES) {
                return {SceneError::PARSE_ERROR, {}, "references must be a bounded array"};
            }
            out.clear();
            out.reserve(arr.Size());
            for (rapidjson::SizeType i = 0; i < arr.Size(); ++i) {
                const auto &item = arr[i];
                if (!item.IsObject() || !item.HasMember("asset") || !item["asset"].IsString()) {
                    return {SceneError::PARSE_ERROR, {}, "Scene reference entry requires string 'asset'"};
                }
                SceneReference ref;
                ref.asset = std::string(item["asset"].GetString(), item["asset"].GetStringLength());
                if (ref.asset.empty()) {
                    return {SceneError::PARSE_ERROR, {}, "Scene reference 'asset' must not be empty"};
                }
                if (item.HasMember("primPath")) {
                    if (!item["primPath"].IsString()) {
                        return {SceneError::PARSE_ERROR, {}, "Scene reference 'primPath' must be a string"};
                    }
                    ref.primPath = std::string(item["primPath"].GetString(), item["primPath"].GetStringLength());
                    if (!ref.primPath.empty() && !IsValidPrimPath(ref.primPath)) {
                        return {SceneError::PARSE_ERROR, ref.primPath, "Scene reference 'primPath' is invalid"};
                    }
                }
                out.push_back(std::move(ref));
            }
            return {};
        }

        SceneStatus ParseReferenceListOp(const rapidjson::Value &val, SceneReferenceListOp &out)
        {
            out = {};
            if (val.IsArray()) {
                return ParseReferences(val, out.prependItems);
            }
            if (!val.IsObject()) {
                return {SceneError::PARSE_ERROR, {}, "references/payloads must be an array or ListOp object"};
            }
            if (val.HasMember("explicit")) {
                out.explicitMode = true;
                if (const auto s = ParseReferences(val["explicit"], out.explicitItems); !s) {
                    return s;
                }
            }
            if (val.HasMember("prepend")) {
                if (const auto s = ParseReferences(val["prepend"], out.prependItems); !s) {
                    return s;
                }
            }
            if (val.HasMember("append")) {
                if (const auto s = ParseReferences(val["append"], out.appendItems); !s) {
                    return s;
                }
            }
            if (val.HasMember("delete")) {
                if (const auto s = ParseReferences(val["delete"], out.deleteItems); !s) {
                    return s;
                }
            }
            return {};
        }

        template <typename WriterT>
        void WriteValue(WriterT &writer, const SceneValue &val)
        {
            if (val.IsNull()) {
                writer.Null();
            } else if (const auto *b = std::get_if<bool>(&val.data)) {
                writer.Bool(*b);
            } else if (const auto *i = std::get_if<int64_t>(&val.data)) {
                writer.Int64(*i);
            } else if (const auto *u = std::get_if<uint64_t>(&val.data)) {
                writer.Uint64(*u);
            } else if (const auto *d = std::get_if<double>(&val.data)) {
                writer.Double(*d);
            } else if (const auto *s = std::get_if<std::string>(&val.data)) {
                writer.String(s->data(), static_cast<rapidjson::SizeType>(s->size()));
            } else if (const auto *ref = std::get_if<SceneAssetRef>(&val.data)) {
                writer.StartObject();
                writer.Key("$asset");
                writer.String(ref->path.data(), static_cast<rapidjson::SizeType>(ref->path.size()));
                writer.EndObject();
            } else if (const auto *arr = std::get_if<SceneValueArray>(&val.data)) {
                writer.StartArray();
                for (const auto &elem : *arr) {
                    WriteValue(writer, elem);
                }
                writer.EndArray();
            } else if (const auto *obj = std::get_if<SceneValueObject>(&val.data)) {
                writer.StartObject();
                for (const auto &[k, v] : *obj) {
                    writer.Key(k.data(), static_cast<rapidjson::SizeType>(k.size()));
                    WriteValue(writer, v);
                }
                writer.EndObject();
            }
        }

        template <typename WriterT>
        void WriteReferences(WriterT &writer, const std::vector<SceneReference> &refs)
        {
            writer.StartArray();
            for (const auto &ref : refs) {
                writer.StartObject();
                writer.Key("asset");
                writer.String(ref.asset.data(), static_cast<rapidjson::SizeType>(ref.asset.size()));
                if (!ref.primPath.empty()) {
                    writer.Key("primPath");
                    writer.String(ref.primPath.data(), static_cast<rapidjson::SizeType>(ref.primPath.size()));
                }
                writer.EndObject();
            }
            writer.EndArray();
        }

        template <typename WriterT>
        void WriteReferenceListOp(WriterT &writer, const SceneReferenceListOp &op)
        {
            // Keep compact array form when only prepend entries are authored.
            if (!op.explicitMode && op.appendItems.empty() && op.deleteItems.empty()) {
                WriteReferences(writer, op.prependItems);
                return;
            }
            writer.StartObject();
            if (op.explicitMode) {
                writer.Key("explicit");
                WriteReferences(writer, op.explicitItems);
            }
            if (!op.prependItems.empty()) {
                writer.Key("prepend");
                WriteReferences(writer, op.prependItems);
            }
            if (!op.appendItems.empty()) {
                writer.Key("append");
                WriteReferences(writer, op.appendItems);
            }
            if (!op.deleteItems.empty()) {
                writer.Key("delete");
                WriteReferences(writer, op.deleteItems);
            }
            writer.EndObject();
        }

        template <typename WriterT>
        void WriteLayer(WriterT &writer, const SceneLayerData &layer)
        {
            writer.StartObject();
            writer.Key("skySceneVersion");
            writer.Uint(layer.version);
            writer.Key("role");
            const char *roleText = LayerRoleName(layer.role);
            writer.String(roleText);
            if (!layer.defaultPrim.empty()) {
                writer.Key("defaultPrim");
                writer.String(layer.defaultPrim.data(), static_cast<rapidjson::SizeType>(layer.defaultPrim.size()));
            }
            if (!layer.upAxis.empty()) {
                writer.Key("upAxis");
                writer.String(layer.upAxis.data(), static_cast<rapidjson::SizeType>(layer.upAxis.size()));
            }
            writer.Key("metersPerUnit");
            writer.Double(layer.metersPerUnit);

            if (!layer.subLayers.empty()) {
                writer.Key("subLayers");
                writer.StartArray();
                for (const auto &sub : layer.subLayers) {
                    writer.String(sub.data(), static_cast<rapidjson::SizeType>(sub.size()));
                }
                writer.EndArray();
            }

            if (!layer.prims.empty()) {
                writer.Key("prims");
                writer.StartObject();
                for (const auto &[path, spec] : layer.prims) {
                    writer.Key(path.data(), static_cast<rapidjson::SizeType>(path.size()));
                    writer.StartObject();
                    writer.Key("specifier");
                    writer.String(PrimSpecifierName(spec.specifier));
                    if (!spec.typeName.empty()) {
                        writer.Key("type");
                        writer.String(spec.typeName.data(), static_cast<rapidjson::SizeType>(spec.typeName.size()));
                    }
                    if (spec.uuid.has_value() && *spec.uuid) {
                        const std::string idStr = spec.uuid->ToString();
                        writer.Key("uuid");
                        writer.String(idStr.data(), static_cast<rapidjson::SizeType>(idStr.size()));
                    }
                    if (spec.displayName.has_value()) {
                        writer.Key("displayName");
                        writer.String(spec.displayName->data(), static_cast<rapidjson::SizeType>(spec.displayName->size()));
                    }
                    if (spec.active.has_value()) {
                        writer.Key("active");
                        writer.Bool(*spec.active);
                    }
                    if (!spec.references.Empty()) {
                        writer.Key("references");
                        WriteReferenceListOp(writer, spec.references);
                    }
                    if (!spec.payloads.Empty()) {
                        writer.Key("payloads");
                        WriteReferenceListOp(writer, spec.payloads);
                    }
                    if (spec.streamingCell.has_value()) {
                        const auto &cell = *spec.streamingCell;
                        writer.Key("streamingCell");
                        writer.StartObject();
                        if (cell.hasBounds) {
                            writer.Key("boundsMin");
                            writer.StartArray();
                            writer.Double(cell.boundsMin.x);
                            writer.Double(cell.boundsMin.y);
                            writer.Double(cell.boundsMin.z);
                            writer.EndArray();
                            writer.Key("boundsMax");
                            writer.StartArray();
                            writer.Double(cell.boundsMax.x);
                            writer.Double(cell.boundsMax.y);
                            writer.Double(cell.boundsMax.z);
                            writer.EndArray();
                        }
                        if (cell.loadRadius > 0.0F) {
                            writer.Key("loadRadius");
                            writer.Double(cell.loadRadius);
                        }
                        if (cell.unloadRadius > 0.0F) {
                            writer.Key("unloadRadius");
                            writer.Double(cell.unloadRadius);
                        }
                        if (cell.hlodCell) {
                            const std::string hlodStr = cell.hlodCell.ToString();
                            writer.Key("hlodCell");
                            writer.String(hlodStr.data(), static_cast<rapidjson::SizeType>(hlodStr.size()));
                        }
                        if (!cell.hlodCellPrimPath.empty()) {
                            writer.Key("hlodCellPrimPath");
                            writer.String(cell.hlodCellPrimPath.data(), static_cast<rapidjson::SizeType>(cell.hlodCellPrimPath.size()));
                        }
                        if (cell.initialTarget != SceneCellInitialTarget::UNLOADED) {
                            writer.Key("initialTarget");
                            writer.String(SceneCellInitialTargetName(cell.initialTarget));
                        }
                        writer.EndObject();
                    }
                    if (!spec.variantSelections.empty()) {
                        writer.Key("variantSelections");
                        writer.StartObject();
                        for (const auto &[k, v] : spec.variantSelections) {
                            writer.Key(k.data(), static_cast<rapidjson::SizeType>(k.size()));
                            writer.String(v.data(), static_cast<rapidjson::SizeType>(v.size()));
                        }
                        writer.EndObject();
                    }
                    if (!spec.variantSets.empty()) {
                        writer.Key("variantSets");
                        WriteValue(writer, SceneValue(spec.variantSets));
                    }
                    if (!spec.transform.Empty()) {
                        writer.Key("transform");
                        writer.StartObject();
                        if (spec.transform.translate.has_value()) {
                            writer.Key("translate");
                            writer.StartArray();
                            writer.Double(spec.transform.translate->x);
                            writer.Double(spec.transform.translate->y);
                            writer.Double(spec.transform.translate->z);
                            writer.EndArray();
                        }
                        if (spec.transform.orient.has_value()) {
                            writer.Key("orient");
                            writer.StartArray();
                            writer.Double(spec.transform.orient->w);
                            writer.Double(spec.transform.orient->x);
                            writer.Double(spec.transform.orient->y);
                            writer.Double(spec.transform.orient->z);
                            writer.EndArray();
                        }
                        if (spec.transform.scale.has_value()) {
                            writer.Key("scale");
                            writer.StartArray();
                            writer.Double(spec.transform.scale->x);
                            writer.Double(spec.transform.scale->y);
                            writer.Double(spec.transform.scale->z);
                            writer.EndArray();
                        }
                        writer.EndObject();
                    }
                    if (!spec.components.empty()) {
                        writer.Key("components");
                        writer.StartObject();
                        for (const auto &[compName, compSpec] : spec.components) {
                            writer.Key(compName.data(), static_cast<rapidjson::SizeType>(compName.size()));
                            writer.StartObject();
                            if (compSpec.present.has_value()) {
                                writer.Key("present");
                                writer.Bool(*compSpec.present);
                            }
                            for (const auto &[fieldName, fieldVal] : compSpec.fields) {
                                writer.Key(fieldName.data(), static_cast<rapidjson::SizeType>(fieldName.size()));
                                WriteValue(writer, fieldVal);
                            }
                            writer.EndObject();
                        }
                        writer.EndObject();
                    }
                    writer.EndObject();
                }
                writer.EndObject();
            }

            if (!layer.worldConfig.empty()) {
                writer.Key("worldConfig");
                writer.StartObject();
                for (const auto &[subName, cfgSpec] : layer.worldConfig) {
                    writer.Key(subName.data(), static_cast<rapidjson::SizeType>(subName.size()));
                    writer.StartObject();
                    if (cfgSpec.present.has_value()) {
                        writer.Key("present");
                        writer.Bool(*cfgSpec.present);
                    }
                    if (cfgSpec.enabled.has_value()) {
                        writer.Key("enabled");
                        writer.Bool(*cfgSpec.enabled);
                    }
                    for (const auto &[fieldName, fieldVal] : cfgSpec.fields) {
                        writer.Key(fieldName.data(), static_cast<rapidjson::SizeType>(fieldName.size()));
                        WriteValue(writer, fieldVal);
                    }
                    writer.EndObject();
                }
                writer.EndObject();
            }

            writer.EndObject();
        }
    } // namespace

    bool IsAuxiliarySceneLayerPath(std::string_view relativePath)
    {
        std::string normalized(relativePath);
        std::replace(normalized.begin(), normalized.end(), '\\', '/');
        if (normalized.ends_with(".layer.world") || normalized.ends_with(".prefab.world") || normalized.ends_with(".payload.world")) {
            return true;
        }
        const fs::path parsed(normalized);
        for (const auto &part : parsed) {
            if (part == "layers" || part == "prefabs" || part == "payloads" || part == "cells") {
                return true;
            }
        }
        return false;
    }

    WorldFileKind DetectWorldFileKind(std::string_view headerOrJson, std::string_view relativePath)
    {
        if (!relativePath.empty()) {
            std::string normalized(relativePath);
            std::replace(normalized.begin(), normalized.end(), '\\', '/');
            if (normalized.ends_with(".prefab.world") || normalized.ends_with(".payload.world")) {
                return WorldFileKind::LAYERED_PREFAB;
            }
            if (normalized.ends_with(".layer.world")) {
                return WorldFileKind::LAYERED_SUBLAYER;
            }
        }

        // Fast header scan first (handles truncated 4 KiB prefix peeks cleanly).
        if (headerOrJson.find("\"skySceneVersion\"") != std::string_view::npos) {
            const auto rolePos = headerOrJson.find("\"role\"");
            if (rolePos != std::string_view::npos) {
                const auto colon = headerOrJson.find(':', rolePos + 6);
                if (colon != std::string_view::npos) {
                    const auto q1 = headerOrJson.find('"', colon + 1);
                    const auto q2 = q1 != std::string_view::npos ? headerOrJson.find('"', q1 + 1) : std::string_view::npos;
                    if (q1 != std::string_view::npos && q2 != std::string_view::npos) {
                        const std::string_view role = headerOrJson.substr(q1 + 1, q2 - q1 - 1);
                        if (role == "sublayer") {
                            return WorldFileKind::LAYERED_SUBLAYER;
                        }
                        if (role == "prefab") {
                            return WorldFileKind::LAYERED_PREFAB;
                        }
                        if (role == "assembly") {
                            return WorldFileKind::LAYERED_ASSEMBLY;
                        }
                    }
                }
            }
            return WorldFileKind::LAYERED_ASSEMBLY;
        }

        return WorldFileKind::UNKNOWN;
    }

    SceneStatus ParseSceneLayerJson(std::string_view jsonText, SceneLayerData &out)
    {
        rapidjson::Document doc;
        doc.Parse(jsonText.data(), jsonText.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            return {SceneError::PARSE_ERROR, {}, "Invalid Scene layer JSON"};
        }
        if (!doc.HasMember("skySceneVersion") || !doc["skySceneVersion"].IsUint()) {
            return {SceneError::PARSE_ERROR, {}, "Missing or invalid 'skySceneVersion'"};
        }
        const uint32_t version = doc["skySceneVersion"].GetUint();
        if (version != SceneLayerData::CURRENT_VERSION) {
            return {SceneError::UNSUPPORTED, {}, "Unsupported skySceneVersion: " + std::to_string(version)};
        }

        SceneLayerData candidate;
        candidate.version = version;

        if (doc.HasMember("role")) {
            if (!doc["role"].IsString() || !ParseLayerRole(doc["role"].GetString(), candidate.role)) {
                return {SceneError::PARSE_ERROR, {}, "Invalid scene layer 'role'"};
            }
        }
        if (doc.HasMember("defaultPrim")) {
            if (!doc["defaultPrim"].IsString()) {
                return {SceneError::PARSE_ERROR, {}, "'defaultPrim' must be a string"};
            }
            candidate.defaultPrim = doc["defaultPrim"].GetString();
            if (!candidate.defaultPrim.empty() && !IsValidPrimPath(candidate.defaultPrim)) {
                return {SceneError::PARSE_ERROR, candidate.defaultPrim, "Invalid 'defaultPrim' path"};
            }
        }
        if (doc.HasMember("upAxis")) {
            if (!doc["upAxis"].IsString()) {
                return {SceneError::PARSE_ERROR, {}, "'upAxis' must be a string"};
            }
            candidate.upAxis = doc["upAxis"].GetString();
        }
        if (doc.HasMember("metersPerUnit")) {
            if (!doc["metersPerUnit"].IsNumber()) {
                return {SceneError::PARSE_ERROR, {}, "'metersPerUnit' must be a number"};
            }
            const double mpu = doc["metersPerUnit"].GetDouble();
            if (!std::isfinite(mpu) || mpu <= 0.0) {
                return {SceneError::PARSE_ERROR, {}, "'metersPerUnit' must be finite and positive"};
            }
            candidate.metersPerUnit = mpu;
        }

        if (doc.HasMember("subLayers")) {
            const auto &subs = doc["subLayers"];
            if (!subs.IsArray() || subs.Size() > SceneLayerData::MAX_SUBLAYERS) {
                return {SceneError::PARSE_ERROR, {}, "'subLayers' must be a bounded string array"};
            }
            for (rapidjson::SizeType i = 0; i < subs.Size(); ++i) {
                if (!subs[i].IsString() || subs[i].GetStringLength() == 0) {
                    return {SceneError::PARSE_ERROR, {}, "'subLayers' entries must be non-empty strings"};
                }
                candidate.subLayers.emplace_back(subs[i].GetString(), subs[i].GetStringLength());
            }
        }

        if (doc.HasMember("prims")) {
            const auto &prims = doc["prims"];
            if (!prims.IsObject() || prims.MemberCount() > SceneLayerData::MAX_PRIMS) {
                return {SceneError::PARSE_ERROR, {}, "'prims' must be a bounded object"};
            }
            for (auto it = prims.MemberBegin(); it != prims.MemberEnd(); ++it) {
                const std::string path(it->name.GetString(), it->name.GetStringLength());
                if (!IsValidPrimPath(path) || !it->value.IsObject()) {
                    return {SceneError::PARSE_ERROR, path, "Invalid prim path or prim entry object"};
                }
                const auto   &obj = it->value;
                ScenePrimSpec spec;
                if (obj.HasMember("specifier")) {
                    if (!obj["specifier"].IsString() || !ParsePrimSpecifier(obj["specifier"].GetString(), spec.specifier)) {
                        return {SceneError::PARSE_ERROR, path, "Invalid prim 'specifier'"};
                    }
                }
                if (obj.HasMember("type")) {
                    if (!obj["type"].IsString()) {
                        return {SceneError::PARSE_ERROR, path, "Prim 'type' must be a string"};
                    }
                    spec.typeName = obj["type"].GetString();
                }
                if (obj.HasMember("uuid")) {
                    if (!obj["uuid"].IsString()) {
                        return {SceneError::PARSE_ERROR, path, "Prim 'uuid' must be a string"};
                    }
                    const Uuid parsed = Uuid::CreateFromString(obj["uuid"].GetString());
                    if (!parsed) {
                        return {SceneError::PARSE_ERROR, path, "Malformed prim 'uuid'"};
                    }
                    spec.uuid = parsed;
                }
                if (obj.HasMember("displayName")) {
                    if (!obj["displayName"].IsString()) {
                        return {SceneError::PARSE_ERROR, path, "Prim 'displayName' must be a string"};
                    }
                    spec.displayName = std::string(obj["displayName"].GetString(), obj["displayName"].GetStringLength());
                }
                if (obj.HasMember("active")) {
                    if (!obj["active"].IsBool()) {
                        return {SceneError::PARSE_ERROR, path, "Prim 'active' must be a bool"};
                    }
                    spec.active = obj["active"].GetBool();
                }
                if (obj.HasMember("references")) {
                    if (auto status = ParseReferenceListOp(obj["references"], spec.references); !status) {
                        status.path = path;
                        return status;
                    }
                }
                if (obj.HasMember("payloads")) {
                    if (auto status = ParseReferenceListOp(obj["payloads"], spec.payloads); !status) {
                        status.path = path;
                        return status;
                    }
                }
                if (obj.HasMember("streamingCell")) {
                    const auto &sc = obj["streamingCell"];
                    if (!sc.IsObject()) {
                        return {SceneError::PARSE_ERROR, path, "Prim 'streamingCell' must be an object"};
                    }
                    SceneCellMetadata cell;
                    const bool        hasMin = sc.HasMember("boundsMin");
                    const bool        hasMax = sc.HasMember("boundsMax");
                    if (hasMin != hasMax) {
                        return {SceneError::PARSE_ERROR, path, "streamingCell must specify both 'boundsMin' and 'boundsMax'"};
                    }
                    if (hasMin) {
                        float bmin[3] = {};
                        float bmax[3] = {};
                        if (!ParseFloatArray(sc["boundsMin"], bmin, 3) || !ParseFloatArray(sc["boundsMax"], bmax, 3) || bmin[0] > bmax[0] ||
                            bmin[1] > bmax[1] || bmin[2] > bmax[2]) {
                            return {SceneError::PARSE_ERROR, path, "Invalid streamingCell bounds"};
                        }
                        cell.hasBounds = true;
                        cell.boundsMin = Vector3(bmin[0], bmin[1], bmin[2]);
                        cell.boundsMax = Vector3(bmax[0], bmax[1], bmax[2]);
                    }
                    if (sc.HasMember("loadRadius")) {
                        if (!sc["loadRadius"].IsNumber() || !IsFiniteFloat(sc["loadRadius"].GetDouble()) || sc["loadRadius"].GetDouble() < 0.0) {
                            return {SceneError::PARSE_ERROR, path, "Invalid streamingCell 'loadRadius'"};
                        }
                        cell.loadRadius = static_cast<float>(sc["loadRadius"].GetDouble());
                    }
                    if (sc.HasMember("unloadRadius")) {
                        if (!sc["unloadRadius"].IsNumber() || !IsFiniteFloat(sc["unloadRadius"].GetDouble()) ||
                            sc["unloadRadius"].GetDouble() < 0.0) {
                            return {SceneError::PARSE_ERROR, path, "Invalid streamingCell 'unloadRadius'"};
                        }
                        cell.unloadRadius = static_cast<float>(sc["unloadRadius"].GetDouble());
                    }
                    if (cell.unloadRadius > 0.0F && cell.loadRadius > 0.0F && cell.unloadRadius < cell.loadRadius) {
                        return {SceneError::PARSE_ERROR, path, "streamingCell 'unloadRadius' cannot be smaller than 'loadRadius'"};
                    }
                    if (sc.HasMember("hlodCell")) {
                        if (!sc["hlodCell"].IsString()) {
                            return {SceneError::PARSE_ERROR, path, "streamingCell 'hlodCell' must be a UUID string"};
                        }
                        const Uuid hlodId = Uuid::CreateFromString(sc["hlodCell"].GetString());
                        if (!hlodId) {
                            return {SceneError::PARSE_ERROR, path, "Malformed streamingCell 'hlodCell' UUID"};
                        }
                        cell.hlodCell = hlodId;
                    }
                    if (sc.HasMember("hlodCellPrimPath")) {
                        if (!sc["hlodCellPrimPath"].IsString()) {
                            return {SceneError::PARSE_ERROR, path, "streamingCell 'hlodCellPrimPath' must be a string"};
                        }
                        std::string hlodPath(sc["hlodCellPrimPath"].GetString(), sc["hlodCellPrimPath"].GetStringLength());
                        if (!hlodPath.empty() && !IsValidPrimPath(hlodPath)) {
                            return {SceneError::PARSE_ERROR, path, "Invalid streamingCell 'hlodCellPrimPath'"};
                        }
                        cell.hlodCellPrimPath = std::move(hlodPath);
                    }
                    if (sc.HasMember("initialTarget")) {
                        if (!sc["initialTarget"].IsString() ||
                            !ParseSceneCellInitialTarget(sc["initialTarget"].GetString(), cell.initialTarget)) {
                            return {SceneError::PARSE_ERROR, path, "Invalid streamingCell 'initialTarget'"};
                        }
                    }
                    spec.streamingCell = std::move(cell);
                }
                if (obj.HasMember("variantSelections")) {
                    const auto &vs = obj["variantSelections"];
                    if (!vs.IsObject()) {
                        return {SceneError::PARSE_ERROR, path, "Prim 'variantSelections' must be an object"};
                    }
                    for (auto vit = vs.MemberBegin(); vit != vs.MemberEnd(); ++vit) {
                        if (!vit->value.IsString()) {
                            return {SceneError::PARSE_ERROR, path, "variantSelections values must be strings"};
                        }
                        spec.variantSelections.emplace(std::string(vit->name.GetString(), vit->name.GetStringLength()),
                                                       std::string(vit->value.GetString(), vit->value.GetStringLength()));
                    }
                }
                if (obj.HasMember("variantSets")) {
                    SceneValue parsed;
                    if (auto status = ParseValue(obj["variantSets"], parsed, 1); !status || !parsed.IsObject()) {
                        return {SceneError::PARSE_ERROR, path, "Prim 'variantSets' must be a valid object"};
                    }
                    spec.variantSets = std::move(std::get<SceneValueObject>(parsed.data));
                }
                if (obj.HasMember("transform")) {
                    const auto &tr = obj["transform"];
                    if (!tr.IsObject()) {
                        return {SceneError::PARSE_ERROR, path, "Prim 'transform' must be an object"};
                    }
                    if (tr.HasMember("translate")) {
                        float v[3] = {};
                        if (!ParseFloatArray(tr["translate"], v, 3)) {
                            return {SceneError::PARSE_ERROR, path, "Invalid transform 'translate'"};
                        }
                        spec.transform.translate = Vector3(v[0], v[1], v[2]);
                    }
                    if (tr.HasMember("orient")) {
                        float q[4] = {};
                        if (!ParseFloatArray(tr["orient"], q, 4)) {
                            return {SceneError::PARSE_ERROR, path, "Invalid transform 'orient'"};
                        }
                        spec.transform.orient = Quaternion(q[0], q[1], q[2], q[3]);
                    }
                    if (tr.HasMember("scale")) {
                        float s[3] = {};
                        if (!ParseFloatArray(tr["scale"], s, 3) || s[0] == 0.0F || s[1] == 0.0F || s[2] == 0.0F) {
                            return {SceneError::PARSE_ERROR, path, "Invalid or zero transform 'scale'"};
                        }
                        spec.transform.scale = Vector3(s[0], s[1], s[2]);
                    }
                }
                if (obj.HasMember("components")) {
                    const auto &comps = obj["components"];
                    if (!comps.IsObject()) {
                        return {SceneError::PARSE_ERROR, path, "Prim 'components' must be an object"};
                    }
                    for (auto cit = comps.MemberBegin(); cit != comps.MemberEnd(); ++cit) {
                        const std::string compName(cit->name.GetString(), cit->name.GetStringLength());
                        if (compName.empty() || !cit->value.IsObject()) {
                            return {SceneError::PARSE_ERROR, path, "Component entry must be an object"};
                        }
                        SceneComponentSpec compSpec;
                        for (auto fit = cit->value.MemberBegin(); fit != cit->value.MemberEnd(); ++fit) {
                            const std::string fieldName(fit->name.GetString(), fit->name.GetStringLength());
                            if (fieldName == "present") {
                                if (!fit->value.IsBool()) {
                                    return {SceneError::PARSE_ERROR, path + "." + compName, "Component 'present' must be bool"};
                                }
                                compSpec.present = fit->value.GetBool();
                                continue;
                            }
                            SceneValue fieldVal;
                            if (auto status = ParseValue(fit->value, fieldVal, 1); !status) {
                                status.path = path + "." + compName + "." + fieldName;
                                return status;
                            }
                            compSpec.fields.emplace(fieldName, std::move(fieldVal));
                        }
                        spec.components.emplace(compName, std::move(compSpec));
                    }
                }
                candidate.prims.emplace(path, std::move(spec));
            }
        }

        if (doc.HasMember("worldConfig")) {
            const auto &cfgs = doc["worldConfig"];
            if (!cfgs.IsObject()) {
                return {SceneError::PARSE_ERROR, {}, "'worldConfig' must be an object"};
            }
            for (auto it = cfgs.MemberBegin(); it != cfgs.MemberEnd(); ++it) {
                const std::string subName(it->name.GetString(), it->name.GetStringLength());
                if (subName.empty() || !it->value.IsObject()) {
                    return {SceneError::PARSE_ERROR, subName, "worldConfig entry must be an object"};
                }
                SceneConfigSpec cfgSpec;
                for (auto fit = it->value.MemberBegin(); fit != it->value.MemberEnd(); ++fit) {
                    const std::string fieldName(fit->name.GetString(), fit->name.GetStringLength());
                    if (fieldName == "present") {
                        if (!fit->value.IsBool()) {
                            return {SceneError::PARSE_ERROR, subName, "worldConfig 'present' must be bool"};
                        }
                        cfgSpec.present = fit->value.GetBool();
                        continue;
                    }
                    if (fieldName == "enabled") {
                        if (!fit->value.IsBool()) {
                            return {SceneError::PARSE_ERROR, subName, "worldConfig 'enabled' must be bool"};
                        }
                        cfgSpec.enabled = fit->value.GetBool();
                        continue;
                    }
                    SceneValue fieldVal;
                    if (auto status = ParseValue(fit->value, fieldVal, 1); !status) {
                        status.path = subName + "." + fieldName;
                        return status;
                    }
                    cfgSpec.fields.emplace(fieldName, std::move(fieldVal));
                }
                candidate.worldConfig.emplace(subName, std::move(cfgSpec));
            }
        }

        out = std::move(candidate);
        return {};
    }

    SceneStatus SerializeSceneLayerJson(const SceneLayerData &layer, std::string &outJson, bool pretty)
    {
        if (layer.role >= LayerRole::END) {
            return {SceneError::INVALID_INPUT, {}, "Invalid LayerRole"};
        }
        rapidjson::StringBuffer buffer;
        if (pretty) {
            rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(buffer);
            writer.SetIndent(' ', 2);
            WriteLayer(writer, layer);
        } else {
            rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
            WriteLayer(writer, layer);
        }
        outJson.assign(buffer.GetString(), buffer.GetSize());
        outJson.push_back('\n');
        return {};
    }

    SceneStatus LoadSceneLayerFile(const std::string &filePath, SceneLayerData &out)
    {
        if (filePath.empty()) {
            return {SceneError::INVALID_INPUT, {}, "Layer file path is empty"};
        }
        std::string content;
        if (!ReadString(FilePath(filePath), content)) {
            return {SceneError::IO_ERROR, filePath, "Could not read scene layer file"};
        }
        auto status = ParseSceneLayerJson(content, out);
        if (!status && status.path.empty()) {
            status.path = filePath;
        }
        return status;
    }

    SceneStatus SaveSceneLayerFileAtomic(const std::string &filePath, const SceneLayerData &layer)
    {
        if (filePath.empty()) {
            return {SceneError::INVALID_INPUT, {}, "Layer file path is empty"};
        }
        std::string serialized;
        if (const auto status = SerializeSceneLayerJson(layer, serialized, true); !status) {
            return status;
        }
        const fs::path  target(filePath);
        const fs::path  parentDir = target.parent_path().empty() ? fs::current_path() : target.parent_path();
        std::error_code ec;
        fs::create_directories(parentDir, ec);
        if (ec) {
            return {SceneError::IO_ERROR, filePath, ec.message()};
        }
        const NativeFileSystem         parentFs(FilePath(parentDir.string()));
        const FilePath                 fileName(target.filename().string());
        const FilePath                 tempName(target.filename().string() + ".sky-tmp-" + Uuid::Create().ToString());
        const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t *>(serialized.data()), serialized.size());
        if (const auto written = parentFs.WriteFileExclusive(tempName, bytes); !written) {
            return {SceneError::IO_ERROR, filePath, written.message};
        }
        if (const auto flushed = parentFs.FlushFile(tempName); !flushed && flushed.error != FileOperationError::Unsupported) {
            parentFs.RemoveFile(tempName);
            return {SceneError::IO_ERROR, filePath, flushed.message};
        }
        if (const auto replaced = parentFs.ReplaceFileAtomic(tempName, fileName); !replaced) {
            parentFs.RemoveFile(tempName);
            return {SceneError::IO_ERROR, filePath, "Atomic replace failed: " + replaced.message};
        }
        return {};
    }

    SceneLayerData MakeAssemblyRootLayer(const std::string &baseRelPath)
    {
        SceneLayerData root;
        root.role          = LayerRole::ASSEMBLY;
        root.defaultPrim   = "/World";
        root.upAxis        = "Y";
        root.metersPerUnit = 1.0;
        if (!baseRelPath.empty()) {
            root.subLayers.push_back(baseRelPath);
        }
        return root;
    }

    SceneLayerData MakeEmptySubLayer()
    {
        SceneLayerData layer;
        layer.role        = LayerRole::SUBLAYER;
        layer.defaultPrim = "/World";
        return layer;
    }

    SceneLayerData MakeEmptyPrefabLayer(const std::string &defaultPrim)
    {
        SceneLayerData layer;
        layer.role        = LayerRole::PREFAB;
        layer.defaultPrim = defaultPrim.empty() ? "/World" : defaultPrim;
        return layer;
    }

} // namespace sky::scene
