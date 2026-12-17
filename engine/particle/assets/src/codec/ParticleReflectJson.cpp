#include <particle/assets/ParticleReflectJson.h>

#include <core/math/Color.h>
#include <core/math/Vector2.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <core/name/Name.h>
#include <core/util/Uuid.h>
#include <framework/serialization/ArrayVisitor.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationUtil.h>
#include <particle/assets/ParticleReflection.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace sky::particle {
    namespace {
        constexpr uint32_t kMaxDepth = 24u;

        using JsonVal   = rapidjson::Value;
        using JsonAlloc = rapidjson::Document::AllocatorType;

        bool Fail(std::string &error, std::string msg)
        {
            error = std::move(msg);
            return false;
        }

        bool SameType(const TypeInfoRT *a, const TypeInfoRT *b) noexcept
        {
            return sky::detail::SameTypeInfo(a, b);
        }

        bool TryExtractBound(const serialize::PropertyMap &props, CommonPropertyKey key, double &out)
        {
            const auto it = props.find(static_cast<uint32_t>(key));
            if (it == props.end() || !it->second)
                return false;
            const auto &any = it->second;
            if (const auto *v = any.GetAsConst<double>()) return out = *v, true;
            if (const auto *v = any.GetAsConst<float>()) return out = static_cast<double>(*v), true;
            if (const auto *v = any.GetAsConst<int64_t>()) return out = static_cast<double>(*v), true;
            if (const auto *v = any.GetAsConst<int32_t>()) return out = static_cast<double>(*v), true;
            if (const auto *v = any.GetAsConst<uint64_t>()) return out = static_cast<double>(*v), true;
            if (const auto *v = any.GetAsConst<uint32_t>()) return out = static_cast<double>(*v), true;
            return false;
        }

        bool CheckNumericBounds(double value, const serialize::PropertyMap *props, std::string_view fieldName, std::string &error)
        {
            if (!std::isfinite(value))
                return Fail(error, "Non-finite number for field: " + std::string(fieldName));
            if (!props)
                return true;
            double bound = 0.0;
            if (TryExtractBound(*props, CommonPropertyKey::RANGE_MIN, bound) && value < bound)
                return Fail(error, "Field '" + std::string(fieldName) + "' is below minimum");
            if (TryExtractBound(*props, CommonPropertyKey::RANGE_MAX, bound) && value > bound)
                return Fail(error, "Field '" + std::string(fieldName) + "' exceeds maximum");
            return true;
        }

        const char *NonNullData(std::string_view sv) noexcept
        {
            return sv.empty() ? "" : sv.data();
        }

        void AddStr(JsonVal &obj, std::string_view key, std::string_view val, JsonAlloc &alloc)
        {
            JsonVal k(NonNullData(key), static_cast<rapidjson::SizeType>(key.size()), alloc);
            JsonVal v(NonNullData(val), static_cast<rapidjson::SizeType>(val.size()), alloc);
            obj.AddMember(k, v, alloc);
        }

        template <uint32_t N>
        JsonVal PackFloatArray(const float *v, JsonAlloc &alloc)
        {
            JsonVal arr(rapidjson::kArrayType);
            for (uint32_t i = 0; i < N; ++i)
                arr.PushBack(static_cast<double>(v[i]), alloc);
            return arr;
        }

        template <uint32_t N>
        bool ParseFloatArray(const JsonVal &val, float *out, std::string &error)
        {
            if (!val.IsArray() || val.Size() != N)
                return Fail(error, "Expected numeric array of size " + std::to_string(N));
            for (uint32_t i = 0; i < N; ++i) {
                if (!val[i].IsNumber() || !std::isfinite(val[i].GetDouble()))
                    return Fail(error, "Expected finite numbers in vector/color array");
                out[i] = static_cast<float>(val[i].GetDouble());
            }
            return true;
        }

        bool WriteValue(const void *ptr, const TypeInfoRT *info, JsonVal &out, JsonAlloc &alloc, uint32_t depth, std::string &error);
        bool ReadValue(void *ptr, const TypeInfoRT *info, const JsonVal &in, bool patchMode, const serialize::PropertyMap *memberProps,
                       std::string_view fieldName, uint32_t depth, std::string &error);

        // ---- Compact yet lossless encoding for FloatParam / Vec3Param / ColorParam ----

        bool WriteFloatParam(const FloatParam &p, JsonVal &out, JsonAlloc &alloc)
        {
            switch (p.mode) {
            case ParticleParamMode::CONSTANT:
                out.SetDouble(static_cast<double>(p.constant));
                return true;
            case ParticleParamMode::RANGE:
                out.SetObject();
                out.AddMember("min", static_cast<double>(p.min), alloc);
                out.AddMember("max", static_cast<double>(p.max), alloc);
                return true;
            case ParticleParamMode::CURVE: {
                out.SetObject();
                JsonVal arr(rapidjson::kArrayType);
                for (const auto &k : p.curve.keys) {
                    JsonVal pair(rapidjson::kArrayType);
                    pair.PushBack(static_cast<double>(k.time), alloc);
                    pair.PushBack(static_cast<double>(k.value), alloc);
                    arr.PushBack(pair, alloc);
                }
                out.AddMember("curve", arr, alloc);
                return true;
            }
            case ParticleParamMode::USER_PARAM:
                out.SetObject();
                AddStr(out, "param", p.userParam.GetStr(), alloc);
                if (p.scale != 1.f)
                    out.AddMember("scale", static_cast<double>(p.scale), alloc);
                if (p.bias != 0.f)
                    out.AddMember("bias", static_cast<double>(p.bias), alloc);
                return true;
            default: return false;
            }
        }

        bool ReadFloatCurveCompact(const JsonVal &arr, FloatCurve &out, std::string &error)
        {
            if (!arr.IsArray() || arr.Size() > MAX_PARTICLE_KEYS)
                return Fail(error, "FloatCurve expects bounded array");
            out.keys.clear();
            for (const auto &el : arr.GetArray()) {
                FloatCurveKey key;
                if (el.IsArray() && el.Size() == 2u && el[0].IsNumber() && el[1].IsNumber()) {
                    key.time  = static_cast<float>(el[0].GetDouble());
                    key.value = static_cast<float>(el[1].GetDouble());
                } else if (el.IsObject() && el.HasMember("time") && el.HasMember("value") && el["time"].IsNumber() && el["value"].IsNumber()) {
                    key.time  = static_cast<float>(el["time"].GetDouble());
                    key.value = static_cast<float>(el["value"].GetDouble());
                } else {
                    return Fail(error, "FloatCurve key must be [time, value] or {time, value}");
                }
                out.keys.push_back(key);
            }
            return ValidateFloatCurve(out, error);
        }

        bool ReadVec3CurveCompact(const JsonVal &arr, Vec3Curve &out, std::string &error)
        {
            if (!arr.IsArray() || arr.Size() > MAX_PARTICLE_KEYS)
                return Fail(error, "Vec3Curve expects bounded array");
            out.keys.clear();
            for (const auto &el : arr.GetArray()) {
                Vec3CurveKey key;
                if (el.IsArray() && el.Size() == 2u && el[0].IsNumber() && ParseFloatArray<3>(el[1], key.value.v, error)) {
                    key.time = static_cast<float>(el[0].GetDouble());
                } else if (el.IsObject() && el.HasMember("time") && el.HasMember("value") && el["time"].IsNumber() &&
                           ParseFloatArray<3>(el["value"], key.value.v, error)) {
                    key.time = static_cast<float>(el["time"].GetDouble());
                } else {
                    return Fail(error, "Vec3Curve key must be [time, [x,y,z]] or {time, value}");
                }
                out.keys.push_back(key);
            }
            return ValidateVec3Curve(out, error);
        }

        bool ReadColorGradientCompact(const JsonVal &arr, ColorGradient &out, std::string &error)
        {
            if (!arr.IsArray() || arr.Size() > MAX_PARTICLE_KEYS)
                return Fail(error, "ColorGradient expects bounded array");
            out.keys.clear();
            for (const auto &el : arr.GetArray()) {
                ColorGradientKey key;
                if (el.IsArray() && el.Size() == 2u && el[0].IsNumber() && ParseFloatArray<4>(el[1], key.color.v, error)) {
                    key.time = static_cast<float>(el[0].GetDouble());
                } else if (el.IsObject() && el.HasMember("time") && el.HasMember("color") && el["time"].IsNumber() &&
                           ParseFloatArray<4>(el["color"], key.color.v, error)) {
                    key.time = static_cast<float>(el["time"].GetDouble());
                } else {
                    return Fail(error, "ColorGradient key must be [time, [r,g,b,a]] or {time, color}");
                }
                out.keys.push_back(key);
            }
            return ValidateColorGradient(out, error);
        }

        bool ReadFloatParam(FloatParam &out, const JsonVal &in, std::string &error)
        {
            out = {};
            if (in.IsNumber()) {
                const double v = in.GetDouble();
                if (!std::isfinite(v))
                    return Fail(error, "FloatParam number must be finite");
                out.mode     = ParticleParamMode::CONSTANT;
                out.constant = static_cast<float>(v);
                return true;
            }
            if (!in.IsObject())
                return Fail(error, "FloatParam must be a number or object");
            if (in.HasMember("mode")) {
                // Full reflected form fallback.
                const auto *node = GetTypeNode(TypeInfo<FloatParam>::RegisteredId());
                if (!node)
                    return Fail(error, "FloatParam reflection unavailable");
                for (auto it = in.MemberBegin(); it != in.MemberEnd(); ++it) {
                    const std::string_view k(it->name.GetString(), it->name.GetStringLength());
                    const auto             m = node->members.find(k);
                    if (m == node->members.end() || !m->second.addressFn)
                        return Fail(error, "Unknown FloatParam member: " + std::string(k));
                    if (!ReadValue(m->second.addressFn(&out), m->second.info, it->value, false, &m->second.properties, k, 1u, error))
                        return false;
                }
                return ValidateFloatParam(out, error);
            }
            if (in.HasMember("min") && in.HasMember("max") && in["min"].IsNumber() && in["max"].IsNumber()) {
                out.mode = ParticleParamMode::RANGE;
                out.min  = static_cast<float>(in["min"].GetDouble());
                out.max  = static_cast<float>(in["max"].GetDouble());
                return ValidateFloatParam(out, error);
            }
            if (in.HasMember("curve")) {
                out.mode = ParticleParamMode::CURVE;
                if (!ReadFloatCurveCompact(in["curve"], out.curve, error))
                    return false;
                return ValidateFloatParam(out, error);
            }
            if (in.HasMember("param") && in["param"].IsString()) {
                out.mode      = ParticleParamMode::USER_PARAM;
                out.userParam = Name(in["param"].GetString());
                if (in.HasMember("scale")) {
                    if (!in["scale"].IsNumber())
                        return Fail(error, "FloatParam.scale must be a number");
                    out.scale = static_cast<float>(in["scale"].GetDouble());
                }
                if (in.HasMember("bias")) {
                    if (!in["bias"].IsNumber())
                        return Fail(error, "FloatParam.bias must be a number");
                    out.bias = static_cast<float>(in["bias"].GetDouble());
                }
                return ValidateFloatParam(out, error);
            }
            return Fail(error, "Unrecognized FloatParam format");
        }

        bool WriteVec3Param(const Vec3Param &p, JsonVal &out, JsonAlloc &alloc)
        {
            switch (p.mode) {
            case ParticleParamMode::CONSTANT:
                out = PackFloatArray<3>(p.constant.v, alloc);
                return true;
            case ParticleParamMode::RANGE:
                out.SetObject();
                out.AddMember("min", PackFloatArray<3>(p.min.v, alloc), alloc);
                out.AddMember("max", PackFloatArray<3>(p.max.v, alloc), alloc);
                return true;
            case ParticleParamMode::USER_PARAM:
                out.SetObject();
                AddStr(out, "param", p.userParam.GetStr(), alloc);
                if (p.scale != 1.f)
                    out.AddMember("scale", static_cast<double>(p.scale), alloc);
                if (p.bias.x != 0.f || p.bias.y != 0.f || p.bias.z != 0.f)
                    out.AddMember("bias", PackFloatArray<3>(p.bias.v, alloc), alloc);
                return true;
            default: {
                out.SetObject();
                JsonVal arr(rapidjson::kArrayType);
                for (const auto &k : p.curve.keys) {
                    JsonVal pair(rapidjson::kArrayType);
                    pair.PushBack(static_cast<double>(k.time), alloc);
                    pair.PushBack(PackFloatArray<3>(k.value.v, alloc), alloc);
                    arr.PushBack(pair, alloc);
                }
                out.AddMember("curve", arr, alloc);
                return true;
            }
            }
        }

        bool ReadVec3Param(Vec3Param &out, const JsonVal &in, std::string &error)
        {
            out = {};
            if (in.IsArray()) {
                out.mode = ParticleParamMode::CONSTANT;
                return ParseFloatArray<3>(in, out.constant.v, error) && ValidateVec3Param(out, error);
            }
            if (!in.IsObject())
                return Fail(error, "Vec3Param must be a [x,y,z] array or object");
            if (in.HasMember("mode")) {
                const auto *node = GetTypeNode(TypeInfo<Vec3Param>::RegisteredId());
                if (!node)
                    return Fail(error, "Vec3Param reflection unavailable");
                for (auto it = in.MemberBegin(); it != in.MemberEnd(); ++it) {
                    const std::string_view k(it->name.GetString(), it->name.GetStringLength());
                    const auto             m = node->members.find(k);
                    if (m == node->members.end() || !m->second.addressFn)
                        return Fail(error, "Unknown Vec3Param member: " + std::string(k));
                    if (!ReadValue(m->second.addressFn(&out), m->second.info, it->value, false, &m->second.properties, k, 1u, error))
                        return false;
                }
                return ValidateVec3Param(out, error);
            }
            if (in.HasMember("min") && in.HasMember("max")) {
                out.mode = ParticleParamMode::RANGE;
                return ParseFloatArray<3>(in["min"], out.min.v, error) && ParseFloatArray<3>(in["max"], out.max.v, error) &&
                       ValidateVec3Param(out, error);
            }
            if (in.HasMember("curve")) {
                out.mode = ParticleParamMode::CURVE;
                return ReadVec3CurveCompact(in["curve"], out.curve, error) && ValidateVec3Param(out, error);
            }
            if (in.HasMember("param") && in["param"].IsString()) {
                out.mode      = ParticleParamMode::USER_PARAM;
                out.userParam = Name(in["param"].GetString());
                if (in.HasMember("scale")) {
                    if (!in["scale"].IsNumber())
                        return Fail(error, "Vec3Param.scale must be a number");
                    out.scale = static_cast<float>(in["scale"].GetDouble());
                }
                if (in.HasMember("bias") && !ParseFloatArray<3>(in["bias"], out.bias.v, error))
                    return false;
                return ValidateVec3Param(out, error);
            }
            return Fail(error, "Unrecognized Vec3Param format");
        }

        bool WriteColorParam(const ColorParam &p, JsonVal &out, JsonAlloc &alloc)
        {
            switch (p.mode) {
            case ParticleColorParamMode::CONSTANT:
                out = PackFloatArray<4>(p.constant.v, alloc);
                return true;
            case ParticleColorParamMode::RANDOM_BETWEEN:
                out.SetObject();
                out.AddMember("min", PackFloatArray<4>(p.min.v, alloc), alloc);
                out.AddMember("max", PackFloatArray<4>(p.max.v, alloc), alloc);
                return true;
            case ParticleColorParamMode::GRADIENT: {
                out.SetObject();
                JsonVal arr(rapidjson::kArrayType);
                for (const auto &k : p.gradient.keys) {
                    JsonVal pair(rapidjson::kArrayType);
                    pair.PushBack(static_cast<double>(k.time), alloc);
                    pair.PushBack(PackFloatArray<4>(k.color.v, alloc), alloc);
                    arr.PushBack(pair, alloc);
                }
                out.AddMember("gradient", arr, alloc);
                return true;
            }
            case ParticleColorParamMode::USER_PARAM:
                out.SetObject();
                AddStr(out, "param", p.userParam.GetStr(), alloc);
                return true;
            default: return false;
            }
        }

        bool ReadColorParam(ColorParam &out, const JsonVal &in, std::string &error)
        {
            out = {};
            if (in.IsArray()) {
                out.mode = ParticleColorParamMode::CONSTANT;
                return ParseFloatArray<4>(in, out.constant.v, error) && ValidateColorParam(out, error);
            }
            if (!in.IsObject())
                return Fail(error, "ColorParam must be an [r,g,b,a] array or object");
            if (in.HasMember("mode")) {
                const auto *node = GetTypeNode(TypeInfo<ColorParam>::RegisteredId());
                if (!node)
                    return Fail(error, "ColorParam reflection unavailable");
                for (auto it = in.MemberBegin(); it != in.MemberEnd(); ++it) {
                    const std::string_view k(it->name.GetString(), it->name.GetStringLength());
                    const auto             m = node->members.find(k);
                    if (m == node->members.end() || !m->second.addressFn)
                        return Fail(error, "Unknown ColorParam member: " + std::string(k));
                    if (!ReadValue(m->second.addressFn(&out), m->second.info, it->value, false, &m->second.properties, k, 1u, error))
                        return false;
                }
                return ValidateColorParam(out, error);
            }
            if (in.HasMember("min") && in.HasMember("max")) {
                out.mode = ParticleColorParamMode::RANDOM_BETWEEN;
                return ParseFloatArray<4>(in["min"], out.min.v, error) && ParseFloatArray<4>(in["max"], out.max.v, error) &&
                       ValidateColorParam(out, error);
            }
            if (in.HasMember("gradient")) {
                out.mode = ParticleColorParamMode::GRADIENT;
                return ReadColorGradientCompact(in["gradient"], out.gradient, error) && ValidateColorParam(out, error);
            }
            if (in.HasMember("param") && in["param"].IsString()) {
                out.mode      = ParticleColorParamMode::USER_PARAM;
                out.userParam = Name(in["param"].GetString());
                return ValidateColorParam(out, error);
            }
            return Fail(error, "Unrecognized ColorParam format");
        }

        // ---- Generic Reflection-Driven Writer ----

        bool WriteValue(const void *ptr, const TypeInfoRT *info, JsonVal &out, JsonAlloc &alloc, uint32_t depth, std::string &error)
        {
            if (!ptr || !info || !info->staticInfo || depth > kMaxDepth)
                return Fail(error, "Invalid reflection type or excessive nesting depth");

            // Special compact value types.
            if (SameType(info, TypeInfo<std::string>::RtInfo())) {
                const auto &s = *static_cast<const std::string *>(ptr);
                out.SetString(NonNullData(s), static_cast<rapidjson::SizeType>(s.size()), alloc);
                return true;
            }
            if (SameType(info, TypeInfo<Name>::RtInfo())) {
                const auto s = static_cast<const Name *>(ptr)->GetStr();
                out.SetString(NonNullData(s), static_cast<rapidjson::SizeType>(s.size()), alloc);
                return true;
            }
            if (SameType(info, TypeInfo<Uuid>::RtInfo())) {
                const auto &id = *static_cast<const Uuid *>(ptr);
                if (!id) {
                    out.SetString("", 0, alloc);
                } else {
                    const std::string s = id.ToString();
                    out.SetString(NonNullData(s), static_cast<rapidjson::SizeType>(s.size()), alloc);
                }
                return true;
            }
            if (SameType(info, TypeInfo<Vector2>::RtInfo())) {
                out = PackFloatArray<2>(static_cast<const Vector2 *>(ptr)->v, alloc);
                return true;
            }
            if (SameType(info, TypeInfo<Vector3>::RtInfo())) {
                out = PackFloatArray<3>(static_cast<const Vector3 *>(ptr)->v, alloc);
                return true;
            }
            if (SameType(info, TypeInfo<Vector4>::RtInfo())) {
                out = PackFloatArray<4>(static_cast<const Vector4 *>(ptr)->v, alloc);
                return true;
            }
            if (SameType(info, TypeInfo<Color>::RtInfo())) {
                out = PackFloatArray<4>(static_cast<const Color *>(ptr)->v, alloc);
                return true;
            }
            if (SameType(info, TypeInfo<FloatParam>::RtInfo()))
                return WriteFloatParam(*static_cast<const FloatParam *>(ptr), out, alloc);
            if (SameType(info, TypeInfo<Vec3Param>::RtInfo()))
                return WriteVec3Param(*static_cast<const Vec3Param *>(ptr), out, alloc);
            if (SameType(info, TypeInfo<ColorParam>::RtInfo()))
                return WriteColorParam(*static_cast<const ColorParam *>(ptr), out, alloc);
            if (SameType(info, TypeInfo<FloatCurve>::RtInfo())) {
                const auto &c = *static_cast<const FloatCurve *>(ptr);
                out.SetArray();
                for (const auto &k : c.keys) {
                    JsonVal pair(rapidjson::kArrayType);
                    pair.PushBack(static_cast<double>(k.time), alloc);
                    pair.PushBack(static_cast<double>(k.value), alloc);
                    out.PushBack(pair, alloc);
                }
                return true;
            }
            if (SameType(info, TypeInfo<Vec3Curve>::RtInfo())) {
                const auto &c = *static_cast<const Vec3Curve *>(ptr);
                out.SetArray();
                for (const auto &k : c.keys) {
                    JsonVal pair(rapidjson::kArrayType);
                    pair.PushBack(static_cast<double>(k.time), alloc);
                    pair.PushBack(PackFloatArray<3>(k.value.v, alloc), alloc);
                    out.PushBack(pair, alloc);
                }
                return true;
            }
            if (SameType(info, TypeInfo<ColorGradient>::RtInfo())) {
                const auto &g = *static_cast<const ColorGradient *>(ptr);
                out.SetArray();
                for (const auto &k : g.keys) {
                    JsonVal pair(rapidjson::kArrayType);
                    pair.PushBack(static_cast<double>(k.time), alloc);
                    pair.PushBack(PackFloatArray<4>(k.color.v, alloc), alloc);
                    out.PushBack(pair, alloc);
                }
                return true;
            }
            if (SameType(info, TypeInfo<ParticleStageOpNode>::RtInfo())) {
                const auto &opNode = *static_cast<const ParticleStageOpNode *>(ptr);
                const auto *entry  = ParticleOpCatalog::Get()->FindOpByCode(GetOpCode(opNode.payload));
                const auto *tNode  = entry ? GetTypeNode(entry->typeId) : nullptr;
                if (!entry || !tNode || !tNode->info)
                    return Fail(error, "Unregistered ParticleStageOpNode payload type");
                out.SetObject();
                AddStr(out, "name", opNode.name.GetStr(), alloc);
                out.AddMember("enabled", opNode.enabled, alloc);
                AddStr(out, "type", tNode->info->name, alloc);
                JsonVal paramsVal;
                if (!WriteValue(entry->extractConst(opNode.payload), tNode->info, paramsVal, alloc, depth + 1u, error))
                    return false;
                out.AddMember("params", paramsVal, alloc);
                return true;
            }
            if (SameType(info, TypeInfo<ParticleRendererNode>::RtInfo())) {
                const auto &rNode = *static_cast<const ParticleRendererNode *>(ptr);
                const auto *entry = ParticleOpCatalog::Get()->FindRendererByType(GetRendererType(rNode.payload));
                const auto *tNode = entry ? GetTypeNode(entry->typeId) : nullptr;
                if (!entry || !tNode || !tNode->info)
                    return Fail(error, "Unregistered ParticleRendererNode payload type");
                out.SetObject();
                AddStr(out, "name", rNode.name.GetStr(), alloc);
                out.AddMember("enabled", rNode.enabled, alloc);
                AddStr(out, "type", tNode->info->name, alloc);
                JsonVal paramsVal;
                if (!WriteValue(entry->extractConst(rNode.payload), tNode->info, paramsVal, alloc, depth + 1u, error))
                    return false;
                out.AddMember("params", paramsVal, alloc);
                return true;
            }

            // Primitives & Enums.
            const auto *si = info->staticInfo;
            if (si->isEnum) {
                uint64_t raw = 0u;
                if (si->size == 1u)
                    raw = *static_cast<const uint8_t *>(ptr);
                else if (si->size == 2u)
                    raw = *static_cast<const uint16_t *>(ptr);
                else if (si->size == 4u)
                    raw = *static_cast<const uint32_t *>(ptr);
                else if (si->size == 8u)
                    raw = *static_cast<const uint64_t *>(ptr);
                const auto label = ReflectedEnumToString(info, raw);
                if (label.empty())
                    return Fail(error, "Invalid enum value in " + std::string(info->name));
                out.SetString(NonNullData(label), static_cast<rapidjson::SizeType>(label.size()), alloc);
                return true;
            }
            switch (si->primitiveKind) {
            case PrimitiveKind::BOOL: out.SetBool(*static_cast<const bool *>(ptr)); return true;
            case PrimitiveKind::INT8: out.SetInt(*static_cast<const int8_t *>(ptr)); return true;
            case PrimitiveKind::UINT8: out.SetUint(*static_cast<const uint8_t *>(ptr)); return true;
            case PrimitiveKind::INT16: out.SetInt(*static_cast<const int16_t *>(ptr)); return true;
            case PrimitiveKind::UINT16: out.SetUint(*static_cast<const uint16_t *>(ptr)); return true;
            case PrimitiveKind::INT32: out.SetInt(*static_cast<const int32_t *>(ptr)); return true;
            case PrimitiveKind::UINT32: out.SetUint(*static_cast<const uint32_t *>(ptr)); return true;
            case PrimitiveKind::INT64: out.SetInt64(*static_cast<const int64_t *>(ptr)); return true;
            case PrimitiveKind::UINT64: out.SetUint64(*static_cast<const uint64_t *>(ptr)); return true;
            case PrimitiveKind::FLOAT: out.SetDouble(static_cast<double>(*static_cast<const float *>(ptr))); return true;
            case PrimitiveKind::DOUBLE: out.SetDouble(*static_cast<const double *>(ptr)); return true;
            default: break;
            }

            // Containers.
            if (const auto *ci = info->containerInfo; ci && ci->sequenceView) {
                const auto *elemInfo = ci->valueTypeInfo ? ci->valueTypeInfo : (GetTypeNode(ci->GetValueTypeId()) ? GetTypeNode(ci->GetValueTypeId())->info : nullptr);
                if (!elemInfo)
                    return Fail(error, "Sequence element type not reflected");
                out.SetArray();
                struct SeqCtx {
                    const TypeInfoRT *elemInfo;
                    JsonVal          *arr;
                    JsonAlloc        *alloc;
                    uint32_t          depth;
                    std::string      *error;
                    bool              ok = true;
                } ctx{elemInfo, &out, &alloc, depth + 1u, &error, true};
                ci->sequenceView->ForEachConst(
                    ptr,
                    [](const void *elem, void *user) {
                        auto *c = static_cast<SeqCtx *>(user);
                        if (!c->ok)
                            return;
                        JsonVal elemVal;
                        if (!WriteValue(elem, c->elemInfo, elemVal, *c->alloc, c->depth, *c->error)) {
                            c->ok = false;
                            return;
                        }
                        c->arr->PushBack(elemVal, *c->alloc);
                    },
                    &ctx);
                return ctx.ok;
            }

            // Reflected struct -> flat JSON object driven exclusively by TypeNode::members.
            const auto *node = GetTypeNode(info);
            if (!node)
                return Fail(error, "Type is not reflected: " + std::string(info->name));
            out.SetObject();
            for (const auto &[mName, member] : node->members) {
                if (member.isStatic || !member.info)
                    continue;
                const void *mPtr = nullptr;
                Any         owned;
                if (member.addressFn) {
                    mPtr = member.addressFn(const_cast<void *>(ptr));
                } else if (member.getterConstFn) {
                    owned = member.getterConstFn(ptr);
                    mPtr  = owned.Data();
                }
                if (!mPtr)
                    continue;
                JsonVal mVal;
                if (!WriteValue(mPtr, member.info, mVal, alloc, depth + 1u, error))
                    return false;
                JsonVal k(NonNullData(mName), static_cast<rapidjson::SizeType>(mName.size()), alloc);
                out.AddMember(k, mVal, alloc);
            }
            return true;
        }

        // ---- Generic Reflection-Driven Reader / Patcher ----

        bool ReadValue(void *ptr, const TypeInfoRT *info, const JsonVal &in, bool patchMode, const serialize::PropertyMap *memberProps,
                       std::string_view fieldName, uint32_t depth, std::string &error)
        {
            if (!ptr || !info || !info->staticInfo || depth > kMaxDepth)
                return Fail(error, "Invalid reflection destination or excessive JSON depth");

            if (SameType(info, TypeInfo<std::string>::RtInfo())) {
                if (!in.IsString())
                    return Fail(error, "Expected string for field: " + std::string(fieldName));
                static_cast<std::string *>(ptr)->assign(in.GetString(), in.GetStringLength());
                return true;
            }
            if (SameType(info, TypeInfo<Name>::RtInfo())) {
                if (!in.IsString() || in.GetStringLength() > 256u)
                    return Fail(error, "Expected bounded string Name for field: " + std::string(fieldName));
                *static_cast<Name *>(ptr) = Name(std::string(in.GetString(), in.GetStringLength()).c_str());
                return true;
            }
            if (SameType(info, TypeInfo<Uuid>::RtInfo())) {
                if (!in.IsString())
                    return Fail(error, "Expected UUID string for field: " + std::string(fieldName));
                if (in.GetStringLength() == 0u) {
                    *static_cast<Uuid *>(ptr) = Uuid{};
                    return true;
                }
                const Uuid parsed = Uuid::CreateFromString(std::string(in.GetString(), in.GetStringLength()));
                if (!parsed)
                    return Fail(error, "Invalid UUID string for field: " + std::string(fieldName));
                *static_cast<Uuid *>(ptr) = parsed;
                return true;
            }
            if (SameType(info, TypeInfo<Vector2>::RtInfo()))
                return ParseFloatArray<2>(in, static_cast<Vector2 *>(ptr)->v, error);
            if (SameType(info, TypeInfo<Vector3>::RtInfo()))
                return ParseFloatArray<3>(in, static_cast<Vector3 *>(ptr)->v, error);
            if (SameType(info, TypeInfo<Vector4>::RtInfo()))
                return ParseFloatArray<4>(in, static_cast<Vector4 *>(ptr)->v, error);
            if (SameType(info, TypeInfo<Color>::RtInfo()))
                return ParseFloatArray<4>(in, static_cast<Color *>(ptr)->v, error);
            if (SameType(info, TypeInfo<FloatParam>::RtInfo()))
                return ReadFloatParam(*static_cast<FloatParam *>(ptr), in, error);
            if (SameType(info, TypeInfo<Vec3Param>::RtInfo()))
                return ReadVec3Param(*static_cast<Vec3Param *>(ptr), in, error);
            if (SameType(info, TypeInfo<ColorParam>::RtInfo()))
                return ReadColorParam(*static_cast<ColorParam *>(ptr), in, error);
            if (SameType(info, TypeInfo<FloatCurve>::RtInfo())) {
                if (in.IsArray())
                    return ReadFloatCurveCompact(in, *static_cast<FloatCurve *>(ptr), error);
                if (in.IsObject() && in.HasMember("keys"))
                    return ReadFloatCurveCompact(in["keys"], *static_cast<FloatCurve *>(ptr), error);
                return Fail(error, "FloatCurve expects array of [time, value] keys");
            }
            if (SameType(info, TypeInfo<Vec3Curve>::RtInfo())) {
                if (in.IsArray())
                    return ReadVec3CurveCompact(in, *static_cast<Vec3Curve *>(ptr), error);
                if (in.IsObject() && in.HasMember("keys"))
                    return ReadVec3CurveCompact(in["keys"], *static_cast<Vec3Curve *>(ptr), error);
                return Fail(error, "Vec3Curve expects array of [time, [x,y,z]] keys");
            }
            if (SameType(info, TypeInfo<ColorGradient>::RtInfo())) {
                if (in.IsArray())
                    return ReadColorGradientCompact(in, *static_cast<ColorGradient *>(ptr), error);
                if (in.IsObject() && in.HasMember("keys"))
                    return ReadColorGradientCompact(in["keys"], *static_cast<ColorGradient *>(ptr), error);
                return Fail(error, "ColorGradient expects array of [time, [r,g,b,a]] keys");
            }
            if (SameType(info, TypeInfo<ParticleStageOpNode>::RtInfo())) {
                if (!in.IsObject())
                    return Fail(error, "ParticleStageOpNode must be a JSON object");
                auto &opNode = *static_cast<ParticleStageOpNode *>(ptr);
                if (!patchMode) {
                    if (!in.HasMember("type") || !in["type"].IsString())
                        return Fail(error, "ParticleStageOpNode requires string 'type'");
                    const std::string_view typeName(in["type"].GetString(), in["type"].GetStringLength());
                    const auto            *entry = ParticleOpCatalog::Get()->FindOpByTypeName(typeName);
                    if (!entry)
                        return Fail(error, "Unknown Particle stage op type: " + std::string(typeName));
                    opNode.payload = entry->makeDefault();
                    opNode.enabled = true;
                }
                for (auto it = in.MemberBegin(); it != in.MemberEnd(); ++it) {
                    const std::string_view k(it->name.GetString(), it->name.GetStringLength());
                    if (k == "type") {
                        if (patchMode) {
                            if (!it->value.IsString())
                                return Fail(error, "ParticleStageOpNode 'type' must be a string");
                            const auto *curEntry = ParticleOpCatalog::Get()->FindOpByCode(GetOpCode(opNode.payload));
                            const auto *curNode  = curEntry ? GetTypeNode(curEntry->typeId) : nullptr;
                            if (!curNode || !curNode->info || curNode->info->name != std::string_view(it->value.GetString(), it->value.GetStringLength()))
                                return Fail(error, "Cannot change op 'type' in patch mode");
                        }
                        continue;
                    }
                    if (k == "name") {
                        if (!ReadValue(&opNode.name, TypeInfo<Name>::RtInfo(), it->value, false, nullptr, k, depth + 1u, error))
                            return false;
                    } else if (k == "enabled") {
                        if (!it->value.IsBool())
                            return Fail(error, "ParticleStageOpNode 'enabled' must be boolean");
                        opNode.enabled = it->value.GetBool();
                    } else if (k == "params") {
                        const auto *entry = ParticleOpCatalog::Get()->FindOpByCode(GetOpCode(opNode.payload));
                        const auto *tNode = entry ? GetTypeNode(entry->typeId) : nullptr;
                        if (!entry || !tNode || !tNode->info)
                            return Fail(error, "ParticleStageOpNode payload reflection unavailable");
                        if (!ReadValue(entry->extractMut(opNode.payload), tNode->info, it->value, patchMode, nullptr, k, depth + 1u, error))
                            return false;
                    } else {
                        return Fail(error, "Unknown field on ParticleStageOpNode: " + std::string(k));
                    }
                }
                return true;
            }
            if (SameType(info, TypeInfo<ParticleRendererNode>::RtInfo())) {
                if (!in.IsObject())
                    return Fail(error, "ParticleRendererNode must be a JSON object");
                auto &rNode = *static_cast<ParticleRendererNode *>(ptr);
                if (!patchMode) {
                    if (!in.HasMember("type") || !in["type"].IsString())
                        return Fail(error, "ParticleRendererNode requires string 'type'");
                    const std::string_view typeName(in["type"].GetString(), in["type"].GetStringLength());
                    const auto            *entry = ParticleOpCatalog::Get()->FindRendererByTypeName(typeName);
                    if (!entry)
                        return Fail(error, "Unknown Particle renderer type: " + std::string(typeName));
                    rNode.payload = entry->makeDefault();
                    rNode.enabled = true;
                }
                for (auto it = in.MemberBegin(); it != in.MemberEnd(); ++it) {
                    const std::string_view k(it->name.GetString(), it->name.GetStringLength());
                    if (k == "type") {
                        if (patchMode) {
                            if (!it->value.IsString())
                                return Fail(error, "ParticleRendererNode 'type' must be a string");
                            const auto *curEntry = ParticleOpCatalog::Get()->FindRendererByType(GetRendererType(rNode.payload));
                            const auto *curNode  = curEntry ? GetTypeNode(curEntry->typeId) : nullptr;
                            if (!curNode || !curNode->info ||
                                curNode->info->name != std::string_view(it->value.GetString(), it->value.GetStringLength()))
                                return Fail(error, "Cannot change renderer 'type' in patch mode");
                        }
                        continue;
                    }
                    if (k == "name") {
                        if (!ReadValue(&rNode.name, TypeInfo<Name>::RtInfo(), it->value, false, nullptr, k, depth + 1u, error))
                            return false;
                    } else if (k == "enabled") {
                        if (!it->value.IsBool())
                            return Fail(error, "ParticleRendererNode 'enabled' must be boolean");
                        rNode.enabled = it->value.GetBool();
                    } else if (k == "params") {
                        const auto *entry = ParticleOpCatalog::Get()->FindRendererByType(GetRendererType(rNode.payload));
                        const auto *tNode = entry ? GetTypeNode(entry->typeId) : nullptr;
                        if (!entry || !tNode || !tNode->info)
                            return Fail(error, "ParticleRendererNode payload reflection unavailable");
                        if (!ReadValue(entry->extractMut(rNode.payload), tNode->info, it->value, patchMode, nullptr, k, depth + 1u, error))
                            return false;
                    } else {
                        return Fail(error, "Unknown field on ParticleRendererNode: " + std::string(k));
                    }
                }
                return true;
            }

            // Enums via TypeNode::enums & TypeNode::enumRange.
            const auto *si = info->staticInfo;
            if (si->isEnum) {
                uint64_t raw = 0u;
                if (in.IsString()) {
                    const std::string_view label(in.GetString(), in.GetStringLength());
                    if (!ReflectedStringToEnum(info, label, raw))
                        return Fail(error, "Invalid enum value '" + std::string(label) + "' for " + std::string(info->name));
                } else if (in.IsUint64()) {
                    raw              = in.GetUint64();
                    const auto *node = GetTypeNode(info);
                    if (!node || (node->enumRange && (raw < node->enumRange->first || raw >= node->enumRange->end)) ||
                        ReflectedEnumToString(info, raw).empty())
                        return Fail(error, "Out-of-range enum value for " + std::string(info->name));
                } else {
                    return Fail(error, "Expected enum string for " + std::string(fieldName));
                }
                if (si->size == 1u)
                    *static_cast<uint8_t *>(ptr) = static_cast<uint8_t>(raw);
                else if (si->size == 2u)
                    *static_cast<uint16_t *>(ptr) = static_cast<uint16_t>(raw);
                else if (si->size == 4u)
                    *static_cast<uint32_t *>(ptr) = static_cast<uint32_t>(raw);
                else if (si->size == 8u)
                    *static_cast<uint64_t *>(ptr) = raw;
                return true;
            }

            // Primitives with automatic reflection RANGE_MIN / RANGE_MAX enforcement.
            switch (si->primitiveKind) {
            case PrimitiveKind::BOOL:
                if (!in.IsBool())
                    return Fail(error, "Expected boolean for field: " + std::string(fieldName));
                *static_cast<bool *>(ptr) = in.GetBool();
                return true;
            case PrimitiveKind::FLOAT: {
                if (!in.IsNumber())
                    return Fail(error, "Expected float for field: " + std::string(fieldName));
                const double v = in.GetDouble();
                if (!CheckNumericBounds(v, memberProps, fieldName, error))
                    return false;
                *static_cast<float *>(ptr) = static_cast<float>(v);
                return true;
            }
            case PrimitiveKind::DOUBLE: {
                if (!in.IsNumber())
                    return Fail(error, "Expected number for field: " + std::string(fieldName));
                const double v = in.GetDouble();
                if (!CheckNumericBounds(v, memberProps, fieldName, error))
                    return false;
                *static_cast<double *>(ptr) = v;
                return true;
            }
            case PrimitiveKind::UINT32:
            case PrimitiveKind::UINT16:
            case PrimitiveKind::UINT8:
            case PrimitiveKind::UINT64: {
                if (!in.IsUint64())
                    return Fail(error, "Expected unsigned integer for field: " + std::string(fieldName));
                const uint64_t v = in.GetUint64();
                if (!CheckNumericBounds(static_cast<double>(v), memberProps, fieldName, error))
                    return false;
                if (si->primitiveKind == PrimitiveKind::UINT8 && v <= 255u)
                    *static_cast<uint8_t *>(ptr) = static_cast<uint8_t>(v);
                else if (si->primitiveKind == PrimitiveKind::UINT16 && v <= 65535u)
                    *static_cast<uint16_t *>(ptr) = static_cast<uint16_t>(v);
                else if (si->primitiveKind == PrimitiveKind::UINT32 && v <= UINT32_MAX)
                    *static_cast<uint32_t *>(ptr) = static_cast<uint32_t>(v);
                else if (si->primitiveKind == PrimitiveKind::UINT64)
                    *static_cast<uint64_t *>(ptr) = v;
                else
                    return Fail(error, "Unsigned integer overflow for field: " + std::string(fieldName));
                return true;
            }
            case PrimitiveKind::INT32:
            case PrimitiveKind::INT16:
            case PrimitiveKind::INT8:
            case PrimitiveKind::INT64: {
                if (!in.IsInt64())
                    return Fail(error, "Expected signed integer for field: " + std::string(fieldName));
                const int64_t v = in.GetInt64();
                if (!CheckNumericBounds(static_cast<double>(v), memberProps, fieldName, error))
                    return false;
                if (si->primitiveKind == PrimitiveKind::INT8 && v >= INT8_MIN && v <= INT8_MAX)
                    *static_cast<int8_t *>(ptr) = static_cast<int8_t>(v);
                else if (si->primitiveKind == PrimitiveKind::INT16 && v >= INT16_MIN && v <= INT16_MAX)
                    *static_cast<int16_t *>(ptr) = static_cast<int16_t>(v);
                else if (si->primitiveKind == PrimitiveKind::INT32 && v >= INT32_MIN && v <= INT32_MAX)
                    *static_cast<int32_t *>(ptr) = static_cast<int32_t>(v);
                else if (si->primitiveKind == PrimitiveKind::INT64)
                    *static_cast<int64_t *>(ptr) = v;
                else
                    return Fail(error, "Signed integer overflow for field: " + std::string(fieldName));
                return true;
            }
            default: break;
            }

            // Sequence containers (std::vector<T>).
            if (const auto *ci = info->containerInfo; ci && ci->sequenceView) {
                if (!in.IsArray())
                    return Fail(error, "Expected JSON array for field: " + std::string(fieldName));
                const auto *elemInfo = ci->valueTypeInfo ? ci->valueTypeInfo : (GetTypeNode(ci->GetValueTypeId()) ? GetTypeNode(ci->GetValueTypeId())->info : nullptr);
                if (!elemInfo)
                    return Fail(error, "Sequence element type not reflected");
                SequenceVisitor visitor(ci, ptr);
                visitor.Clear();
                visitor.Reserve(in.Size());
                for (rapidjson::SizeType i = 0; i < in.Size(); ++i) {
                    void *elemPtr = visitor.Emplace();
                    if (!elemPtr)
                        return Fail(error, "Failed to emplace element in array: " + std::string(fieldName));
                    if (!ReadValue(elemPtr, elemInfo, in[i], false, nullptr, fieldName, depth + 1u, error))
                        return false;
                }
                return true;
            }

            // Generic reflected struct: iterate JSON object members strictly against TypeNode::members.
            if (!in.IsObject())
                return Fail(error, "Expected JSON object for struct field: " + std::string(fieldName));
            const auto *node = GetTypeNode(info);
            if (!node)
                return Fail(error, "Type is not reflected: " + std::string(info->name));
            for (auto it = in.MemberBegin(); it != in.MemberEnd(); ++it) {
                const std::string_view key(it->name.GetString(), it->name.GetStringLength());
                const auto             memIt = node->members.find(key);
                if (memIt == node->members.end() || memIt->second.isStatic || !memIt->second.info)
                    return Fail(error, "Unknown member '" + std::string(key) + "' on " + std::string(info->name));
                const auto &member = memIt->second;
                if (!member.addressFn)
                    return Fail(error, "Member '" + std::string(key) + "' is not directly writable");
                if (!ReadValue(member.addressFn(ptr), member.info, it->value, patchMode, &member.properties, key, depth + 1u, error))
                    return false;
            }
            return true;
        }
    } // namespace

    bool SerializeReflectedToJson(const void *obj, const TypeInfoRT *typeInfo, std::string &outJson, std::string &error)
    {
        error.clear();
        rapidjson::Document doc;
        if (!WriteValue(obj, typeInfo, doc, doc.GetAllocator(), 0u, error))
            return false;
        rapidjson::StringBuffer                    buf;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buf);
        doc.Accept(writer);
        outJson.assign(buf.GetString(), buf.GetSize());
        return true;
    }

    bool DeserializeReflectedFromJson(void *obj, const TypeInfoRT *typeInfo, std::string_view jsonText, std::string &error)
    {
        error.clear();
        if (jsonText.empty() || jsonText.size() > MAX_PARTICLE_SOURCE_BYTES)
            return Fail(error, "JSON input is empty or exceeds size limit");
        rapidjson::Document doc;
        if (doc.Parse(jsonText.data(), jsonText.size()).HasParseError())
            return Fail(error, "Invalid JSON syntax");
        return ReadValue(obj, typeInfo, doc, false, nullptr, typeInfo ? typeInfo->name : std::string_view("root"), 0u, error);
    }

    bool PatchReflectedFromJson(void *obj, const TypeInfoRT *typeInfo, std::string_view patchJson, std::string &error)
    {
        error.clear();
        if (patchJson.empty() || patchJson.size() > MAX_PARTICLE_SOURCE_BYTES)
            return Fail(error, "JSON patch is empty or exceeds size limit");
        rapidjson::Document doc;
        if (doc.Parse(patchJson.data(), patchJson.size()).HasParseError() || !doc.IsObject())
            return Fail(error, "JSON patch must be a valid JSON object");
        return ReadValue(obj, typeInfo, doc, true, nullptr, typeInfo ? typeInfo->name : std::string_view("patch"), 0u, error);
    }

    bool ParseParticleSystemJson(std::string_view text, ParticleSystemDesc &outSystem, std::string &error)
    {
        ParticleSystemDesc candidate;
        if (!DeserializeReflectedFromJson(&candidate, TypeInfo<ParticleSystemDesc>::RtInfo(), text, error))
            return false;
        if (candidate.emitters.empty() || candidate.emitters.size() > MAX_PARTICLE_EMITTERS)
            return Fail(error, "ParticleSystemDesc requires 1.." + std::to_string(MAX_PARTICLE_EMITTERS) + " emitters");
        const auto checkStage = [&](const std::vector<ParticleStageOpNode> &nodes, ParticleStage expected) -> bool {
            for (const auto &node : nodes) {
                if (GetOpStage(GetOpCode(node.payload)) != expected)
                    return Fail(error, "Particle stage op does not belong to target stage");
            }
            return true;
        };
        for (const auto &emitter : candidate.emitters) {
            if (emitter.name.GetStr().empty())
                return Fail(error, "Particle emitter requires a non-empty name");
            if (!checkStage(emitter.emitterInit, ParticleStage::EMITTER_INIT) ||
                !checkStage(emitter.emitterUpdate, ParticleStage::EMITTER_UPDATE) ||
                !checkStage(emitter.particleSpawn, ParticleStage::PARTICLE_SPAWN) ||
                !checkStage(emitter.solverUpdate, ParticleStage::SOLVER_UPDATE))
                return false;
        }
        outSystem = std::move(candidate);
        return true;
    }

    bool WriteParticleSystemJson(const ParticleSystemDesc &system, std::string &outText, std::string &error)
    {
        return SerializeReflectedToJson(&system, TypeInfo<ParticleSystemDesc>::RtInfo(), outText, error);
    }

    bool PatchParticleOpNodeJson(ParticleStageOpNode &node, std::string_view patchJson, std::string &error)
    {
        const auto *entry = ParticleOpCatalog::Get()->FindOpByCode(GetOpCode(node.payload));
        const auto *tNode = entry ? GetTypeNode(entry->typeId) : nullptr;
        if (!entry || !tNode || !tNode->info)
            return Fail(error, "ParticleStageOpNode type is not reflected");
        ParticleStageOpNode copy = node;
        if (!PatchReflectedFromJson(entry->extractMut(copy.payload), tNode->info, patchJson, error))
            return false;
        node = std::move(copy);
        return true;
    }

    bool PatchParticleRendererNodeJson(ParticleRendererNode &node, std::string_view patchJson, std::string &error)
    {
        const auto *entry = ParticleOpCatalog::Get()->FindRendererByType(GetRendererType(node.payload));
        const auto *tNode = entry ? GetTypeNode(entry->typeId) : nullptr;
        if (!entry || !tNode || !tNode->info)
            return Fail(error, "ParticleRendererNode type is not reflected");
        ParticleRendererNode copy = node;
        if (!PatchReflectedFromJson(entry->extractMut(copy.payload), tNode->info, patchJson, error))
            return false;
        node = std::move(copy);
        return true;
    }

} // namespace sky::particle
