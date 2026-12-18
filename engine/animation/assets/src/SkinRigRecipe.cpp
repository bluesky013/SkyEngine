#include <animation/assets/SkinRigRecipe.h>

#include <animation/assets/SkeletonAsset.h>
#include <animation/core/AnimationMath.h>
#include <rapidjson/document.h>
#include <rapidjson/prettywriter.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <cmath>

namespace sky::animation {

    namespace {
        bool IsValidSolverModeString(std::string_view mode) noexcept
        {
            return mode == "rigid_parts" || mode == "bone_capsule" || mode == "geodesic_voxel";
        }

        bool ParseUuidStrict(std::string_view text, Uuid &out)
        {
            out = {};
            if (text.empty() || text == Uuid{}.ToString()) {
                return true;
            }
            out = Uuid::CreateFromString(text);
            return static_cast<bool>(out);
        }

        bool ReadFloatOpt(const rapidjson::Value &obj, const char *key, float &out)
        {
            if (!obj.HasMember(key)) { return true; }
            if (!obj[key].IsNumber()) { return false; }
            out = static_cast<float>(obj[key].GetDouble());
            return true;
        }

        bool ReadUintOpt(const rapidjson::Value &obj, const char *key, uint32_t &out)
        {
            if (!obj.HasMember(key)) { return true; }
            if (!obj[key].IsUint()) { return false; }
            out = obj[key].GetUint();
            return true;
        }

        bool ReadBoolOpt(const rapidjson::Value &obj, const char *key, bool &out)
        {
            if (!obj.HasMember(key)) { return true; }
            if (!obj[key].IsBool()) { return false; }
            out = obj[key].GetBool();
            return true;
        }

        bool ReadStrOpt(const rapidjson::Value &obj, const char *key, std::string &out)
        {
            if (!obj.HasMember(key)) { return true; }
            if (!obj[key].IsString()) { return false; }
            out = obj[key].GetString();
            return true;
        }

        bool ReadVec3Opt(const rapidjson::Value &obj, const char *key, Vector3 &out, const Vector3 &fallback)
        {
            out = fallback;
            if (!obj.HasMember(key)) { return true; }
            const auto &v = obj[key];
            if (!v.IsArray() || v.Size() != 3) { return false; }
            for (rapidjson::SizeType i = 0; i < 3; ++i) {
                if (!v[i].IsNumber() || !std::isfinite(v[i].GetDouble())) { return false; }
            }
            out = Vector3{static_cast<float>(v[0].GetDouble()), static_cast<float>(v[1].GetDouble()), static_cast<float>(v[2].GetDouble())};
            return true;
        }

        template <typename Writer>
        void WriteVec3(Writer &w, const char *key, const Vector3 &v)
        {
            w.Key(key);
            w.StartArray();
            w.Double(v.x);
            w.Double(v.y);
            w.Double(v.z);
            w.EndArray();
        }
    } // namespace

    AnimationStatus ValidateSkinRigRecipe(const SkinRigRecipeData &recipe)
    {
        if (recipe.version != SkinRigRecipeData::CURRENT_VERSION) {
            return AnimationStatus::Error(AnimationError::UnsupportedVersion, "unsupported .skinrig recipe version");
        }
        if (!recipe.sourceMesh) {
            return AnimationStatus::Error(AnimationError::InvalidSkinning, ".skinrig requires a valid sourceMesh UUID");
        }
        if (!recipe.skeleton && !recipe.hasInlineSkeleton) {
            return AnimationStatus::Error(AnimationError::InvalidSkinning, ".skinrig requires either skeleton UUID or inlineSkeleton");
        }
        if (recipe.hasInlineSkeleton) {
            if (const auto s = Skeleton::Validate(recipe.inlineSkeleton); !s) {
                return s;
            }
        }
        if (!IsValidSolverModeString(recipe.solverMode)) {
            return AnimationStatus::Error(AnimationError::InvalidSkinning, "invalid .skinrig solverMode: " + recipe.solverMode);
        }
        if (!std::isfinite(recipe.defaultRadius) || recipe.defaultRadius <= 0.f || !std::isfinite(recipe.falloffPower) ||
            recipe.falloffPower <= 0.f || !std::isfinite(recipe.smoothingStrength) || recipe.smoothingStrength < 0.f ||
            recipe.smoothingStrength > 1.f || recipe.smoothingIterations > 16u) {
            return AnimationStatus::Error(AnimationError::InvalidSkinning, "invalid .skinrig numeric parameters");
        }
        for (const auto &pb : recipe.partBindings) {
            if (pb.partName.empty() || pb.boneName.empty()) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, "partBinding requires non-empty partName and boneName");
            }
        }
        for (const auto &env : recipe.envelopes) {
            if (env.boneName.empty() || !std::isfinite(env.radius) || env.radius <= 0.f || !std::isfinite(env.falloff) ||
                env.falloff <= 0.f || !IsFiniteVec3(env.tipOffset)) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, "invalid bone envelope in .skinrig");
            }
        }
        for (const auto &ov : recipe.overrides) {
            if (ov.boneName.empty() || (ov.kind != "sphere" && ov.kind != "vertices") || !std::isfinite(ov.weight) ||
                ov.weight < 0.f || ov.weight > 1.f) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, "invalid weight override in .skinrig");
            }
            if (ov.kind == "sphere" && (!IsFiniteVec3(ov.center) || !std::isfinite(ov.radius) || ov.radius <= 0.f)) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, "sphere override requires finite center and positive radius");
            }
        }
        return AnimationStatus::Ok();
    }

    AnimationStatus ParseSkinRigRecipe(std::string_view jsonText, SkinRigRecipeData &outRecipe)
    {
        if (jsonText.empty() || jsonText.size() > (8u * 1024u * 1024u)) {
            return AnimationStatus::Error(AnimationError::InvalidSkinning, ".skinrig source is empty or exceeds 8 MiB");
        }
        rapidjson::Document doc;
        doc.Parse(jsonText.data(), jsonText.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            return AnimationStatus::Error(AnimationError::InvalidSkinning, ".skinrig is not valid JSON");
        }

        SkinRigRecipeData parsed;
        if (!ReadUintOpt(doc, "version", parsed.version)) {
            return AnimationStatus::Error(AnimationError::UnsupportedVersion, ".skinrig 'version' must be unsigned integer");
        }
        if (!doc.HasMember("sourceMesh") || !doc["sourceMesh"].IsString() || !ParseUuidStrict(doc["sourceMesh"].GetString(), parsed.sourceMesh)) {
            return AnimationStatus::Error(AnimationError::InvalidSkinning, ".skinrig requires valid string 'sourceMesh' UUID");
        }
        if (doc.HasMember("skeleton") && (!doc["skeleton"].IsString() || !ParseUuidStrict(doc["skeleton"].GetString(), parsed.skeleton))) {
            return AnimationStatus::Error(AnimationError::InvalidSkinning, ".skinrig 'skeleton' is not a valid UUID");
        }
        if (doc.HasMember("inlineSkeleton")) {
            if (!doc["inlineSkeleton"].IsObject()) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, ".skinrig 'inlineSkeleton' must be object");
            }
            rapidjson::StringBuffer                    buf;
            rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
            doc["inlineSkeleton"].Accept(writer);
            if (const auto s = ParseSkeletonSource(std::string_view(buf.GetString(), buf.GetSize()), parsed.inlineSkeleton); !s) {
                return s;
            }
            parsed.hasInlineSkeleton = true;
        }
        if (!ReadStrOpt(doc, "solverMode", parsed.solverMode) || !ReadFloatOpt(doc, "defaultRadius", parsed.defaultRadius) ||
            !ReadFloatOpt(doc, "falloffPower", parsed.falloffPower) || !ReadUintOpt(doc, "smoothingIterations", parsed.smoothingIterations) ||
            !ReadFloatOpt(doc, "smoothingStrength", parsed.smoothingStrength) || !ReadBoolOpt(doc, "mirrorX", parsed.mirrorX) ||
            !ReadBoolOpt(doc, "optimize", parsed.optimize)) {
            return AnimationStatus::Error(AnimationError::InvalidSkinning, ".skinrig has invalid solver field type");
        }
        if (doc.HasMember("partBindings")) {
            if (!doc["partBindings"].IsArray()) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, ".skinrig 'partBindings' must be array");
            }
            for (const auto &v : doc["partBindings"].GetArray()) {
                if (!v.IsObject() || !v.HasMember("part") || !v["part"].IsString() || !v.HasMember("bone") || !v["bone"].IsString()) {
                    return AnimationStatus::Error(AnimationError::InvalidSkinning, "partBindings entry requires 'part' and 'bone'");
                }
                parsed.partBindings.push_back({v["part"].GetString(), v["bone"].GetString()});
            }
        }
        if (doc.HasMember("envelopes")) {
            if (!doc["envelopes"].IsArray()) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, ".skinrig 'envelopes' must be array");
            }
            for (const auto &v : doc["envelopes"].GetArray()) {
                if (!v.IsObject() || !v.HasMember("bone") || !v["bone"].IsString()) {
                    return AnimationStatus::Error(AnimationError::InvalidSkinning, "envelopes entry requires 'bone'");
                }
                SkinRigEnvelopeEntry env;
                env.boneName = v["bone"].GetString();
                if (!ReadFloatOpt(v, "radius", env.radius) || !ReadFloatOpt(v, "falloff", env.falloff) ||
                    !ReadVec3Opt(v, "tipOffset", env.tipOffset, VEC3_ZERO)) {
                    return AnimationStatus::Error(AnimationError::InvalidSkinning, "invalid envelope entry in .skinrig");
                }
                parsed.envelopes.push_back(std::move(env));
            }
        }
        if (doc.HasMember("overrides")) {
            if (!doc["overrides"].IsArray()) {
                return AnimationStatus::Error(AnimationError::InvalidSkinning, ".skinrig 'overrides' must be array");
            }
            for (const auto &v : doc["overrides"].GetArray()) {
                if (!v.IsObject() || !v.HasMember("bone") || !v["bone"].IsString()) {
                    return AnimationStatus::Error(AnimationError::InvalidSkinning, "overrides entry requires 'bone'");
                }
                SkinRigWeightOverrideEntry ov;
                ov.boneName = v["bone"].GetString();
                if (!ReadStrOpt(v, "kind", ov.kind) || !ReadFloatOpt(v, "weight", ov.weight) || !ReadFloatOpt(v, "radius", ov.radius) ||
                    !ReadVec3Opt(v, "center", ov.center, VEC3_ZERO)) {
                    return AnimationStatus::Error(AnimationError::InvalidSkinning, "invalid override entry in .skinrig");
                }
                if (v.HasMember("vertices")) {
                    if (!v["vertices"].IsArray()) {
                        return AnimationStatus::Error(AnimationError::InvalidSkinning, "override vertices must be array");
                    }
                    for (const auto &idx : v["vertices"].GetArray()) {
                        if (!idx.IsUint()) {
                            return AnimationStatus::Error(AnimationError::InvalidSkinning, "override vertex index must be uint");
                        }
                        ov.vertices.push_back(idx.GetUint());
                    }
                }
                parsed.overrides.push_back(std::move(ov));
            }
        }
        if (const auto s = ValidateSkinRigRecipe(parsed); !s) {
            return s;
        }
        outRecipe = std::move(parsed);
        return AnimationStatus::Ok();
    }

    AnimationStatus WriteSkinRigRecipe(const SkinRigRecipeData &recipe, std::string &outJson)
    {
        if (const auto s = ValidateSkinRigRecipe(recipe); !s) {
            return s;
        }
        rapidjson::StringBuffer                          buf;
        rapidjson::PrettyWriter<rapidjson::StringBuffer> w(buf);
        w.StartObject();
        w.Key("version");             w.Uint(recipe.version);
        w.Key("sourceMesh");          w.String(recipe.sourceMesh.ToString().c_str());
        if (recipe.skeleton) { w.Key("skeleton"); w.String(recipe.skeleton.ToString().c_str()); }
        if (recipe.hasInlineSkeleton) {
            std::string skelJson;
            if (const auto s = WriteSkeletonSource(recipe.inlineSkeleton, skelJson); !s) { return s; }
            rapidjson::Document skelDoc;
            skelDoc.Parse(skelJson.data(), skelJson.size());
            w.Key("inlineSkeleton");
            skelDoc.Accept(w);
        }
        w.Key("solverMode");          w.String(recipe.solverMode.c_str());
        w.Key("defaultRadius");       w.Double(recipe.defaultRadius);
        w.Key("falloffPower");        w.Double(recipe.falloffPower);
        w.Key("smoothingIterations"); w.Uint(recipe.smoothingIterations);
        w.Key("smoothingStrength");   w.Double(recipe.smoothingStrength);
        w.Key("mirrorX");             w.Bool(recipe.mirrorX);
        w.Key("optimize");            w.Bool(recipe.optimize);

        if (!recipe.partBindings.empty()) {
            w.Key("partBindings");
            w.StartArray();
            for (const auto &pb : recipe.partBindings) {
                w.StartObject();
                w.Key("part"); w.String(pb.partName.c_str());
                w.Key("bone"); w.String(pb.boneName.c_str());
                w.EndObject();
            }
            w.EndArray();
        }
        if (!recipe.envelopes.empty()) {
            w.Key("envelopes");
            w.StartArray();
            for (const auto &env : recipe.envelopes) {
                w.StartObject();
                w.Key("bone");    w.String(env.boneName.c_str());
                w.Key("radius");  w.Double(env.radius);
                w.Key("falloff"); w.Double(env.falloff);
                WriteVec3(w, "tipOffset", env.tipOffset);
                w.EndObject();
            }
            w.EndArray();
        }
        if (!recipe.overrides.empty()) {
            w.Key("overrides");
            w.StartArray();
            for (const auto &ov : recipe.overrides) {
                w.StartObject();
                w.Key("kind");   w.String(ov.kind.c_str());
                w.Key("bone");   w.String(ov.boneName.c_str());
                w.Key("weight"); w.Double(ov.weight);
                if (ov.kind == "sphere") {
                    WriteVec3(w, "center", ov.center);
                    w.Key("radius"); w.Double(ov.radius);
                } else {
                    w.Key("vertices");
                    w.StartArray();
                    for (const uint32_t idx : ov.vertices) { w.Uint(idx); }
                    w.EndArray();
                }
                w.EndObject();
            }
            w.EndArray();
        }
        w.EndObject();
        outJson.assign(buf.GetString(), buf.GetSize());
        return AnimationStatus::Ok();
    }

} // namespace sky::animation
