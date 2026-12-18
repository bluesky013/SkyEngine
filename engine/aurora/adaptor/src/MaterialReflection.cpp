//
// Material reflection: hand-written JSON codecs for the material source (`MaterialAssetData` /
// `MaterialInstanceSource`) so `.mat` / `.mati` are (de)serialized in a concise authored schema,
// bypassing the reflection classId/elements wrapper. Registered on the types; cook + editor use
// LoadValueObject / SaveValueObject.
//

#include <aurora/adaptor/assets/MaterialReflection.h>

#include <aurora/adaptor/assets/ImageAsset.h>
#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/assets/MaterialInstanceAsset.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

namespace sky::aurora {

    namespace {

        template <typename E>
        bool LoadOptionalJsonEnum(const rapidjson::Value &obj, const char *key, E &out)
        {
            if (!obj.HasMember(key))
                return true;
            if (!obj[key].IsUint())
                return false;
            const uint32_t raw = obj[key].GetUint();
            if (raw >= static_cast<uint32_t>(E::END))
                return false;
            out = static_cast<E>(raw);
            return true;
        }

        template <typename T, std::size_t N>
        bool LoadFloatArrayJson(const rapidjson::Value &v, MaterialPropertyValue &out)
        {
            if (!v.IsArray() || v.Size() != N)
                return false;
            T value{};
            for (std::size_t i = 0; i < N; ++i) {
                const auto &item = v[static_cast<rapidjson::SizeType>(i)];
                if (!item.IsNumber())
                    return false;
                value.v[i] = static_cast<float>(item.GetDouble());
            }
            out = value;
            return true;
        }

        bool LoadPropertyValueJson(MaterialPropertyValue &out, uint32_t index, const rapidjson::Value &v)
        {
            if (index == 0 && v.IsNumber()) {
                out = static_cast<float>(v.GetDouble());
                return true;
            }
            if (index == 1)
                return LoadFloatArrayJson<Vector2, 2>(v, out);
            if (index == 2)
                return LoadFloatArrayJson<Vector3, 3>(v, out);
            if (index == 3)
                return LoadFloatArrayJson<Vector4, 4>(v, out);
            if (index == 4)
                return LoadFloatArrayJson<Matrix4, 16>(v, out);
            if (index == 5 && v.IsInt()) {
                out = v.GetInt();
                return true;
            }
            if (index == 6 && v.IsUint()) {
                out = v.GetUint();
                return true;
            }
            if (index == 7 && v.IsBool()) {
                out = v.GetBool();
                return true;
            }
            if (index == 8 && v.IsString()) {
                out = Uuid::CreateFromString(v.GetString());
                return true;
            }
            if (index == 9 && v.IsObject()) {
                Sampler::Descriptor sampler;
                if (!LoadOptionalJsonEnum(v, "magFilter", sampler.magFilter) || !LoadOptionalJsonEnum(v, "minFilter", sampler.minFilter) ||
                    !LoadOptionalJsonEnum(v, "mipmapMode", sampler.mipmapMode) || !LoadOptionalJsonEnum(v, "addressModeU", sampler.addressModeU) ||
                    !LoadOptionalJsonEnum(v, "addressModeV", sampler.addressModeV) || !LoadOptionalJsonEnum(v, "addressModeW", sampler.addressModeW))
                    return false;
                for (const auto &[name, field] :
                     {std::pair{"minLod", &sampler.minLod}, {"maxLod", &sampler.maxLod}, {"maxAnisotropy", &sampler.maxAnisotropy}}) {
                    if (!v.HasMember(name))
                        continue;
                    if (!v[name].IsNumber())
                        return false;
                    *field = static_cast<float>(v[name].GetDouble());
                }
                if (v.HasMember("anisotropyEnable")) {
                    if (!v["anisotropyEnable"].IsBool())
                        return false;
                    sampler.anisotropyEnable = v["anisotropyEnable"].GetBool();
                }
                out = sampler;
                return true;
            }
            return false;
        }

        bool LoadPropertyEntryJson(const rapidjson::Value &v, MaterialPropertyData &out)
        {
            MaterialPropertyData loaded;
            if (v.HasMember("name") && v["name"].IsString()) {
                loaded.name = v["name"].GetString();
            }
            if (!LoadOptionalJsonEnum(v, "type", loaded.type)) {
                return false;
            }
            if (v.HasMember("value") && v["value"].IsObject()) {
                const rapidjson::Value &value = v["value"];
                uint32_t                index = 0u;
                if (value.HasMember("index")) {
                    if (!value["index"].IsUint()) {
                        return false;
                    }
                    index = value["index"].GetUint();
                }
                if (value.HasMember("value") && !LoadPropertyValueJson(loaded.value, index, value["value"])) {
                    return false;
                }
            }
            out = std::move(loaded);
            return true;
        }

        bool LoadRenderStateJson(const rapidjson::Value &v, MaterialRenderState &out)
        {
            MaterialRenderState candidate = out;
            constexpr uint32_t  kValidCullMask =
                static_cast<uint32_t>(CullModeFlagBits::FRONT) | static_cast<uint32_t>(CullModeFlagBits::BACK);
            constexpr double kMaxFloat = static_cast<double>(std::numeric_limits<float>::max());

            const auto isKnownRootKey = [](std::string_view key) {
                return key == "depthStencil" || key == "rasterState" || key == "blendStates" || key == "alphaToCoverage";
            };
            const auto isKnownDepthKey = [](std::string_view key) {
                return key == "depthTest" || key == "depthWrite" || key == "stencilTest" || key == "compareOp";
            };
            const auto isKnownRasterKey = [](std::string_view key) {
                return key == "cullMode" || key == "frontFace" || key == "polygonMode" || key == "depthBiasConstantFactor" ||
                       key == "depthBiasSlopeFactor" || key == "depthBiasClamp";
            };
            const auto readFiniteFloat = [](const rapidjson::Value &obj, const char *key, float &dst, bool &present) -> bool {
                if (!obj.HasMember(key))
                    return true;
                if (!obj[key].IsNumber())
                    return false;
                const double raw = obj[key].GetDouble();
                if (!std::isfinite(raw) || std::abs(raw) > kMaxFloat)
                    return false;
                dst     = static_cast<float>(raw);
                present = true;
                return true;
            };

            for (auto it = v.MemberBegin(); it != v.MemberEnd(); ++it) {
                if (!isKnownRootKey(std::string_view(it->name.GetString(), it->name.GetStringLength())))
                    return false;
            }
            if (v.HasMember("depthStencil")) {
                if (!v["depthStencil"].IsObject())
                    return false;
                const rapidjson::Value &ds = v["depthStencil"];
                for (auto it = ds.MemberBegin(); it != ds.MemberEnd(); ++it) {
                    if (!isKnownDepthKey(std::string_view(it->name.GetString(), it->name.GetStringLength())))
                        return false;
                }
                if (ds.HasMember("depthTest")) {
                    if (!ds["depthTest"].IsBool())
                        return false;
                    candidate.depthStencil.depthTest = ds["depthTest"].GetBool();
                }
                if (ds.HasMember("depthWrite")) {
                    if (!ds["depthWrite"].IsBool())
                        return false;
                    candidate.depthStencil.depthWrite = ds["depthWrite"].GetBool();
                }
                if (ds.HasMember("stencilTest")) {
                    if (!ds["stencilTest"].IsBool())
                        return false;
                    candidate.depthStencil.stencilTest = ds["stencilTest"].GetBool();
                }
                if (ds.HasMember("compareOp")) {
                    if (!ds["compareOp"].IsUint() || ds["compareOp"].GetUint() >= static_cast<uint32_t>(CompareOp::END))
                        return false;
                    candidate.depthStencil.compareOp = static_cast<CompareOp>(ds["compareOp"].GetUint());
                }
            }
            if (v.HasMember("rasterState")) {
                if (!v["rasterState"].IsObject())
                    return false;
                const rapidjson::Value &rs = v["rasterState"];
                for (auto it = rs.MemberBegin(); it != rs.MemberEnd(); ++it) {
                    if (!isKnownRasterKey(std::string_view(it->name.GetString(), it->name.GetStringLength())))
                        return false;
                }
                if (rs.HasMember("cullMode")) {
                    if (!rs["cullMode"].IsUint() || (rs["cullMode"].GetUint() & ~kValidCullMask) != 0u)
                        return false;
                    candidate.rasterState.cullMode = CullingModeFlags(static_cast<CullModeFlagBits>(rs["cullMode"].GetUint()));
                }
                if (rs.HasMember("frontFace")) {
                    if (!rs["frontFace"].IsUint() || rs["frontFace"].GetUint() >= static_cast<uint32_t>(FrontFace::END))
                        return false;
                    candidate.rasterState.frontFace = static_cast<FrontFace>(rs["frontFace"].GetUint());
                }
                if (rs.HasMember("polygonMode")) {
                    if (!rs["polygonMode"].IsUint() || rs["polygonMode"].GetUint() >= static_cast<uint32_t>(PolygonMode::END))
                        return false;
                    candidate.rasterState.polygonMode = static_cast<PolygonMode>(rs["polygonMode"].GetUint());
                }
                bool anyBias = false;
                if (!readFiniteFloat(rs, "depthBiasConstantFactor", candidate.rasterState.depthBiasConstantFactor, anyBias) ||
                    !readFiniteFloat(rs, "depthBiasSlopeFactor", candidate.rasterState.depthBiasSlopeFactor, anyBias) ||
                    !readFiniteFloat(rs, "depthBiasClamp", candidate.rasterState.depthBiasClamp, anyBias)) {
                    return false;
                }
                if (anyBias) {
                    candidate.rasterState.depthBiasEnable = true;
                }
            }
            if (v.HasMember("blendStates")) {
                if (!v["blendStates"].IsArray() || v["blendStates"].Size() > MAX_COLOR_ATTACHMENTS) {
                    return false;
                }
                const rapidjson::Value &arr = v["blendStates"];
                std::vector<BlendState> parsed;
                parsed.reserve(arr.Size());
                const auto isKnownBlendKey = [](std::string_view key) {
                    return key == "blendEn" || key == "writeMask" || key == "srcColor" || key == "dstColor" || key == "srcAlpha" ||
                           key == "dstAlpha" || key == "colorBlendOp" || key == "alphaBlendOp";
                };
                const auto readFactor = [](const rapidjson::Value &obj, const char *key, BlendFactor &dst) -> bool {
                    if (!obj.HasMember(key))
                        return true;
                    if (!obj[key].IsUint())
                        return false;
                    const uint32_t raw = obj[key].GetUint();
                    if (raw >= static_cast<uint32_t>(BlendFactor::END))
                        return false;
                    dst = static_cast<BlendFactor>(raw);
                    return true;
                };
                const auto readOp = [](const rapidjson::Value &obj, const char *key, BlendOp &dst) -> bool {
                    if (!obj.HasMember(key))
                        return true;
                    if (!obj[key].IsUint())
                        return false;
                    const uint32_t raw = obj[key].GetUint();
                    if (raw >= static_cast<uint32_t>(BlendOp::END))
                        return false;
                    dst = static_cast<BlendOp>(raw);
                    return true;
                };
                for (rapidjson::SizeType i = 0; i < arr.Size(); ++i) {
                    if (!arr[i].IsObject())
                        return false;
                    const rapidjson::Value &b = arr[i];
                    for (auto it = b.MemberBegin(); it != b.MemberEnd(); ++it) {
                        if (!isKnownBlendKey(std::string_view(it->name.GetString(), it->name.GetStringLength())))
                            return false;
                    }
                    BlendState state;
                    if (b.HasMember("blendEn")) {
                        if (!b["blendEn"].IsBool())
                            return false;
                        state.blendEn = b["blendEn"].GetBool();
                    }
                    if (b.HasMember("writeMask")) {
                        if (!b["writeMask"].IsUint() || b["writeMask"].GetUint() > 0xFu)
                            return false;
                        state.writeMask = static_cast<uint8_t>(b["writeMask"].GetUint());
                    }
                    if (!readFactor(b, "srcColor", state.srcColor) || !readFactor(b, "dstColor", state.dstColor) ||
                        !readFactor(b, "srcAlpha", state.srcAlpha) || !readFactor(b, "dstAlpha", state.dstAlpha) ||
                        !readOp(b, "colorBlendOp", state.colorBlendOp) || !readOp(b, "alphaBlendOp", state.alphaBlendOp)) {
                        return false;
                    }
                    parsed.push_back(state);
                }
                candidate.blendStates = std::move(parsed);
            }
            if (v.HasMember("alphaToCoverage")) {
                if (!v["alphaToCoverage"].IsBool())
                    return false;
                candidate.alphaToCoverage = v["alphaToCoverage"].GetBool();
            }
            out = std::move(candidate);
            return true;
        }

        bool LoadProgramJson(const rapidjson::Value &program, ShaderTechnique &out)
        {
            for (const auto &[name, ref] : {std::pair{"vertex", &out.vertex}, {"fragment", &out.fragment}, {"compute", &out.compute}}) {
                if (!program.HasMember(name)) {
                    continue;
                }
                const auto &stage = program[name];
                if (!stage.IsObject() || !stage.HasMember("relativePath") || !stage["relativePath"].IsString() || !stage.HasMember("entry") ||
                    !stage["entry"].IsString()) {
                    return false;
                }
                ref->relativePath = stage["relativePath"].GetString();
                ref->entry        = stage["entry"].GetString();
            }
            if (!program.HasMember("variant")) {
                return true;
            }
            if (!program["variant"].IsObject()) {
                return false;
            }
            for (auto entry = program["variant"].MemberBegin(); entry != program["variant"].MemberEnd(); ++entry) {
                ShaderVariantEntry variant{.key = Name(entry->name.GetString())};
                const auto        &value = entry->value;
                if (value.IsUint()) {
                    variant.value = value.GetUint();
                } else if (value.IsBool()) {
                    variant.type  = ShaderVariantType::BOOL;
                    variant.value = value.GetBool() ? 1u : 0u;
                } else if (value.IsInt()) {
                    variant.type  = ShaderVariantType::INT32;
                    variant.value = static_cast<uint32_t>(value.GetInt());
                } else if (value.IsObject() && value.MemberCount() == 2 && value.HasMember("type") && value["type"].IsUint() &&
                           value["type"].GetUint() < static_cast<uint32_t>(ShaderVariantType::END) && value.HasMember("value") &&
                           value["value"].IsUint()) {
                    variant.type  = static_cast<ShaderVariantType>(value["type"].GetUint());
                    variant.value = value["value"].GetUint();
                } else {
                    return false;
                }
                if (variant.type == ShaderVariantType::BOOL && variant.value > 1)
                    return false;
                out.variant.entries.push_back(variant);
            }
            return true;
        }
        bool LoadAliasesJson(const rapidjson::Value &values, std::vector<ShaderParameterAlias> &out)
        {
            if (!values.IsArray() || values.Size() > 1024)
                return false;
            for (const auto &value : values.GetArray()) {
                if (!value.IsObject() || !value.HasMember("alias") || !value["alias"].IsString() || !value.HasMember("target") ||
                    !value["target"].IsString())
                    return false;
                out.push_back({value["alias"].GetString(), value["target"].GetString()});
            }
            return true;
        }
        bool LoadTechniqueJson(const rapidjson::Value &v, MaterialTechniqueData &out)
        {
            if (!v.HasMember("tag") || !v["tag"].IsString() || !v.HasMember("program") || !v["program"].IsObject()) {
                return false;
            }
            out.tag = v["tag"].GetString();
            if (!LoadProgramJson(v["program"], out.program)) {
                return false;
            }
            if (v.HasMember("renderState")) {
                if (!v["renderState"].IsObject() || !LoadRenderStateJson(v["renderState"], out.renderState)) {
                    return false;
                }
            }
            return !v.HasMember("uniforms") && (!v.HasMember("aliases") || LoadAliasesJson(v["aliases"], out.aliases));
        }

        std::string CompareOpText(CompareOp op)
        {
            static const std::pair<CompareOp, const char *> kTable[] = {{CompareOp::NEVER, "never"},
                                                                        {CompareOp::LESS, "less"},
                                                                        {CompareOp::EQUAL, "equal"},
                                                                        {CompareOp::LESS_OR_EQUAL, "less_equal"},
                                                                        {CompareOp::GREATER, "greater"},
                                                                        {CompareOp::NOT_EQUAL, "not_equal"},
                                                                        {CompareOp::GREATER_OR_EQUAL, "greater_equal"},
                                                                        {CompareOp::ALWAYS, "always"}};
            for (const auto &e : kTable) {
                if (e.first == op) {
                    return e.second;
                }
            }
            return "less_equal";
        }

        void SavePropertyValueJson(sky::JsonOutputArchive &ar, const MaterialPropertyValue &value)
        {
            ar.StartObject();
            ar.Key("index");
            ar.SaveValue(static_cast<uint32_t>(value.index()));
            ar.Key("value");
            std::visit(
                [&ar](const auto &v) {
                    using T = std::decay_t<decltype(v)>;
                    if constexpr (std::is_same_v<T, float>) {
                        ar.SaveValue(static_cast<double>(v));
                    } else if constexpr (std::is_same_v<T, int32_t> || std::is_same_v<T, uint32_t> || std::is_same_v<T, bool>) {
                        ar.SaveValue(v);
                    } else if constexpr (std::is_same_v<T, Uuid>) {
                        ar.SaveValue(v.ToString());
                    } else if constexpr (std::is_same_v<T, Sampler::Descriptor>) {
                        ar.StartObject();
                        ar.Key("magFilter");
                        ar.SaveValue(static_cast<uint32_t>(v.magFilter));
                        ar.Key("minFilter");
                        ar.SaveValue(static_cast<uint32_t>(v.minFilter));
                        ar.Key("mipmapMode");
                        ar.SaveValue(static_cast<uint32_t>(v.mipmapMode));
                        ar.Key("addressModeU");
                        ar.SaveValue(static_cast<uint32_t>(v.addressModeU));
                        ar.Key("addressModeV");
                        ar.SaveValue(static_cast<uint32_t>(v.addressModeV));
                        ar.Key("addressModeW");
                        ar.SaveValue(static_cast<uint32_t>(v.addressModeW));
                        ar.Key("minLod");
                        ar.SaveValue(v.minLod);
                        ar.Key("maxLod");
                        ar.SaveValue(v.maxLod);
                        ar.Key("maxAnisotropy");
                        ar.SaveValue(v.maxAnisotropy);
                        ar.Key("anisotropyEnable");
                        ar.SaveValue(v.anisotropyEnable);
                        ar.EndObject();
                    } else {
                        constexpr std::size_t n = sizeof(v.v) / sizeof(float);
                        ar.StartArray();
                        for (std::size_t i = 0; i < n; ++i) {
                            ar.SaveValue(static_cast<double>(v.v[i]));
                        }
                        ar.EndArray();
                    }
                },
                value);
            ar.EndObject();
        }

        void SavePropertyEntryJson(sky::JsonOutputArchive &ar, const MaterialPropertyData &p)
        {
            ar.StartObject();
            ar.Key("name");
            ar.SaveValue(p.name);
            ar.Key("type");
            ar.SaveValue(static_cast<uint32_t>(p.type));
            ar.Key("value");
            SavePropertyValueJson(ar, p.value);
            ar.EndObject();
        }

        void SaveRenderStateJson(sky::JsonOutputArchive &ar, const MaterialRenderState &rs)
        {
            ar.StartObject();
            ar.Key("depthStencil");
            ar.StartObject();
            ar.Key("depthTest");
            ar.SaveValue(rs.depthStencil.depthTest);
            ar.Key("depthWrite");
            ar.SaveValue(rs.depthStencil.depthWrite);
            if (rs.depthStencil.compareOp != CompareOp::LESS_OR_EQUAL) {
                ar.Key("compareOp");
                ar.SaveValue(static_cast<uint32_t>(rs.depthStencil.compareOp));
            }
            if (rs.depthStencil.stencilTest) {
                ar.Key("stencilTest");
                ar.SaveValue(true);
            }
            ar.EndObject();
            ar.Key("rasterState");
            ar.StartObject();
            if (rs.rasterState.cullMode != CullingModeFlags(CullModeFlagBits::NONE)) {
                ar.Key("cullMode");
                ar.SaveValue(static_cast<uint32_t>(rs.rasterState.cullMode.value));
            }
            if (rs.rasterState.frontFace != FrontFace::CCW) {
                ar.Key("frontFace");
                ar.SaveValue(static_cast<uint32_t>(rs.rasterState.frontFace));
            }
            if (rs.rasterState.polygonMode != PolygonMode::FILL) {
                ar.Key("polygonMode");
                ar.SaveValue(static_cast<uint32_t>(rs.rasterState.polygonMode));
            }
            if (rs.rasterState.depthBiasEnable) {
                ar.Key("depthBiasConstantFactor");
                ar.SaveValue(rs.rasterState.depthBiasConstantFactor);
                ar.Key("depthBiasSlopeFactor");
                ar.SaveValue(rs.rasterState.depthBiasSlopeFactor);
                ar.Key("depthBiasClamp");
                ar.SaveValue(rs.rasterState.depthBiasClamp);
            }
            ar.EndObject();
            if (!rs.blendStates.empty()) {
                ar.Key("blendStates");
                ar.StartArray();
                for (const auto &b : rs.blendStates) {
                    ar.StartObject();
                    ar.Key("blendEn");
                    ar.SaveValue(b.blendEn);
                    ar.Key("writeMask");
                    ar.SaveValue(static_cast<uint32_t>(b.writeMask));
                    ar.Key("srcColor");
                    ar.SaveValue(static_cast<uint32_t>(b.srcColor));
                    ar.Key("dstColor");
                    ar.SaveValue(static_cast<uint32_t>(b.dstColor));
                    ar.Key("srcAlpha");
                    ar.SaveValue(static_cast<uint32_t>(b.srcAlpha));
                    ar.Key("dstAlpha");
                    ar.SaveValue(static_cast<uint32_t>(b.dstAlpha));
                    ar.Key("colorBlendOp");
                    ar.SaveValue(static_cast<uint32_t>(b.colorBlendOp));
                    ar.Key("alphaBlendOp");
                    ar.SaveValue(static_cast<uint32_t>(b.alphaBlendOp));
                    ar.EndObject();
                }
                ar.EndArray();
            }
            if (rs.alphaToCoverage) {
                ar.Key("alphaToCoverage");
                ar.SaveValue(true);
            }
            ar.EndObject();
        }

        void SaveTechniqueJson(sky::JsonOutputArchive &ar, const MaterialTechniqueData &t)
        {
            ar.StartObject();
            ar.Key("tag");
            ar.SaveValue(t.tag);
            ar.Key("program");
            ar.StartObject();
            for (const auto &[name, ref] :
                 {std::pair{"vertex", &t.program.vertex}, {"fragment", &t.program.fragment}, {"compute", &t.program.compute}}) {
                if (ref->relativePath.empty() && ref->entry.empty()) {
                    continue;
                }
                ar.Key(name);
                ar.StartObject();
                ar.Key("relativePath");
                ar.SaveValue(ref->relativePath);
                ar.Key("entry");
                ar.SaveValue(ref->entry);
                ar.EndObject();
            }
            ar.Key("variant");
            ar.StartObject();
            for (const auto &entry : t.program.variant.entries) {
                ar.Key(std::string(entry.key.GetStr()).c_str());
                ar.StartObject();
                ar.Key("type");
                ar.SaveValue(static_cast<uint32_t>(entry.type));
                ar.Key("value");
                ar.SaveValue(entry.value);
                ar.EndObject();
            }
            ar.EndObject();
            ar.EndObject();
            ar.Key("renderState");
            SaveRenderStateJson(ar, t.renderState);
            ar.Key("aliases");
            ar.StartArray();
            for (const auto &alias : t.aliases) {
                ar.StartObject();
                ar.Key("alias");
                ar.SaveValue(alias.alias);
                ar.Key("target");
                ar.SaveValue(alias.target);
                ar.EndObject();
            }
            ar.EndArray();
            ar.EndObject();
        }

    } // namespace

    void JsonLoadMaterialAssetData(MaterialAssetData &value, sky::JsonInputArchive &archive)
    {
        value.clear();
        value.version = MaterialAssetData::CURRENT_VERSION;
        archive.ForEachMember([&value](const std::string &name, const rapidjson::Value &member) {
            if (name != "techniques" && name != "properties") {
                return;
            }
            if (!member.IsArray()) {
                value.version = 0;
                return;
            }
            for (const auto &item : member.GetArray()) {
                if (!item.IsObject()) {
                    value.version = 0;
                } else if (name == "techniques") {
                    MaterialTechniqueData technique;
                    if (!LoadTechniqueJson(item, technique)) {
                        value.version = 0;
                    }
                    value.techniques.push_back(std::move(technique));
                } else {
                    MaterialPropertyData property;
                    if (!LoadPropertyEntryJson(item, property)) {
                        value.version = 0;
                    } else {
                        value.properties.push_back(std::move(property));
                    }
                }
            }
        });
        if (value.version == 0) {
            archive.SetError("Invalid material asset JSON");
            value.clear();
        }
    }

    void JsonSaveMaterialAssetData(const MaterialAssetData &value, sky::JsonOutputArchive &archive)
    {
        archive.StartObject();
        archive.Key("techniques");
        archive.StartArray();
        for (const auto &t : value.techniques) {
            SaveTechniqueJson(archive, t);
        }
        archive.EndArray();
        archive.Key("properties");
        archive.StartArray();
        for (const auto &p : value.properties) {
            SavePropertyEntryJson(archive, p);
        }
        archive.EndArray();
        archive.EndObject();
    }

    void JsonLoadMaterialInstanceSource(MaterialInstanceSource &value, sky::JsonInputArchive &archive)
    {
        MaterialInstanceSource loaded;
        bool                   valid = true;
        archive.ForEachMember([&](const std::string &name, const rapidjson::Value &member) {
            if (name == "material" && member.IsString()) {
                loaded.material = Uuid::CreateFromString(member.GetString());
            } else if (name == "properties" && member.IsArray()) {
                for (const auto &p : member.GetArray()) {
                    if (!p.IsObject()) {
                        valid = false;
                        continue;
                    }
                    MaterialPropertyData property;
                    if (!LoadPropertyEntryJson(p, property)) {
                        valid = false;
                        continue;
                    }
                    loaded.properties.push_back(std::move(property));
                }
            }
        });
        if (!valid) {
            archive.SetError("Invalid material instance property");
            return;
        }
        value = std::move(loaded);
    }

    void JsonSaveMaterialInstanceSource(const MaterialInstanceSource &value, sky::JsonOutputArchive &archive)
    {
        archive.StartObject();
        archive.Key("material");
        archive.SaveValue(value.material.ToString());
        archive.Key("properties");
        archive.StartArray();
        for (const auto &p : value.properties) {
            SavePropertyEntryJson(archive, p);
        }
        archive.EndArray();
        archive.EndObject();
    }

    std::unique_ptr<sky::TypeNode> MakeMaterialPropertyReflection(const MaterialPropertyData &property)
    {
        if (!MaterialPropertyValueMatches(property.type, property.value))
            return {};
        auto node = std::make_unique<TypeNode>();
        std::visit(
            [&](const auto &value) {
                using T = std::decay_t<decltype(value)>;
                serialize::TypeMemberNode member{TypeInfoObj<T>::Get()->RtInfo(), false, false};
                member.setterFn = [](void *object, const void *value) {
                    auto       &property = *static_cast<MaterialPropertyData *>(object);
                    const auto &typed    = *static_cast<const T *>(value);
                    if constexpr (std::is_same_v<T, Sampler::Descriptor>)
                        if (!IsValidMaterialSampler(typed))
                            return false;
                    MaterialPropertyValue candidate = typed;
                    if (!MaterialPropertyValueMatches(property.type, candidate))
                        return false;
                    property.value = std::move(candidate);
                    return true;
                };
                member.getterConstFn = [](const void *object) {
                    const auto *value = std::get_if<T>(&static_cast<const MaterialPropertyData *>(object)->value);
                    return value ? Any(*value) : Any{};
                };
                if constexpr (std::is_same_v<T, Uuid>)
                    member.properties.emplace(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(std::string("AuroraTexture")));
                node->members.emplace(property.name, std::move(member));
            },
            property.value);
        return node;
    }

    void RegisterMaterialReflection(sky::SerializationContext *context)
    {
        context->Register<Filter>("AuroraSamplerFilter").Enum(Filter::NEAREST, "Nearest").Enum(Filter::LINEAR, "Linear");
        context->Register<MipFilter>("AuroraSamplerMipFilter").Enum(MipFilter::NEAREST, "Nearest").Enum(MipFilter::LINEAR, "Linear");
        context->Register<WrapMode>("AuroraSamplerWrapMode")
            .Enum(WrapMode::REPEAT, "Repeat")
            .Enum(WrapMode::MIRRORED_REPEAT, "Mirrored Repeat")
            .Enum(WrapMode::CLAMP_TO_EDGE, "Clamp To Edge")
            .Enum(WrapMode::CLAMP_TO_BORDER, "Clamp To Border")
            .Enum(WrapMode::MIRROR_CLAMP_TO_EDGE, "Mirror Clamp To Edge");
        context->Register<Sampler::Descriptor>("AuroraSamplerDescriptor")
            .Member<&Sampler::Descriptor::magFilter>("magFilter")
            .Member<&Sampler::Descriptor::minFilter>("minFilter")
            .Member<&Sampler::Descriptor::mipmapMode>("mipmapMode")
            .Member<&Sampler::Descriptor::addressModeU>("addressModeU")
            .Member<&Sampler::Descriptor::addressModeV>("addressModeV")
            .Member<&Sampler::Descriptor::addressModeW>("addressModeW")
            .Member<&Sampler::Descriptor::minLod>("minLod")
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.f))
            .Member<&Sampler::Descriptor::maxLod>("maxLod")
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(0.f))
            .Member<&Sampler::Descriptor::maxAnisotropy>("maxAnisotropy")
            .Property(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN), Any(1.f))
            .Member<&Sampler::Descriptor::anisotropyEnable>("anisotropyEnable");

        context->Register<MaterialAssetData>("MaterialAssetData")
            .BinLoad<&MaterialAssetData::Load>()
            .BinSave<&MaterialAssetData::Save>()
            .JsonLoad<&JsonLoadMaterialAssetData>()
            .JsonSave<&JsonSaveMaterialAssetData>();

        context->Register<MaterialInstanceSource>("MaterialInstanceSource")
            .JsonLoad<&JsonLoadMaterialInstanceSource>()
            .JsonSave<&JsonSaveMaterialInstanceSource>();
    }

} // namespace sky::aurora

namespace sky {
    namespace {
        template <typename T, typename... Values>
        bool OneOf(T value, Values... values)
        {
            return ((value == values) || ...);
        }

        bool ValidCompare(aurora::CompareOp value)
        {
            using enum aurora::CompareOp;
            return OneOf(value, NEVER, LESS, EQUAL, LESS_OR_EQUAL, GREATER, NOT_EQUAL, GREATER_OR_EQUAL, ALWAYS);
        }

        bool ValidStencil(aurora::StencilOp value)
        {
            using enum aurora::StencilOp;
            return OneOf(value, KEEP, ZERO, REPLACE, INCREMENT_AND_CLAMP, DECREMENT_AND_CLAMP, INVERT, INCREMENT_AND_WRAP, DECREMENT_AND_WRAP);
        }

        bool ValidRenderState(const aurora::MaterialRenderState &value)
        {
            using namespace aurora;
            const auto &depth  = value.depthStencil;
            const auto &raster = value.rasterState;
            if (!ValidCompare(depth.compareOp) || depth.rsv || !std::isfinite(depth.minDepth) || !std::isfinite(depth.maxDepth) ||
                depth.minDepth < 0 || depth.maxDepth > 1 || depth.minDepth > depth.maxDepth ||
                (raster.cullMode.value & ~(uint32_t(CullModeFlagBits::FRONT) | uint32_t(CullModeFlagBits::BACK))) ||
                !OneOf(raster.frontFace, FrontFace::CW, FrontFace::CCW) ||
                !OneOf(raster.polygonMode, PolygonMode::FILL, PolygonMode::LINE, PolygonMode::POINT) ||
                !std::isfinite(raster.depthBiasConstantFactor) || !std::isfinite(raster.depthBiasClamp) ||
                !std::isfinite(raster.depthBiasSlopeFactor) || !std::isfinite(raster.lineWidth) || raster.lineWidth <= 0) {
                return false;
            }
            for (const auto *stencil : {&depth.front, &depth.back}) {
                if (!ValidStencil(stencil->failOp) || !ValidStencil(stencil->passOp) || !ValidStencil(stencil->depthFailOp) ||
                    !ValidCompare(stencil->compareOp)) {
                    return false;
                }
            }
            for (const auto &blend : value.blendStates) {
                if ((blend.writeMask & ~0xFU) != 0u || static_cast<uint32_t>(blend.srcColor) >= static_cast<uint32_t>(BlendFactor::END) ||
                    static_cast<uint32_t>(blend.dstColor) >= static_cast<uint32_t>(BlendFactor::END) ||
                    static_cast<uint32_t>(blend.srcAlpha) >= static_cast<uint32_t>(BlendFactor::END) ||
                    static_cast<uint32_t>(blend.dstAlpha) >= static_cast<uint32_t>(BlendFactor::END) ||
                    static_cast<uint32_t>(blend.colorBlendOp) >= static_cast<uint32_t>(BlendOp::END) ||
                    static_cast<uint32_t>(blend.alphaBlendOp) >= static_cast<uint32_t>(BlendOp::END)) {
                    return false;
                }
            }
            return true;
        }

        bool BoundedName(const std::string &value)
        {
            return !value.empty() && value.size() <= 4096 && value.find('\0') == std::string::npos;
        }

        bool ValidShaderRef(const aurora::ShaderRef &value)
        {
            if (!BoundedName(value.relativePath) || !BoundedName(value.entry) || value.relativePath.front() == '/' ||
                value.relativePath.find(':') != std::string::npos || value.relativePath.find('\\') != std::string::npos) {
                return false;
            }
            const std::string_view path(value.relativePath);
            for (size_t start = 0; start < path.size();) {
                const size_t end  = path.find('/', start);
                const auto   part = path.substr(start, end == std::string_view::npos ? path.size() - start : end - start);
                if (part.empty() || part == "." || part == "..") {
                    return false;
                }
                if (end == std::string_view::npos) {
                    return true;
                }
                start = end + 1;
            }
            return false;
        }

        bool FiniteMaterialValue(const aurora::MaterialPropertyValue &value)
        {
            return std::visit(
                [](const auto &typed) {
                    using T = std::decay_t<decltype(typed)>;
                    if constexpr (std::is_same_v<T, float>) {
                        return std::isfinite(typed);
                    } else if constexpr (std::is_same_v<T, Vector2> || std::is_same_v<T, Vector3> || std::is_same_v<T, Vector4> ||
                                         std::is_same_v<T, Matrix4>) {
                        for (const float component : typed.v) {
                            if (!std::isfinite(component)) {
                                return false;
                            }
                        }
                    }
                    return true;
                },
                value);
        }
    } // namespace

    ProductStatus AssetTraits<aurora::Material>::ValidateTransient(const DataType                     &data,
                                                                   std::span<const uint8_t>            bulk,
                                                                   std::vector<AssetProductReference> &references)
    {
        using namespace aurora;
        std::string error;
        if (!bulk.empty() || !ValidateMaterialAssetData(data, error)) {
            return {ProductError::InvalidData, bulk.empty() ? error : "Transient Material does not support bulk data"};
        }
        for (const auto &technique : data.techniques) {
            if (!BoundedName(technique.tag) || !ValidShaderRef(technique.program.vertex) || !ValidShaderRef(technique.program.fragment) ||
                !technique.program.compute.entry.empty() || !ValidRenderState(technique.renderState) ||
                technique.program.variant.entries.size() > 1024) {
                return {ProductError::InvalidData, "Transient Material technique or render state is invalid"};
            }
            std::set<Name> keys;
            for (const auto &entry : technique.program.variant.entries) {
                if (entry.key.Empty() || !keys.insert(entry.key).second ||
                    static_cast<uint32_t>(entry.type) >= static_cast<uint32_t>(ShaderVariantType::END) ||
                    (entry.type == ShaderVariantType::BOOL && entry.value > 1)) {
                    return {ProductError::InvalidData, "Transient Material shader variant values are invalid"};
                }
            }
            for (const auto &alias : technique.aliases) {
                if (!BoundedName(alias.alias) || !BoundedName(alias.target)) {
                    return {ProductError::InvalidData, "Transient Material aliases are invalid"};
                }
            }
        }
        std::vector<AssetProductReference> candidate;
        for (const auto &property : data.properties) {
            if (!BoundedName(property.name) || !FiniteMaterialValue(property.value)) {
                return {ProductError::InvalidData, "Transient Material property names or numeric values are invalid"};
            }
            if (const auto *texture = std::get_if<Uuid>(&property.value); texture && *texture) {
                candidate.push_back({*texture, std::string(AssetTraits<Texture>::ASSET_TYPE)});
            }
        }
        references = std::move(candidate);
        return {};
    }
} // namespace sky
