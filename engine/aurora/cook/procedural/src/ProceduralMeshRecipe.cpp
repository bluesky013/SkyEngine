//
// Declarative .skymesh recipe parser, evaluator, and incremental node patcher.
//

#include <aurora/cook/procedural/ProceduralMeshRecipe.h>

#include <aurora/cook/procedural/ProceduralGeometry.h>
#include <aurora/cook/procedural/ProceduralSdf.h>
#include <core/math/Quaternion.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace sky::aurora::cook {
namespace {

    using JsonValue = rapidjson::Value;

    constexpr uint32_t kMaxRecipeDepth         = 16;
    constexpr uint32_t kMaxTotalNodes          = 2048;
    constexpr uint32_t kMaxMaterialSlots       = 8192;
    constexpr uint64_t kMaxProceduralVertices  = 500000u;
    constexpr uint64_t kMaxProceduralTriangles = 250000u;

    struct RecipeBudget {
        uint32_t visitedNodes = 0;
        uint64_t vertices     = 0;
        uint64_t triangles    = 0;

        ProceduralRecipeStatus CheckAdditional(uint64_t addVerts, uint64_t addTris) const
        {
            if (vertices + addVerts > kMaxProceduralVertices) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_SCHEMA,
                                                     "procedural recipe exceeds vertex budget");
            }
            if (triangles + addTris > kMaxProceduralTriangles) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_SCHEMA,
                                                     "procedural recipe exceeds triangle budget");
            }
            return ProceduralRecipeStatus::Success();
        }
    };

    float ReadFloat(const JsonValue &obj, const char *key, float fallback)
    {
        if (obj.IsObject() && obj.HasMember(key) && obj[key].IsNumber()) {
            const float v = static_cast<float>(obj[key].GetDouble());
            if (std::isfinite(v)) {
                return v;
            }
        }
        return fallback;
    }

    uint32_t ReadUint(const JsonValue &obj, const char *key, uint32_t fallback)
    {
        if (obj.IsObject() && obj.HasMember(key) && obj[key].IsUint()) {
            return obj[key].GetUint();
        }
        return fallback;
    }

    bool ReadBool(const JsonValue &obj, const char *key, bool fallback)
    {
        if (obj.IsObject() && obj.HasMember(key) && obj[key].IsBool()) {
            return obj[key].GetBool();
        }
        return fallback;
    }

    bool ReadVec3Array(const JsonValue &val, Vector3 &out)
    {
        if (val.IsArray() && val.Size() == 3 && val[0].IsNumber() && val[1].IsNumber() && val[2].IsNumber()) {
            const Vector3 candidate = {static_cast<float>(val[0].GetDouble()),
                                       static_cast<float>(val[1].GetDouble()),
                                       static_cast<float>(val[2].GetDouble())};
            if (!std::isfinite(candidate.x) || !std::isfinite(candidate.y) || !std::isfinite(candidate.z)) {
                return false;
            }
            out = candidate;
            return true;
        }
        if (val.IsObject() && val.HasMember("x") && val.HasMember("y") && val.HasMember("z") &&
            val["x"].IsNumber() && val["y"].IsNumber() && val["z"].IsNumber()) {
            const Vector3 candidate = {static_cast<float>(val["x"].GetDouble()),
                                       static_cast<float>(val["y"].GetDouble()),
                                       static_cast<float>(val["z"].GetDouble())};
            if (!std::isfinite(candidate.x) || !std::isfinite(candidate.y) || !std::isfinite(candidate.z)) {
                return false;
            }
            out = candidate;
            return true;
        }
        return false;
    }

    bool ReadVec2List(const JsonValue &val, std::vector<Vector2> &out)
    {
        out.clear();
        if (!val.IsArray()) {
            return false;
        }
        out.reserve(val.Size());
        for (rapidjson::SizeType i = 0; i < val.Size(); ++i) {
            const auto &pt = val[i];
            if (pt.IsArray() && pt.Size() == 2 && pt[0].IsNumber() && pt[1].IsNumber()) {
                const float x = static_cast<float>(pt[0].GetDouble());
                const float y = static_cast<float>(pt[1].GetDouble());
                if (!std::isfinite(x) || !std::isfinite(y)) {
                    return false;
                }
                out.emplace_back(x, y);
            } else {
                return false;
            }
        }
        return true;
    }

    bool ReadVec3List(const JsonValue &val, std::vector<Vector3> &out)
    {
        out.clear();
        if (!val.IsArray()) {
            return false;
        }
        out.reserve(val.Size());
        for (rapidjson::SizeType i = 0; i < val.Size(); ++i) {
            Vector3 v;
            if (!ReadVec3Array(val[i], v)) {
                return false;
            }
            out.push_back(v);
        }
        return true;
    }

    GeometryAxis ParseAxis(const JsonValue &obj, const char *key, GeometryAxis fallback = GeometryAxis::Y)
    {
        if (!obj.IsObject() || !obj.HasMember(key) || !obj[key].IsString()) {
            return fallback;
        }
        const std::string_view s(obj[key].GetString(), obj[key].GetStringLength());
        if (s == "x" || s == "X") {
            return GeometryAxis::X;
        }
        if (s == "y" || s == "Y") {
            return GeometryAxis::Y;
        }
        if (s == "z" || s == "Z") {
            return GeometryAxis::Z;
        }
        return fallback;
    }

    bool ParsePivot(std::string_view text, ProceduralPivotMode &outPivot)
    {
        if (text == "origin" || text == "ORIGIN") {
            outPivot = ProceduralPivotMode::ORIGIN;
            return true;
        }
        if (text == "bottom_center" || text == "BOTTOM_CENTER") {
            outPivot = ProceduralPivotMode::BOTTOM_CENTER;
            return true;
        }
        if (text == "center" || text == "CENTER") {
            outPivot = ProceduralPivotMode::CENTER;
            return true;
        }
        return false;
    }

    ProceduralRecipeStatus MakeLocalTransform(const JsonValue &node, Matrix4 &outMatrix)
    {
        Vector3 translation = VEC3_ZERO;
        Vector3 rotationDeg = VEC3_ZERO;
        Vector3 scale       = VEC3_ONE;

        if (node.HasMember("transform")) {
            if (!node["transform"].IsObject()) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "'transform' must be an object");
            }
            const auto &tr = node["transform"];
            if (tr.HasMember("translation") && !ReadVec3Array(tr["translation"], translation)) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "invalid 'transform.translation'");
            }
            if (tr.HasMember("rotationDeg") && !ReadVec3Array(tr["rotationDeg"], rotationDeg)) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "invalid 'transform.rotationDeg'");
            }
            if (tr.HasMember("scale")) {
                if (!ReadVec3Array(tr["scale"], scale) || std::abs(scale.x) < 1e-6f || std::abs(scale.y) < 1e-6f ||
                    std::abs(scale.z) < 1e-6f) {
                    return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                         "invalid or zero 'transform.scale'");
                }
            }
        }

        // Quaternion::FromEulerYZX expects degrees.
        Quaternion q;
        q.FromEulerYZX(rotationDeg);

        Matrix4 sMat = Matrix4::Identity();
        sMat[0][0]   = scale.x;
        sMat[1][1]   = scale.y;
        sMat[2][2]   = scale.z;

        Matrix4 tMat = Matrix4::Identity();
        tMat[3][0]   = translation.x;
        tMat[3][1]   = translation.y;
        tMat[3][2]   = translation.z;

        outMatrix = tMat * q.ToMatrix() * sMat;
        return ProceduralRecipeStatus::Success();
    }

    enum class ModifierPhase : uint8_t { LOCAL_ONLY = 0, WORLD_ONLY, ALL, END };

    bool IsLocalSpaceModifier(std::string_view type)
    {
        return type == "taper" || type == "twist" || type == "bend" || type == "noise_displace";
    }

    bool IsKnownModifier(std::string_view type)
    {
        return IsLocalSpaceModifier(type) || type == "mirror" || type == "linear_array" || type == "radial_array" ||
               type == "smooth_normals" || type == "flat_normals";
    }

    ProceduralRecipeStatus ValidateModifiersList(const JsonValue &node)
    {
        if (!node.HasMember("modifiers")) {
            return ProceduralRecipeStatus::Success();
        }
        if (!node["modifiers"].IsArray()) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "'modifiers' must be an array");
        }
        const auto &mods = node["modifiers"];
        for (rapidjson::SizeType i = 0; i < mods.Size(); ++i) {
            const auto &m = mods[i];
            if (!m.IsObject() || !m.HasMember("type") || !m["type"].IsString()) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "modifier missing string 'type'");
            }
            const std::string_view type(m["type"].GetString(), m["type"].GetStringLength());
            if (!IsKnownModifier(type)) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                     "unsupported modifier type: " + std::string(type));
            }
        }
        return ProceduralRecipeStatus::Success();
    }

    void AccumulateMirrorAxisToken(std::string_view ax, bool &mx, bool &my, bool &mz)
    {
        mx = mx || ax == "x" || ax == "X";
        my = my || ax == "y" || ax == "Y";
        mz = mz || ax == "z" || ax == "Z";
    }

    // Applies modifiers in the requested phase, enforcing vertex/triangle budgets BEFORE expanding arrays or mirrors.
    // `budget` tracks already-committed geometry plus `streams` (which is updated in place).
    ProceduralRecipeStatus ApplyModifiers(const JsonValue &node,
                                          GeometryStreams &streams,
                                          ModifierPhase    phase,
                                          RecipeBudget    &budget)
    {
        if (!node.HasMember("modifiers") || !node["modifiers"].IsArray()) {
            return ProceduralRecipeStatus::Success();
        }
        const auto &mods = node["modifiers"];
        for (rapidjson::SizeType i = 0; i < mods.Size(); ++i) {
            const auto            &m = mods[i];
            const std::string_view type(m["type"].GetString(), m["type"].GetStringLength());
            const bool             isLocal = IsLocalSpaceModifier(type);
            if ((phase == ModifierPhase::LOCAL_ONLY && !isLocal) || (phase == ModifierPhase::WORLD_ONLY && isLocal)) {
                continue;
            }

            const uint64_t curVerts = static_cast<uint64_t>(streams.positions.size());
            const uint64_t curTris  = static_cast<uint64_t>(streams.indices.size() / 3u);

            if (type == "mirror") {
                bool mx = false;
                bool my = false;
                bool mz = false;
                if (m.HasMember("axis") && m["axis"].IsString()) {
                    AccumulateMirrorAxisToken({m["axis"].GetString(), m["axis"].GetStringLength()}, mx, my, mz);
                }
                if (m.HasMember("axes") && m["axes"].IsArray()) {
                    for (rapidjson::SizeType a = 0; a < m["axes"].Size(); ++a) {
                        if (m["axes"][a].IsString()) {
                            AccumulateMirrorAxisToken({m["axes"][a].GetString(), m["axes"][a].GetStringLength()}, mx, my, mz);
                        }
                    }
                }
                const bool keepOriginal = ReadBool(m, "keepOriginal", true);
                if (!mx && !my && !mz) {
                    return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                         "mirror modifier requires 'axis' or 'axes' ('x'/'y'/'z')");
                }
                const uint64_t copies = (mx ? 2u : 1u) * (my ? 2u : 1u) * (mz ? 2u : 1u) - (keepOriginal ? 0u : 1u);
                const uint64_t extra  = copies > 1u ? copies - 1u : 0u;
                if (const auto bSt = budget.CheckAdditional(curVerts * extra, curTris * extra); !bSt) {
                    return bSt;
                }
                streams = MirrorGeometry(streams, mx, my, mz, keepOriginal);
            } else if (type == "linear_array") {
                const uint32_t count = std::clamp(ReadUint(m, "count", 2u), 1u, 128u);
                const uint64_t extra = count > 1u ? static_cast<uint64_t>(count - 1u) : 0u;
                if (const auto bSt = budget.CheckAdditional(curVerts * extra, curTris * extra); !bSt) {
                    return bSt;
                }
                Vector3 step = {1.0f, 0.0f, 0.0f};
                if (m.HasMember("offset") && !ReadVec3Array(m["offset"], step)) {
                    return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "invalid linear_array 'offset'");
                }
                const GeometryStreams base = streams;
                for (uint32_t k = 1; k < count; ++k) {
                    GeometryStreams copy  = base;
                    Matrix4         xform = Matrix4::Identity();
                    xform[3][0]           = step.x * static_cast<float>(k);
                    xform[3][1]           = step.y * static_cast<float>(k);
                    xform[3][2]           = step.z * static_cast<float>(k);
                    TransformGeometry(copy, xform);
                    AppendGeometry(streams, copy);
                }
            } else if (type == "radial_array") {
                const uint32_t count = std::clamp(ReadUint(m, "count", 4u), 1u, 128u);
                const uint64_t extra = count > 1u ? static_cast<uint64_t>(count - 1u) : 0u;
                if (const auto bSt = budget.CheckAdditional(curVerts * extra, curTris * extra); !bSt) {
                    return bSt;
                }
                const float           arcDeg = ReadFloat(m, "arcDeg", 360.0f);
                const auto            axis   = ParseAxis(m, "axis", GeometryAxis::Y);
                const GeometryStreams base   = streams;
                for (uint32_t k = 1; k < count; ++k) {
                    const float angleDeg = arcDeg * static_cast<float>(k) / static_cast<float>(count);
                    Quaternion  q;
                    if (axis == GeometryAxis::X) {
                        q.FromEulerYZX({angleDeg, 0.0f, 0.0f});
                    } else if (axis == GeometryAxis::Z) {
                        q.FromEulerYZX({0.0f, 0.0f, angleDeg});
                    } else {
                        q.FromEulerYZX({0.0f, angleDeg, 0.0f});
                    }
                    GeometryStreams copy = base;
                    TransformGeometry(copy, q.ToMatrix());
                    AppendGeometry(streams, copy);
                }
            } else if (type == "taper") {
                ApplyTaperModifier(streams, ReadFloat(m, "factor", 0.5f), ParseAxis(m, "axis", GeometryAxis::Y));
            } else if (type == "twist") {
                ApplyTwistModifier(streams, ReadFloat(m, "angleDeg", 90.0f) * (PI / 180.0f), ParseAxis(m, "axis", GeometryAxis::Y));
            } else if (type == "bend") {
                ApplyBendModifier(streams, ReadFloat(m, "angleDeg", 45.0f) * (PI / 180.0f), ParseAxis(m, "axis", GeometryAxis::Y));
            } else if (type == "noise_displace") {
                ApplyNoiseDisplaceModifier(streams,
                                           ReadFloat(m, "amplitude", 0.05f),
                                           ReadFloat(m, "frequency", 2.0f),
                                           ReadUint(m, "seed", 1337u));
            } else if (type == "smooth_normals") {
                ComputeNormalsAndTangents(streams, true);
            } else if (type == "flat_normals") {
                const uint64_t unweldedVerts = static_cast<uint64_t>(streams.indices.size());
                const uint64_t addVerts      = unweldedVerts > curVerts ? unweldedVerts - curVerts : 0u;
                if (const auto bSt = budget.CheckAdditional(addVerts, 0u); !bSt) {
                    return bSt;
                }
                ComputeNormalsAndTangents(streams, false);
            }

            const uint64_t newVerts = static_cast<uint64_t>(streams.positions.size());
            const uint64_t newTris  = static_cast<uint64_t>(streams.indices.size() / 3u);
            budget.vertices         = budget.vertices - curVerts + newVerts;
            budget.triangles        = budget.triangles - curTris + newTris;
        }
        return ProceduralRecipeStatus::Success();
    }

    ProceduralRecipeStatus ResolveNodeMaterialSlot(const JsonValue            &node,
                                                   uint32_t                    defaultMatSlot,
                                                   const ProceduralMeshResult &out,
                                                   uint32_t                   &outSlot)
    {
        if (node.HasMember("material")) {
            if (!node["material"].IsString()) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "'material' must be a slot name string");
            }
            const std::string_view name(node["material"].GetString(), node["material"].GetStringLength());
            for (size_t i = 0; i < out.materials.size(); ++i) {
                if (out.materials[i].name == name) {
                    outSlot = static_cast<uint32_t>(i);
                    return ProceduralRecipeStatus::Success();
                }
            }
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                 "unknown material slot name: " + std::string(name));
        }
        if (node.HasMember("materialSlot")) {
            if (!node["materialSlot"].IsUint()) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "'materialSlot' must be a uint");
            }
            const uint32_t slot = node["materialSlot"].GetUint();
            if (slot >= kMaxMaterialSlots) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "'materialSlot' exceeds maximum slot limit");
            }
            outSlot = slot;
            return ProceduralRecipeStatus::Success();
        }
        outSlot = defaultMatSlot;
        return ProceduralRecipeStatus::Success();
    }

    bool ParseSdfPrimitiveKind(std::string_view text, SdfPrimitiveKind &outKind)
    {
        if (text == "sphere") {
            outKind = SdfPrimitiveKind::SPHERE;
            return true;
        }
        if (text == "ellipsoid") {
            outKind = SdfPrimitiveKind::ELLIPSOID;
            return true;
        }
        if (text == "capsule") {
            outKind = SdfPrimitiveKind::CAPSULE;
            return true;
        }
        if (text == "round_cone") {
            outKind = SdfPrimitiveKind::ROUND_CONE;
            return true;
        }
        if (text == "box") {
            outKind = SdfPrimitiveKind::BOX;
            return true;
        }
        if (text == "torus") {
            outKind = SdfPrimitiveKind::TORUS;
            return true;
        }
        return false;
    }

    bool ParseSdfBooleanOp(std::string_view text, SdfBooleanOp &outOp)
    {
        if (text == "union") {
            outOp = SdfBooleanOp::UNION;
            return true;
        }
        if (text == "smooth_union") {
            outOp = SdfBooleanOp::SMOOTH_UNION;
            return true;
        }
        if (text == "subtract") {
            outOp = SdfBooleanOp::SUBTRACT;
            return true;
        }
        if (text == "smooth_subtract") {
            outOp = SdfBooleanOp::SMOOTH_SUBTRACT;
            return true;
        }
        if (text == "intersect") {
            outOp = SdfBooleanOp::INTERSECT;
            return true;
        }
        if (text == "smooth_intersect") {
            outOp = SdfBooleanOp::SMOOTH_INTERSECT;
            return true;
        }
        if (text == "paint") {
            outOp = SdfBooleanOp::PAINT;
            return true;
        }
        return false;
    }

    bool ParseSdfDetailKind(std::string_view text, SdfDetailKind &outKind)
    {
        if (text == "fbm") {
            outKind = SdfDetailKind::FBM;
            return true;
        }
        if (text == "fur") {
            outKind = SdfDetailKind::FUR;
            return true;
        }
        if (text == "ridged") {
            outKind = SdfDetailKind::RIDGED;
            return true;
        }
        return false;
    }

    ProceduralRecipeStatus EvaluateSdfSculptNode(const JsonValue      &node,
                                                 const JsonValue      &params,
                                                 const Matrix4        &worldXform,
                                                 uint32_t              defaultMatSlot,
                                                 RecipeBudget         &budget,
                                                 ProceduralMeshResult &out)
    {
        if (!params.HasMember("primitives") || !params["primitives"].IsArray() || params["primitives"].Empty()) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                 "sdf_sculpt requires non-empty 'params.primitives' array");
        }

        SdfSculptDesc desc;
        desc.resolution       = ReadUint(params, "resolution", 96u);
        desc.smoothIterations = ReadUint(params, "smoothIterations", 6u);
        desc.projectToSurface = ReadBool(params, "projectToSurface", true);
        desc.maxVertices      = budget.vertices < kMaxProceduralVertices ? (kMaxProceduralVertices - budget.vertices) : 0u;
        desc.maxTriangles     = budget.triangles < kMaxProceduralTriangles ? (kMaxProceduralTriangles - budget.triangles) : 0u;

        const bool hasBoundsMin = params.HasMember("boundsMin");
        const bool hasBoundsMax = params.HasMember("boundsMax");
        if (hasBoundsMin != hasBoundsMax) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                 "sdf_sculpt requires both 'boundsMin' and 'boundsMax' when specifying manual bounds");
        }
        if (hasBoundsMin) {
            if (!ReadVec3Array(params["boundsMin"], desc.boundsMin) || !ReadVec3Array(params["boundsMax"], desc.boundsMax)) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                     "sdf_sculpt 'boundsMin'/'boundsMax' must be 3-number arrays");
            }
            desc.autoBounds = false;
        }

        const auto &primsJson = params["primitives"];
        if (primsJson.Size() > kMaxSdfPrimitives) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "sdf_sculpt primitive count exceeds limit");
        }
        desc.primitives.reserve(primsJson.Size());
        for (rapidjson::SizeType i = 0; i < primsJson.Size(); ++i) {
            const auto &p = primsJson[i];
            if (!p.IsObject() || !p.HasMember("shape") || !p["shape"].IsString()) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                     "sdf_sculpt primitive requires string 'shape'");
            }
            SdfPrimitive sp;
            const std::string_view shapeStr(p["shape"].GetString(), p["shape"].GetStringLength());
            if (!ParseSdfPrimitiveKind(shapeStr, sp.kind)) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                     "unsupported sdf_sculpt shape: " + std::string(shapeStr));
            }
            if (p.HasMember("op")) {
                if (!p["op"].IsString()) {
                    return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "sdf_sculpt primitive 'op' must be string");
                }
                const std::string_view opStr(p["op"].GetString(), p["op"].GetStringLength());
                if (!ParseSdfBooleanOp(opStr, sp.op)) {
                    return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                         "unsupported sdf_sculpt op: " + std::string(opStr));
                }
            }
            if (p.HasMember("center") && !ReadVec3Array(p["center"], sp.center)) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "invalid sdf_sculpt primitive 'center'");
            }
            if (p.HasMember("rotationDeg") && !ReadVec3Array(p["rotationDeg"], sp.rotationDeg)) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "invalid sdf_sculpt primitive 'rotationDeg'");
            }
            if (p.HasMember("radii")) {
                if (!ReadVec3Array(p["radii"], sp.radii)) {
                    return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "invalid sdf_sculpt primitive 'radii'");
                }
            } else if (p.HasMember("size")) {
                Vector3 sz = VEC3_ONE;
                if (!ReadVec3Array(p["size"], sz)) {
                    return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "invalid sdf_sculpt primitive 'size'");
                }
                sp.radii = sz * 0.5f;
            } else if (sp.kind == SdfPrimitiveKind::TORUS && (p.HasMember("majorRadius") || p.HasMember("minorRadius"))) {
                sp.radii = {ReadFloat(p, "majorRadius", 0.4f), ReadFloat(p, "minorRadius", 0.1f), 0.1f};
            } else if (p.HasMember("radius")) {
                const float r = ReadFloat(p, "radius", 0.5f);
                sp.radii      = {r, r, r};
            } else if (sp.kind == SdfPrimitiveKind::TORUS) {
                sp.radii = {0.4f, 0.1f, 0.1f};
            }
            if (p.HasMember("a") && !ReadVec3Array(p["a"], sp.pointA)) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "invalid sdf_sculpt primitive 'a'");
            }
            if (p.HasMember("b") && !ReadVec3Array(p["b"], sp.pointB)) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "invalid sdf_sculpt primitive 'b'");
            }
            const float defaultCapR = ReadFloat(p, "radius", 0.15f);
            sp.radiusA              = ReadFloat(p, "radiusA", defaultCapR);
            sp.radiusB              = ReadFloat(p, "radiusB", sp.radiusA);
            sp.roundness            = ReadFloat(p, "roundness", 0.0f);
            sp.smoothness           = ReadFloat(p, "k", ReadFloat(p, "smoothness", 0.04f));
            sp.mirrorX              = ReadBool(p, "mirrorX", false);
            sp.assignMaterial       = ReadBool(p, "assignMaterial", true);
            if (const auto mSt = ResolveNodeMaterialSlot(p, defaultMatSlot, out, sp.materialSlot); !mSt) {
                return mSt;
            }
            desc.primitives.push_back(sp);
        }

        if (params.HasMember("details")) {
            if (!params["details"].IsArray()) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "sdf_sculpt 'details' must be an array");
            }
            const auto &detJson = params["details"];
            if (detJson.Size() > kMaxSdfDetails) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "sdf_sculpt detail layer count exceeds limit");
            }
            desc.details.reserve(detJson.Size());
            for (rapidjson::SizeType i = 0; i < detJson.Size(); ++i) {
                const auto &d = detJson[i];
                if (!d.IsObject()) {
                    return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "sdf_sculpt detail entry must be an object");
                }
                SdfDetailLayer dl;
                if (d.HasMember("type")) {
                    if (!d["type"].IsString()) {
                        return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "sdf_sculpt detail 'type' must be string");
                    }
                    const std::string_view dt(d["type"].GetString(), d["type"].GetStringLength());
                    if (!ParseSdfDetailKind(dt, dl.kind)) {
                        return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                             "unsupported sdf_sculpt detail type: " + std::string(dt));
                    }
                }
                dl.amplitude   = ReadFloat(d, "amplitude", 0.005f);
                dl.frequency   = ReadFloat(d, "frequency", 24.0f);
                dl.octaves     = ReadUint(d, "octaves", 3u);
                dl.seed        = ReadUint(d, "seed", 1337u);
                dl.flowStretch = ReadFloat(d, "flowStretch", 4.5f);
                if (d.HasMember("flowDirection") && !ReadVec3Array(d["flowDirection"], dl.flowDirection)) {
                    return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "invalid sdf_sculpt detail 'flowDirection'");
                }
                if (d.HasMember("material") || d.HasMember("materialSlot")) {
                    dl.filterMaterial = true;
                    if (const auto mSt = ResolveNodeMaterialSlot(d, defaultMatSlot, out, dl.materialSlot); !mSt) {
                        return mSt;
                    }
                }
                if (d.HasMember("regionCenter")) {
                    if (!ReadVec3Array(d["regionCenter"], dl.regionCenter)) {
                        return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "invalid sdf_sculpt detail 'regionCenter'");
                    }
                    dl.useRegion     = true;
                    dl.regionRadius  = ReadFloat(d, "regionRadius", 0.5f);
                    dl.regionFalloff = ReadFloat(d, "regionFalloff", 0.1f);
                }
                desc.details.push_back(dl);
            }
        }

        std::vector<SdfSculptPart> sculptParts;
        std::string                sculptError;
        if (!GenerateSdfSculpt(desc, sculptParts, sculptError)) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, sculptError);
        }

        for (auto &sp : sculptParts) {
            const uint64_t pVerts = static_cast<uint64_t>(sp.streams.positions.size());
            const uint64_t pTris  = static_cast<uint64_t>(sp.streams.indices.size() / 3u);
            if (const auto bSt = budget.CheckAdditional(pVerts, pTris); !bSt) {
                return bSt;
            }
            budget.vertices += pVerts;
            budget.triangles += pTris;

            if (const auto localModSt = ApplyModifiers(node, sp.streams, ModifierPhase::LOCAL_ONLY, budget); !localModSt) {
                return localModSt;
            }
            TransformGeometry(sp.streams, worldXform);
            if (const auto worldModSt = ApplyModifiers(node, sp.streams, ModifierPhase::WORLD_ONLY, budget); !worldModSt) {
                return worldModSt;
            }

            ProceduralMeshPart part;
            if (node.HasMember("id") && node["id"].IsString()) {
                part.name = node["id"].GetString();
            }
            if (node.HasMember("boneTag") && node["boneTag"].IsString()) {
                part.boneTag = node["boneTag"].GetString();
            } else if (node.HasMember("bone") && node["bone"].IsString()) {
                part.boneTag = node["bone"].GetString();
            }
            part.streams       = std::move(sp.streams);
            part.materialIndex = sp.materialSlot;
            part.transform     = Matrix4::Identity();
            out.parts.push_back(std::move(part));
        }
        return ProceduralRecipeStatus::Success();
    }

    ProceduralRecipeStatus EvaluateNode(const JsonValue      &node,
                                        const Matrix4        &parentTransform,
                                        uint32_t              defaultMatSlot,
                                        uint32_t              depth,
                                        RecipeBudget         &budget,
                                        ProceduralMeshResult &out)
    {
        if (depth >= kMaxRecipeDepth) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_SCHEMA, "recipe node nesting exceeds limit");
        }
        if (++budget.visitedNodes > kMaxTotalNodes) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_SCHEMA, "recipe node count exceeds limit");
        }
        if (!node.IsObject() || !node.HasMember("op") || !node["op"].IsString()) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "node requires string 'op'");
        }
        if (const auto mValSt = ValidateModifiersList(node); !mValSt) {
            return mValSt;
        }

        Matrix4 localXform = Matrix4::Identity();
        if (const auto tSt = MakeLocalTransform(node, localXform); !tSt) {
            return tSt;
        }

        uint32_t matSlot = defaultMatSlot;
        if (const auto matSt = ResolveNodeMaterialSlot(node, defaultMatSlot, out, matSlot); !matSt) {
            return matSt;
        }

        const std::string_view op(node["op"].GetString(), node["op"].GetStringLength());
        const Matrix4          worldXform = parentTransform * localXform;

        if (op == "group") {
            if (!node.HasMember("children") || !node["children"].IsArray()) {
                return ProceduralRecipeStatus::Success();
            }
            const size_t partStart = out.parts.size();
            const auto  &children  = node["children"];
            for (rapidjson::SizeType i = 0; i < children.Size(); ++i) {
                const auto st = EvaluateNode(children[i], worldXform, matSlot, depth + 1, budget, out);
                if (!st) {
                    return st;
                }
            }
            if (node.HasMember("modifiers") && node["modifiers"].IsArray()) {
                for (size_t p = partStart; p < out.parts.size(); ++p) {
                    if (const auto modSt = ApplyModifiers(node, out.parts[p].streams, ModifierPhase::ALL, budget); !modSt) {
                        return modSt;
                    }
                }
            }
            return ProceduralRecipeStatus::Success();
        }

        const JsonValue &params = (node.HasMember("params") && node["params"].IsObject()) ? node["params"] : node;

        if (op == "sdf_sculpt") {
            return EvaluateSdfSculptNode(node, params, worldXform, matSlot, budget, out);
        }

        GeometryStreams streams;
        if (op == "cube") {
            streams = GenerateCube(std::max(ReadFloat(params, "size", 1.0f), 1e-4f));
        } else if (op == "box") {
            Vector3 size = VEC3_ONE;
            if (params.HasMember("size")) {
                ReadVec3Array(params["size"], size);
            } else {
                size.x = ReadFloat(params, "width", 1.0f);
                size.y = ReadFloat(params, "height", 1.0f);
                size.z = ReadFloat(params, "depth", 1.0f);
            }
            streams = GenerateBox(size,
                                  ReadUint(params, "segmentsX", 1u),
                                  ReadUint(params, "segmentsY", 1u),
                                  ReadUint(params, "segmentsZ", 1u));
        } else if (op == "plane") {
            streams = GeneratePlane(std::max(ReadFloat(params, "width", 1.0f), 1e-4f),
                                    std::max(ReadFloat(params, "depth", 1.0f), 1e-4f),
                                    std::clamp(ReadUint(params, "segmentsX", 1u), 1u, 128u),
                                    std::clamp(ReadUint(params, "segmentsZ", 1u), 1u, 128u));
        } else if (op == "sphere") {
            streams = GenerateSphere(std::max(ReadFloat(params, "radius", 0.5f), 1e-4f),
                                     std::clamp(ReadUint(params, "rings", 16u), 4u, 96u),
                                     std::clamp(ReadUint(params, "sectors", 24u), 6u, 128u));
        } else if (op == "cylinder") {
            const float rDef = std::max(ReadFloat(params, "radius", 0.5f), 1e-4f);
            streams          = GenerateCylinder(std::max(ReadFloat(params, "radiusTop", rDef), 0.0f),
                                                std::max(ReadFloat(params, "radiusBottom", rDef), 0.0f),
                                                std::max(ReadFloat(params, "height", 1.0f), 1e-4f),
                                                std::clamp(ReadUint(params, "sectors", ReadUint(params, "segments", 16u)), 4u, 128u));
        } else if (op == "cone") {
            streams = GenerateCone(std::max(ReadFloat(params, "radius", 0.5f), 1e-4f),
                                   std::max(ReadFloat(params, "height", 1.0f), 1e-4f),
                                   std::clamp(ReadUint(params, "sectors", 16u), 4u, 128u));
        } else if (op == "capsule") {
            streams = GenerateCapsule(std::max(ReadFloat(params, "radius", 0.35f), 1e-4f),
                                      std::max(ReadFloat(params, "height", 1.0f), 1e-4f),
                                      std::clamp(ReadUint(params, "rings", 12u), 4u, 64u),
                                      std::clamp(ReadUint(params, "sectors", 16u), 6u, 128u));
        } else if (op == "torus") {
            streams = GenerateTorus(ReadFloat(params, "majorRadius", 0.5f),
                                    ReadFloat(params, "minorRadius", 0.15f),
                                    ReadUint(params, "majorSegments", 24u),
                                    ReadUint(params, "minorSegments", 12u));
        } else if (op == "stairs") {
            streams = GenerateStairs(ReadFloat(params, "width", 1.5f),
                                     ReadFloat(params, "height", 2.0f),
                                     ReadFloat(params, "depth", 3.0f),
                                     ReadUint(params, "steps", 8u));
        } else if (op == "arch") {
            streams = GenerateArch(ReadFloat(params, "width", 2.0f),
                                   ReadFloat(params, "height", 3.0f),
                                   ReadFloat(params, "depth", 0.5f),
                                   ReadFloat(params, "thickness", 0.3f),
                                   ReadUint(params, "segments", 12u));
        } else if (op == "extrude") {
            std::vector<Vector2> polygon;
            if (!params.HasMember("polygon") || !ReadVec2List(params["polygon"], polygon) || polygon.size() < 3) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                     "extrude requires 'params.polygon' with >= 3 [x,y] points");
            }
            streams = GenerateExtrude(polygon,
                                      ReadFloat(params, "height", 1.0f),
                                      ReadBool(params, "capTop", true),
                                      ReadBool(params, "capBottom", true));
        } else if (op == "lathe") {
            std::vector<Vector2> profile;
            if (!params.HasMember("profile") || !ReadVec2List(params["profile"], profile) || profile.size() < 2) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                     "lathe requires 'params.profile' with >= 2 [radius,y] points");
            }
            streams = GenerateLathe(profile, ReadUint(params, "segments", 24u));
        } else if (op == "sweep") {
            std::vector<Vector2> profile;
            std::vector<Vector3> path;
            if (!params.HasMember("profile") || !ReadVec2List(params["profile"], profile) || profile.size() < 2) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                     "sweep requires 'params.profile' with >= 2 [x,y] points");
            }
            if (!params.HasMember("path") || !ReadVec3List(params["path"], path) || path.size() < 2) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                     "sweep requires 'params.path' with >= 2 [x,y,z] points");
            }
            std::vector<float> scales;
            if (params.HasMember("scales") && params["scales"].IsArray()) {
                for (rapidjson::SizeType i = 0; i < params["scales"].Size(); ++i) {
                    if (params["scales"][i].IsNumber()) {
                        scales.push_back(static_cast<float>(params["scales"][i].GetDouble()));
                    }
                }
            }
            streams = GenerateSweep(profile, path, scales, ReadBool(params, "closedProfile", true), ReadBool(params, "capEnds", true));
        } else if (op == "raw_mesh") {
            std::vector<Vector3>  positions;
            std::vector<uint32_t> indices;
            if (!params.HasMember("positions") || !ReadVec3List(params["positions"], positions) || positions.size() < 3) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                     "raw_mesh requires 'params.positions' with >= 3 [x,y,z] vertices");
            }
            if (!params.HasMember("indices") || !params["indices"].IsArray() || params["indices"].Size() < 3 ||
                (params["indices"].Size() % 3) != 0) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE,
                                                     "raw_mesh requires 'params.indices' triangle index array");
            }
            indices.reserve(params["indices"].Size());
            for (rapidjson::SizeType i = 0; i < params["indices"].Size(); ++i) {
                if (!params["indices"][i].IsUint()) {
                    return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "raw_mesh index must be uint");
                }
                const uint32_t idx = params["indices"][i].GetUint();
                if (idx >= positions.size()) {
                    return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "raw_mesh index out of bounds");
                }
                indices.push_back(idx);
            }
            std::vector<Vector3> normals;
            if (params.HasMember("normals")) {
                ReadVec3List(params["normals"], normals);
            }
            std::vector<Vector2> uvs;
            if (params.HasMember("uvs")) {
                ReadVec2List(params["uvs"], uvs);
            }
            streams = BuildRawMesh(std::move(positions), std::move(indices), std::move(normals), std::move(uvs),
                                   ReadBool(params, "smoothNormals", false));
        } else {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "unsupported node op: " + std::string(op));
        }

        if (streams.positions.empty() || streams.indices.empty()) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_NODE, "node '" + std::string(op) + "' produced empty geometry");
        }

        const uint64_t leafVerts = static_cast<uint64_t>(streams.positions.size());
        const uint64_t leafTris  = static_cast<uint64_t>(streams.indices.size() / 3u);
        if (const auto bSt = budget.CheckAdditional(leafVerts, leafTris); !bSt) {
            return bSt;
        }
        budget.vertices += leafVerts;
        budget.triangles += leafTris;

        // Apply spatial deformations in node-local space before world transform; symmetry/arrays apply after world transform.
        if (const auto localModSt = ApplyModifiers(node, streams, ModifierPhase::LOCAL_ONLY, budget); !localModSt) {
            return localModSt;
        }
        TransformGeometry(streams, worldXform);
        if (const auto worldModSt = ApplyModifiers(node, streams, ModifierPhase::WORLD_ONLY, budget); !worldModSt) {
            return worldModSt;
        }

        ProceduralMeshPart part;
        if (node.HasMember("id") && node["id"].IsString()) {
            part.name = node["id"].GetString();
        }
        if (node.HasMember("boneTag") && node["boneTag"].IsString()) {
            part.boneTag = node["boneTag"].GetString();
        } else if (node.HasMember("bone") && node["bone"].IsString()) {
            part.boneTag = node["bone"].GetString();
        }
        part.streams       = std::move(streams);
        part.materialIndex = matSlot;
        part.transform     = Matrix4::Identity();
        out.parts.push_back(std::move(part));
        return ProceduralRecipeStatus::Success();
    }

    void RemoveNodesRecursive(JsonValue &nodesArr, const std::unordered_set<std::string> &toRemove, rapidjson::Document::AllocatorType &alloc)
    {
        if (!nodesArr.IsArray()) {
            return;
        }
        JsonValue filtered(rapidjson::kArrayType);
        for (rapidjson::SizeType i = 0; i < nodesArr.Size(); ++i) {
            auto &n = nodesArr[i];
            if (n.IsObject() && n.HasMember("id") && n["id"].IsString() &&
                toRemove.count(std::string(n["id"].GetString(), n["id"].GetStringLength())) > 0) {
                continue;
            }
            if (n.IsObject() && n.HasMember("children") && n["children"].IsArray()) {
                RemoveNodesRecursive(n["children"], toRemove, alloc);
            }
            JsonValue copy;
            copy.CopyFrom(n, alloc);
            filtered.PushBack(copy, alloc);
        }
        nodesArr = filtered;
    }

    bool ReplaceNodeRecursive(JsonValue                          &nodesArr,
                              std::string_view                    incomingId,
                              const JsonValue                    &incoming,
                              rapidjson::Document::AllocatorType &alloc)
    {
        if (!nodesArr.IsArray()) {
            return false;
        }
        for (rapidjson::SizeType j = 0; j < nodesArr.Size(); ++j) {
            auto &existingNode = nodesArr[j];
            if (!existingNode.IsObject()) {
                continue;
            }
            if (existingNode.HasMember("id") && existingNode["id"].IsString() &&
                std::string_view(existingNode["id"].GetString(), existingNode["id"].GetStringLength()) == incomingId) {
                JsonValue copy;
                copy.CopyFrom(incoming, alloc);
                existingNode = copy;
                return true;
            }
            if (existingNode.HasMember("children") && existingNode["children"].IsArray() &&
                ReplaceNodeRecursive(existingNode["children"], incomingId, incoming, alloc)) {
                return true;
            }
        }
        return false;
    }

} // namespace

    ProceduralRecipeStatus EvaluateProceduralMeshRecipe(std::string_view recipeJson, ProceduralMeshResult &outResult)
    {
        outResult = {};
        if (recipeJson.empty()) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_JSON, "empty .skymesh recipe");
        }

        rapidjson::Document doc;
        doc.Parse(recipeJson.data(), recipeJson.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_JSON, "malformed .skymesh JSON");
        }

        if (doc.HasMember("version") && (!doc["version"].IsUint() || doc["version"].GetUint() != 1u)) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_SCHEMA, "unsupported .skymesh version (expected 1)");
        }

        outResult.optimize = ReadBool(doc, "optimize", true);
        if (doc.HasMember("pivot") && doc["pivot"].IsString()) {
            const std::string_view pText(doc["pivot"].GetString(), doc["pivot"].GetStringLength());
            if (!ParsePivot(pText, outResult.pivot)) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_SCHEMA, "invalid pivot mode: " + std::string(pText));
            }
        }

        if (doc.HasMember("materials")) {
            if (!doc["materials"].IsArray()) {
                return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_SCHEMA, "'materials' must be an array");
            }
            for (rapidjson::SizeType i = 0; i < doc["materials"].Size(); ++i) {
                const auto &mat = doc["materials"][i];
                ProceduralMaterialSlot slot;
                if (mat.IsString()) {
                    slot.name = mat.GetString();
                } else if (mat.IsObject()) {
                    if (mat.HasMember("name") && mat["name"].IsString()) {
                        slot.name = mat["name"].GetString();
                    }
                    if (mat.HasMember("assetUuid") && mat["assetUuid"].IsString()) {
                        slot.assetUuid = mat["assetUuid"].GetString();
                    }
                }
                if (slot.name.empty()) {
                    slot.name = "slot_" + std::to_string(i);
                }
                outResult.materials.push_back(std::move(slot));
            }
        }

        if (!doc.HasMember("nodes") || !doc["nodes"].IsArray() || doc["nodes"].Empty()) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_SCHEMA, ".skymesh requires non-empty 'nodes' array");
        }

        RecipeBudget budget;
        for (rapidjson::SizeType i = 0; i < doc["nodes"].Size(); ++i) {
            const auto st = EvaluateNode(doc["nodes"][i], Matrix4::Identity(), 0u, 0u, budget, outResult);
            if (!st) {
                return st;
            }
        }

        if (outResult.parts.empty()) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::EMPTY_RESULT, "recipe produced zero geometry parts");
        }

        // Ensure material slot list covers every referenced materialIndex.
        uint32_t maxSlot = 0;
        for (const auto &part : outResult.parts) {
            maxSlot = std::max(maxSlot, part.materialIndex);
        }
        while (outResult.materials.size() <= maxSlot) {
            outResult.materials.push_back({"slot_" + std::to_string(outResult.materials.size()), {}});
        }

        // Compute aggregate bounds before optional pivot alignment.
        bool    hasBounds = false;
        Vector3 lo        = VEC3_ZERO;
        Vector3 hi        = VEC3_ZERO;
        for (const auto &part : outResult.parts) {
            Vector3 pLo;
            Vector3 pHi;
            if (!ComputeGeometryBounds(part.streams, pLo, pHi)) {
                continue;
            }
            if (!hasBounds) {
                lo        = pLo;
                hi        = pHi;
                hasBounds = true;
            } else {
                lo.x = std::min(lo.x, pLo.x);
                lo.y = std::min(lo.y, pLo.y);
                lo.z = std::min(lo.z, pLo.z);
                hi.x = std::max(hi.x, pHi.x);
                hi.y = std::max(hi.y, pHi.y);
                hi.z = std::max(hi.z, pHi.z);
            }
        }

        if (hasBounds && outResult.pivot != ProceduralPivotMode::ORIGIN) {
            Vector3 shift = VEC3_ZERO;
            if (outResult.pivot == ProceduralPivotMode::BOTTOM_CENTER) {
                shift = {-(lo.x + hi.x) * 0.5f, -lo.y, -(lo.z + hi.z) * 0.5f};
            } else if (outResult.pivot == ProceduralPivotMode::CENTER) {
                shift = {-(lo.x + hi.x) * 0.5f, -(lo.y + hi.y) * 0.5f, -(lo.z + hi.z) * 0.5f};
            }
            Matrix4 shiftMat = Matrix4::Identity();
            shiftMat[3][0]   = shift.x;
            shiftMat[3][1]   = shift.y;
            shiftMat[3][2]   = shift.z;
            for (auto &part : outResult.parts) {
                TransformGeometry(part.streams, shiftMat);
            }
            lo = lo + shift;
            hi = hi + shift;
        }

        outResult.boundsMin     = lo;
        outResult.boundsMax     = hi;
        outResult.vertexCount   = 0;
        outResult.triangleCount = 0;
        for (const auto &part : outResult.parts) {
            outResult.vertexCount += static_cast<uint32_t>(part.streams.positions.size());
            outResult.triangleCount += static_cast<uint32_t>(part.streams.indices.size() / 3u);
        }

        return ProceduralRecipeStatus::Success();
    }

    ProceduralRecipeStatus PatchProceduralMeshRecipeJson(std::string_view existingJson,
                                                         std::string_view patchJson,
                                                         std::string     &outUpdatedJson)
    {
        outUpdatedJson.clear();
        rapidjson::Document doc;
        doc.Parse(existingJson.data(), existingJson.size());
        if (doc.HasParseError() || !doc.IsObject()) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_JSON, "malformed existing .skymesh JSON");
        }

        rapidjson::Document patch;
        patch.Parse(patchJson.data(), patchJson.size());
        if (patch.HasParseError() || !patch.IsObject()) {
            return ProceduralRecipeStatus::Error(ProceduralRecipeError::INVALID_JSON, "malformed patch JSON");
        }

        auto &alloc = doc.GetAllocator();
        if (patch.HasMember("pivot") && patch["pivot"].IsString()) {
            JsonValue v;
            v.CopyFrom(patch["pivot"], alloc);
            if (doc.HasMember("pivot")) {
                doc["pivot"] = v;
            } else {
                doc.AddMember("pivot", v, alloc);
            }
        }
        if (patch.HasMember("optimize") && patch["optimize"].IsBool()) {
            if (doc.HasMember("optimize")) {
                doc["optimize"].SetBool(patch["optimize"].GetBool());
            } else {
                doc.AddMember("optimize", patch["optimize"].GetBool(), alloc);
            }
        }
        if (patch.HasMember("materials") && patch["materials"].IsArray()) {
            JsonValue v;
            v.CopyFrom(patch["materials"], alloc);
            if (doc.HasMember("materials")) {
                doc["materials"] = v;
            } else {
                doc.AddMember("materials", v, alloc);
            }
        }

        if (!doc.HasMember("nodes") || !doc["nodes"].IsArray()) {
            JsonValue arr(rapidjson::kArrayType);
            doc.AddMember("nodes", arr, alloc);
        }

        // Remove nodes matching removeNodeIds (recursing into group children).
        if (patch.HasMember("removeNodeIds") && patch["removeNodeIds"].IsArray()) {
            std::unordered_set<std::string> toRemove;
            for (rapidjson::SizeType i = 0; i < patch["removeNodeIds"].Size(); ++i) {
                if (patch["removeNodeIds"][i].IsString()) {
                    toRemove.emplace(patch["removeNodeIds"][i].GetString(), patch["removeNodeIds"][i].GetStringLength());
                }
            }
            if (!toRemove.empty()) {
                RemoveNodesRecursive(doc["nodes"], toRemove, alloc);
            }
        }

        // Upsert nodes matched by string 'id' recursively (or append to top-level nodes if id is new / omitted).
        if (patch.HasMember("upsertNodes") && patch["upsertNodes"].IsArray()) {
            for (rapidjson::SizeType i = 0; i < patch["upsertNodes"].Size(); ++i) {
                const auto &incoming = patch["upsertNodes"][i];
                if (!incoming.IsObject()) {
                    continue;
                }
                std::string incomingId;
                if (incoming.HasMember("id") && incoming["id"].IsString()) {
                    incomingId.assign(incoming["id"].GetString(), incoming["id"].GetStringLength());
                }

                bool replaced = false;
                if (!incomingId.empty()) {
                    replaced = ReplaceNodeRecursive(doc["nodes"], incomingId, incoming, alloc);
                }
                if (!replaced) {
                    JsonValue copy;
                    copy.CopyFrom(incoming, alloc);
                    doc["nodes"].PushBack(copy, alloc);
                }
            }
        }

        rapidjson::StringBuffer                    buf;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
        doc.Accept(writer);
        outUpdatedJson.assign(buf.GetString(), buf.GetSize());
        return ProceduralRecipeStatus::Success();
    }

} // namespace sky::aurora::cook
