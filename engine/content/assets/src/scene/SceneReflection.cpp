#include <content/scene/SceneReflection.h>

#include <core/hash/Fnv1a.h>
#include <core/math/Color.h>
#include <core/math/Quaternion.h>
#include <core/math/Vector2.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <core/name/Name.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/Any.h>
#include <framework/serialization/ArrayVisitor.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>
#include <unordered_set>

namespace sky::scene {
    namespace {
        constexpr uint32_t MAX_REFLECTION_DEPTH  = 16;
        constexpr uint32_t MAX_SEQUENCE_ELEMENTS = 65536;

        template <typename... Ts>
        struct TypeList {};

        using LeafScalarTypes = TypeList<bool,
                                         int8_t,
                                         uint8_t,
                                         int16_t,
                                         uint16_t,
                                         int32_t,
                                         uint32_t,
                                         int64_t,
                                         uint64_t,
                                         char,
                                         float,
                                         double,
                                         std::string,
                                         Name,
                                         Uuid,
                                         Color,
                                         Vector2,
                                         Vector3,
                                         Vector4,
                                         Quaternion>;

        template <typename... Ts>
        bool MatchesAnyTypeId(TypeList<Ts...>, const Uuid &id)
        {
            return id && ((id == TypeInfo<Ts>::RegisteredId()) || ...);
        }

        const TypeInfoRT *FindRegisteredTypeInfo(const Uuid &id)
        {
            const auto *node = id ? GetTypeNode(id) : nullptr;
            return node ? node->info : nullptr;
        }

        bool IsRegisteredEnumType(const TypeInfoRT *info)
        {
            const auto *node = info ? GetTypeNode(info->registeredId) : nullptr;
            return node && !node->enums.empty();
        }

        bool IsLeafType(const TypeInfoRT *info)
        {
            return info && (IsRegisteredEnumType(info) || MatchesAnyTypeId(LeafScalarTypes{}, info->registeredId));
        }

        const TypeInfoRT *ResolveValueTypeInfo(const ContainerInfo *c)
        {
            if (!c) {
                return nullptr;
            }
            return c->valueTypeInfo ? c->valueTypeInfo : FindRegisteredTypeInfo(c->GetValueTypeId());
        }

        const TypeInfoRT *ResolveKeyTypeInfo(const ContainerInfo *c)
        {
            if (!c) {
                return nullptr;
            }
            return c->keyTypeInfo ? c->keyTypeInfo : FindRegisteredTypeInfo(c->GetKeyTypeId());
        }

        bool IsSequenceType(const TypeInfoRT *info)
        {
            return info && !IsLeafType(info) && info->containerInfo && info->containerInfo->sequenceView &&
                   ResolveValueTypeInfo(info->containerInfo) != nullptr;
        }

        bool IsFixedArrayType(const TypeInfoRT *info)
        {
            return info && !IsLeafType(info) && info->containerInfo && info->containerInfo->fixedArrayView &&
                   ResolveValueTypeInfo(info->containerInfo) != nullptr;
        }

        bool IsOptionalType(const TypeInfoRT *info)
        {
            return info && !IsLeafType(info) && info->containerInfo && info->containerInfo->optionalView &&
                   ResolveValueTypeInfo(info->containerInfo) != nullptr;
        }

        bool IsAssociativeType(const TypeInfoRT *info)
        {
            if (!info || IsLeafType(info) || !info->containerInfo || !info->containerInfo->associativeView) {
                return false;
            }
            if (ResolveKeyTypeInfo(info->containerInfo) == nullptr) {
                return false;
            }
            return !info->containerInfo->associativeView->IsMap() || ResolveValueTypeInfo(info->containerInfo) != nullptr;
        }

        bool IsNestedStructType(const TypeInfoRT *info)
        {
            if (!info || IsLeafType(info) || IsSequenceType(info) || IsFixedArrayType(info) || IsOptionalType(info) ||
                IsAssociativeType(info)) {
                return false;
            }
            const auto *node = GetTypeNode(info->registeredId);
            return node && !node->members.empty() && node->enums.empty();
        }

        uint64_t ReadEnumRaw(const TypeInfoRT *info, const void *ptr)
        {
            if (!info || !ptr) {
                return 0;
            }
            if (info->readEnum != nullptr) {
                int64_t  sVal = 0;
                uint64_t uVal = 0;
                if (info->readEnum(ptr, sVal, uVal)) {
                    return uVal;
                }
            }
            uint64_t raw = 0;
            if (info->staticInfo != nullptr) {
                std::memcpy(&raw, ptr, std::min<size_t>(info->staticInfo->size, sizeof(raw)));
            }
            return raw;
        }

        bool AssignReflectedStorage(const TypeInfoRT *info, const void *src, void *dst)
        {
            if (!info || !src || !dst) {
                return false;
            }
            if (info->copy) {
                if (info->destructor) {
                    info->destructor(dst);
                }
                info->copy(src, dst);
                return true;
            }
            if (info->staticInfo && info->staticInfo->isTrivial) {
                std::memcpy(dst, src, info->staticInfo->size);
                return true;
            }
            return false;
        }

        bool TryReadNumber(const SceneValue &val, double &out)
        {
            if (const auto *d = std::get_if<double>(&val.data)) {
                if (!std::isfinite(*d)) {
                    return false;
                }
                out = *d;
                return true;
            }
            if (const auto *i = std::get_if<int64_t>(&val.data)) {
                out = static_cast<double>(*i);
                return true;
            }
            if (const auto *u = std::get_if<uint64_t>(&val.data)) {
                out = static_cast<double>(*u);
                return true;
            }
            return false;
        }

        bool TryReadFloatArray(const SceneValue &val, float *out, size_t count)
        {
            const auto *arr = std::get_if<SceneValueArray>(&val.data);
            if (!arr || arr->size() != count) {
                return false;
            }
            for (size_t i = 0; i < count; ++i) {
                double d = 0.0;
                if (!TryReadNumber((*arr)[i], d) || std::abs(d) > static_cast<double>(std::numeric_limits<float>::max())) {
                    return false;
                }
                out[i] = static_cast<float>(d);
            }
            return true;
        }

        template <typename Target>
        bool TryExtractIntegral(const SceneValue &value, Any &out)
        {
            if constexpr (std::is_signed_v<Target>) {
                int64_t raw = 0;
                if (const auto *i = std::get_if<int64_t>(&value.data)) {
                    raw = *i;
                } else if (const auto *u = std::get_if<uint64_t>(&value.data);
                           u && *u <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
                    raw = static_cast<int64_t>(*u);
                } else {
                    return false;
                }
                if (raw < static_cast<int64_t>(std::numeric_limits<Target>::min()) ||
                    raw > static_cast<int64_t>(std::numeric_limits<Target>::max())) {
                    return false;
                }
                out = Any(static_cast<Target>(raw));
                return true;
            } else {
                uint64_t raw = 0;
                if (const auto *u = std::get_if<uint64_t>(&value.data)) {
                    raw = *u;
                } else if (const auto *i = std::get_if<int64_t>(&value.data); i && *i >= 0) {
                    raw = static_cast<uint64_t>(*i);
                } else {
                    return false;
                }
                if (raw > static_cast<uint64_t>(std::numeric_limits<Target>::max())) {
                    return false;
                }
                out = Any(static_cast<Target>(raw));
                return true;
            }
        }

        template <typename... Ts>
        bool TryExtractAnyIntegral(TypeList<Ts...>, const Uuid &id, const SceneValue &value, Any &out)
        {
            bool matched = false;
            const auto check = [&](auto tag) -> bool {
                using T = decltype(tag);
                if (id != TypeInfo<T>::RegisteredId()) {
                    return false;
                }
                matched = true;
                return TryExtractIntegral<T>(value, out);
            };
            const bool ok = (check(Ts{}) || ...);
            return matched && ok;
        }

        bool CanRepresentRecursive(const TypeInfoRT *type, std::unordered_set<Uuid> &visiting, uint32_t depth)
        {
            if (!type || depth > MAX_REFLECTION_DEPTH) {
                return false;
            }
            if (type->staticInfo && type->staticInfo->isPointer) {
                return false;
            }
            if (IsLeafType(type)) {
                return true;
            }
            if (IsSequenceType(type) || IsFixedArrayType(type) || IsOptionalType(type)) {
                return CanRepresentRecursive(ResolveValueTypeInfo(type->containerInfo), visiting, depth + 1);
            }
            if (IsAssociativeType(type)) {
                if (!CanRepresentRecursive(ResolveKeyTypeInfo(type->containerInfo), visiting, depth + 1)) {
                    return false;
                }
                if (type->containerInfo->associativeView->IsMap()) {
                    return CanRepresentRecursive(ResolveValueTypeInfo(type->containerInfo), visiting, depth + 1);
                }
                return true;
            }
            if (IsNestedStructType(type)) {
                if (!visiting.insert(type->registeredId).second) {
                    return false;
                }
                const auto *node = GetTypeNode(type->registeredId);
                for (const auto &[memberName, member] : node->members) {
                    (void)memberName;
                    if (member.info && !CanRepresentRecursive(member.info, visiting, depth + 1)) {
                        visiting.erase(type->registeredId);
                        return false;
                    }
                }
                visiting.erase(type->registeredId);
                return true;
            }
            return false;
        }

        bool LeafAnyToSceneValue(const Any &value, SceneValue &out, const SceneReflectionOptions &options)
        {
            if (!value || !value.Info() || !value.Info()->registeredId || !value.Data()) {
                return false;
            }
            const auto *info = value.Info();
            if (const TypeNode *node = GetTypeNode(info->registeredId);
                (node && !node->enums.empty()) || (info->staticInfo && info->staticInfo->isEnum)) {
                if (!node || node->enums.empty()) {
                    return false;
                }
                const auto it = node->enums.find(ReadEnumRaw(info, value.Data()));
                if (it == node->enums.end()) {
                    return false;
                }
                out = SceneValue(std::string(it->second));
                return true;
            }

            if (const auto *v = value.GetAsConst<bool>()) {
                out = SceneValue(*v);
                return true;
            }
            if (const auto *v = value.GetAsConst<int8_t>()) {
                out = SceneValue(static_cast<int64_t>(*v));
                return true;
            }
            if (const auto *v = value.GetAsConst<int16_t>()) {
                out = SceneValue(static_cast<int64_t>(*v));
                return true;
            }
            if (const auto *v = value.GetAsConst<int32_t>()) {
                out = SceneValue(static_cast<int64_t>(*v));
                return true;
            }
            if (const auto *v = value.GetAsConst<int64_t>()) {
                out = SceneValue(*v);
                return true;
            }
            if (const auto *v = value.GetAsConst<char>()) {
                out = SceneValue(static_cast<int64_t>(*v));
                return true;
            }
            if (const auto *v = value.GetAsConst<uint8_t>()) {
                out = SceneValue(static_cast<uint64_t>(*v));
                return true;
            }
            if (const auto *v = value.GetAsConst<uint16_t>()) {
                out = SceneValue(static_cast<uint64_t>(*v));
                return true;
            }
            if (const auto *v = value.GetAsConst<uint32_t>()) {
                out = SceneValue(static_cast<uint64_t>(*v));
                return true;
            }
            if (const auto *v = value.GetAsConst<uint64_t>()) {
                out = SceneValue(*v);
                return true;
            }
            if (const auto *v = value.GetAsConst<float>()) {
                if (!std::isfinite(*v)) {
                    return false;
                }
                out = SceneValue(static_cast<double>(*v));
                return true;
            }
            if (const auto *v = value.GetAsConst<double>()) {
                if (!std::isfinite(*v)) {
                    return false;
                }
                out = SceneValue(*v);
                return true;
            }
            if (const auto *v = value.GetAsConst<std::string>()) {
                out = SceneValue(*v);
                return true;
            }
            if (const auto *v = value.GetAsConst<Name>()) {
                out = SceneValue(std::string(v->GetStr()));
                return true;
            }
            if (const auto *v = value.GetAsConst<Vector2>()) {
                if (!std::isfinite(v->x) || !std::isfinite(v->y)) {
                    return false;
                }
                out = SceneValue(SceneValueArray{v->x, v->y});
                return true;
            }
            if (const auto *v = value.GetAsConst<Vector3>()) {
                if (!std::isfinite(v->x) || !std::isfinite(v->y) || !std::isfinite(v->z)) {
                    return false;
                }
                out = SceneValue(SceneValueArray{v->x, v->y, v->z});
                return true;
            }
            if (const auto *v = value.GetAsConst<Vector4>()) {
                if (!std::isfinite(v->x) || !std::isfinite(v->y) || !std::isfinite(v->z) || !std::isfinite(v->w)) {
                    return false;
                }
                out = SceneValue(SceneValueArray{v->x, v->y, v->z, v->w});
                return true;
            }
            if (const auto *v = value.GetAsConst<Color>()) {
                if (!std::isfinite(v->r) || !std::isfinite(v->g) || !std::isfinite(v->b) || !std::isfinite(v->a)) {
                    return false;
                }
                out = SceneValue(SceneValueArray{v->r, v->g, v->b, v->a});
                return true;
            }
            if (const auto *v = value.GetAsConst<Quaternion>()) {
                if (!std::isfinite(v->w) || !std::isfinite(v->x) || !std::isfinite(v->y) || !std::isfinite(v->z)) {
                    return false;
                }
                out = SceneValue(SceneValueArray{v->w, v->x, v->y, v->z});
                return true;
            }
            if (const auto *v = value.GetAsConst<Uuid>()) {
                if (!*v) {
                    out = SceneValue(SceneAssetRef{});
                    return true;
                }
                const std::string formatted = options.formatAssetRef ? options.formatAssetRef(*v) : std::string{};
                out = SceneValue(SceneAssetRef{formatted.empty() ? v->ToString() : formatted});
                return true;
            }
            return false;
        }

        bool LeafSceneValueToAny(const SceneValue &value, const TypeInfoRT *targetType, Any &out, const SceneReflectionOptions &options)
        {
            if (!targetType || !targetType->registeredId) {
                return false;
            }
            if (const TypeNode *node = GetTypeNode(targetType->registeredId);
                (node && !node->enums.empty()) || (targetType->staticInfo && targetType->staticInfo->isEnum)) {
                if (!node || node->enums.empty()) {
                    return false;
                }
                if (const auto *text = std::get_if<std::string>(&value.data)) {
                    for (const auto &[raw, label] : node->enums) {
                        if (label == *text) {
                            out = Any::CreateEnum(targetType, static_cast<int64_t>(raw));
                            return static_cast<bool>(out);
                        }
                    }
                    return false;
                }
                uint64_t raw = 0;
                if (const auto *u = std::get_if<uint64_t>(&value.data)) {
                    raw = *u;
                } else if (const auto *i = std::get_if<int64_t>(&value.data); i && *i >= 0) {
                    raw = static_cast<uint64_t>(*i);
                } else {
                    return false;
                }
                if (!node->enums.contains(raw)) {
                    return false;
                }
                out = Any::CreateEnum(targetType, static_cast<int64_t>(raw));
                return static_cast<bool>(out);
            }

            const Uuid id = targetType->registeredId;
            if (id == TypeInfo<bool>::RegisteredId()) {
                if (const auto *b = std::get_if<bool>(&value.data)) {
                    out = Any(*b);
                    return true;
                }
                return false;
            }
            if (MatchesAnyTypeId(TypeList<int8_t, uint8_t, int16_t, uint16_t, char, int32_t, uint32_t, int64_t, uint64_t>{}, id)) {
                return TryExtractAnyIntegral(TypeList<int8_t, uint8_t, int16_t, uint16_t, char, int32_t, uint32_t, int64_t, uint64_t>{}, id, value,
                                             out);
            }
            if (id == TypeInfo<float>::RegisteredId()) {
                double d = 0.0;
                if (!TryReadNumber(value, d) || std::abs(d) > static_cast<double>(std::numeric_limits<float>::max())) {
                    return false;
                }
                out = Any(static_cast<float>(d));
                return true;
            }
            if (id == TypeInfo<double>::RegisteredId()) {
                double d = 0.0;
                if (!TryReadNumber(value, d)) {
                    return false;
                }
                out = Any(d);
                return true;
            }
            if (id == TypeInfo<std::string>::RegisteredId()) {
                if (const auto *s = std::get_if<std::string>(&value.data)) {
                    out = Any(*s);
                    return true;
                }
                if (const auto *ref = std::get_if<SceneAssetRef>(&value.data)) {
                    out = Any(ref->path);
                    return true;
                }
                return false;
            }
            if (id == TypeInfo<Name>::RegisteredId()) {
                if (const auto *s = std::get_if<std::string>(&value.data)) {
                    out = Any(Name(s->c_str()));
                    return true;
                }
                return false;
            }
            if (id == TypeInfo<Vector2>::RegisteredId()) {
                float v[2] = {};
                if (!TryReadFloatArray(value, v, 2)) {
                    return false;
                }
                out = Any(Vector2(v[0], v[1]));
                return true;
            }
            if (id == TypeInfo<Vector3>::RegisteredId()) {
                float v[3] = {};
                if (!TryReadFloatArray(value, v, 3)) {
                    return false;
                }
                out = Any(Vector3(v[0], v[1], v[2]));
                return true;
            }
            if (id == TypeInfo<Vector4>::RegisteredId()) {
                float v[4] = {};
                if (!TryReadFloatArray(value, v, 4)) {
                    return false;
                }
                out = Any(Vector4(v[0], v[1], v[2], v[3]));
                return true;
            }
            if (id == TypeInfo<Color>::RegisteredId()) {
                float v[4] = {};
                if (!TryReadFloatArray(value, v, 4)) {
                    return false;
                }
                out = Any(Color{v[0], v[1], v[2], v[3]});
                return true;
            }
            if (id == TypeInfo<Quaternion>::RegisteredId()) {
                float q[4] = {};
                if (!TryReadFloatArray(value, q, 4)) {
                    return false;
                }
                out = Any(Quaternion(q[0], q[1], q[2], q[3]));
                return true;
            }
            if (id == TypeInfo<Uuid>::RegisteredId()) {
                std::string ref;
                if (const auto *a = std::get_if<SceneAssetRef>(&value.data)) {
                    ref = a->path;
                } else if (const auto *s = std::get_if<std::string>(&value.data)) {
                    ref = *s;
                } else {
                    return false;
                }
                if (ref.empty() || ref == Uuid{}.ToString()) {
                    out = Any(Uuid{});
                    return true;
                }
                if (const auto parsed = Uuid::CreateFromString(ref); parsed) {
                    out = Any(parsed);
                    return true;
                }
                if (options.resolveAssetRef) {
                    if (const auto resolved = options.resolveAssetRef(ref); resolved) {
                        out = Any(resolved);
                        return true;
                    }
                }
                // Non-empty unresolved asset path fails explicitly rather than silently clearing reference.
                return false;
            }
            return false;
        }

        SceneStatus WriteObjectInternal(const Any                    &object,
                                        SceneValueObject             &outFields,
                                        const SceneReflectionOptions &options,
                                        uint32_t                      depth);

        SceneStatus WriteValueInternal(const Any                    &value,
                                       const Any                    *defaultValue,
                                       SceneValue                   &out,
                                       bool                         &outOmitted,
                                       const SceneReflectionOptions &options,
                                       uint32_t                      depth)
        {
            outOmitted = false;
            if (depth > MAX_REFLECTION_DEPTH) {
                return {SceneError::INVALID_INPUT, {}, "Reflected value nesting exceeds depth limit"};
            }
            if (!value || !value.Info() || !value.Data()) {
                return {SceneError::INVALID_INPUT, {}, "Empty reflected value"};
            }
            if (LeafAnyToSceneValue(value, out, options)) {
                if (options.sparse && defaultValue && *defaultValue) {
                    SceneValue defVal;
                    if (LeafAnyToSceneValue(*defaultValue, defVal, options) && out == defVal) {
                        outOmitted = true;
                    }
                }
                return {};
            }

            const auto *info = value.Info();
            if (IsSequenceType(info)) {
                const auto *elemInfo = ResolveValueTypeInfo(info->containerInfo);
                if (!elemInfo) {
                    return {SceneError::UNSUPPORTED, {}, "Sequence element type is not registered"};
                }
                SequenceVisitor visitor(info->containerInfo, const_cast<void *>(value.Data()));
                const size_t    count = visitor.Count();
                if (count > MAX_SEQUENCE_ELEMENTS) {
                    return {SceneError::INVALID_INPUT, {}, "Sequence element count exceeds budget"};
                }
                SceneReflectionOptions dense = options;
                dense.sparse                 = false;

                SceneValueArray arr;
                arr.reserve(count);
                for (size_t i = 0; i < count; ++i) {
                    const Any  elemAny = Any::Create(elemInfo, visitor.GetByIndex(i));
                    SceneValue elemVal;
                    bool       omitted = false;
                    if (!elemAny) {
                        return {SceneError::UNSUPPORTED, {}, "Cannot snapshot sequence element"};
                    }
                    if (const auto s = WriteValueInternal(elemAny, nullptr, elemVal, omitted, dense, depth + 1); !s) {
                        return s;
                    }
                    arr.push_back(std::move(elemVal));
                }
                out = SceneValue(std::move(arr));
                if (options.sparse && defaultValue && defaultValue->Data()) {
                    SceneValue defVal;
                    bool       defOmit = false;
                    if (WriteValueInternal(*defaultValue, nullptr, defVal, defOmit, dense, depth + 1) && out == defVal) {
                        outOmitted = true;
                    }
                }
                return {};
            }

            if (IsFixedArrayType(info)) {
                const auto  *elemInfo = ResolveValueTypeInfo(info->containerInfo);
                const auto  *view     = info->containerInfo->fixedArrayView;
                const size_t count    = view->Count();
                if (!elemInfo || count > MAX_SEQUENCE_ELEMENTS) {
                    return {SceneError::UNSUPPORTED, {}, "Unsupported fixed array type"};
                }
                SceneReflectionOptions dense = options;
                dense.sparse                 = false;

                SceneValueArray arr;
                arr.reserve(count);
                for (size_t i = 0; i < count; ++i) {
                    const Any  elemAny = Any::Create(elemInfo, const_cast<void *>(view->GetConstByIndex(value.Data(), i)));
                    SceneValue elemVal;
                    bool       omitted = false;
                    if (!elemAny) {
                        return {SceneError::UNSUPPORTED, {}, "Cannot snapshot fixed array element"};
                    }
                    if (const auto s = WriteValueInternal(elemAny, nullptr, elemVal, omitted, dense, depth + 1); !s) {
                        return s;
                    }
                    arr.push_back(std::move(elemVal));
                }
                out = SceneValue(std::move(arr));
                if (options.sparse && defaultValue && defaultValue->Data()) {
                    SceneValue defVal;
                    bool       defOmit = false;
                    if (WriteValueInternal(*defaultValue, nullptr, defVal, defOmit, dense, depth + 1) && out == defVal) {
                        outOmitted = true;
                    }
                }
                return {};
            }

            if (IsOptionalType(info)) {
                const auto *elemInfo = ResolveValueTypeInfo(info->containerInfo);
                const auto *view     = info->containerInfo->optionalView;
                SceneReflectionOptions dense = options;
                dense.sparse                 = false;
                if (!view->HasValue(value.Data())) {
                    out = SceneValue{};
                } else {
                    const Any  innerAny = Any::Create(elemInfo, const_cast<void *>(view->GetConstValue(value.Data())));
                    bool       omitted  = false;
                    if (!innerAny) {
                        return {SceneError::UNSUPPORTED, {}, "Cannot snapshot optional value"};
                    }
                    if (const auto s = WriteValueInternal(innerAny, nullptr, out, omitted, dense, depth + 1); !s) {
                        return s;
                    }
                }
                if (options.sparse && defaultValue && defaultValue->Data()) {
                    SceneValue defVal;
                    bool       defOmit = false;
                    if (WriteValueInternal(*defaultValue, nullptr, defVal, defOmit, dense, depth + 1) && out == defVal) {
                        outOmitted = true;
                    }
                }
                return {};
            }

            if (IsAssociativeType(info)) {
                const auto *view    = info->containerInfo->associativeView;
                const auto *keyInfo = ResolveKeyTypeInfo(info->containerInfo);
                const auto *valInfo = view->IsMap() ? ResolveValueTypeInfo(info->containerInfo) : nullptr;
                if (view->Count(value.Data()) > MAX_SEQUENCE_ELEMENTS) {
                    return {SceneError::INVALID_INPUT, {}, "Associative container count exceeds budget"};
                }
                SceneReflectionOptions dense = options;
                dense.sparse                 = false;

                const bool stringKeyMap = view->IsMap() && keyInfo->registeredId == TypeInfo<std::string>::RegisteredId();
                struct AssocCtx {
                    const TypeInfoRT             *keyInfo      = nullptr;
                    const TypeInfoRT             *valInfo      = nullptr;
                    const SceneReflectionOptions *dense        = nullptr;
                    uint32_t                      depth        = 0;
                    bool                          isMap        = false;
                    bool                          stringKeyMap = false;
                    SceneValueObject              objOut;
                    SceneValueArray               arrOut;
                    SceneStatus                   status;
                } ctx{keyInfo, valInfo, &dense, depth, view->IsMap(), stringKeyMap, {}, {}, {}};

                view->ForEachConst(
                    value.Data(),
                    [](const void *kPtr, const void *vPtr, void *user) {
                        auto *c = static_cast<AssocCtx *>(user);
                        if (!c->status) {
                            return;
                        }
                        if (c->stringKeyMap) {
                            const auto &keyStr = *static_cast<const std::string *>(kPtr);
                            const Any   valAny = Any::Create(c->valInfo, const_cast<void *>(vPtr));
                            SceneValue  vOut;
                            bool        omitted = false;
                            if (!valAny) {
                                c->status = {SceneError::UNSUPPORTED, keyStr, "Cannot snapshot map value"};
                                return;
                            }
                            if (const auto s = WriteValueInternal(valAny, nullptr, vOut, omitted, *c->dense, c->depth + 1); !s) {
                                c->status = s;
                                return;
                            }
                            c->objOut[keyStr] = std::move(vOut);
                        } else if (c->isMap) {
                            const Any  keyAny = Any::Create(c->keyInfo, const_cast<void *>(kPtr));
                            const Any  valAny = Any::Create(c->valInfo, const_cast<void *>(vPtr));
                            SceneValue kOut;
                            SceneValue vOut;
                            bool       omitted = false;
                            if (!keyAny || !valAny) {
                                c->status = {SceneError::UNSUPPORTED, {}, "Cannot snapshot map entry"};
                                return;
                            }
                            if (const auto s = WriteValueInternal(keyAny, nullptr, kOut, omitted, *c->dense, c->depth + 1); !s) {
                                c->status = s;
                                return;
                            }
                            if (const auto s = WriteValueInternal(valAny, nullptr, vOut, omitted, *c->dense, c->depth + 1); !s) {
                                c->status = s;
                                return;
                            }
                            SceneValueObject entry;
                            entry["key"]   = std::move(kOut);
                            entry["value"] = std::move(vOut);
                            c->arrOut.emplace_back(std::move(entry));
                        } else {
                            const Any  keyAny = Any::Create(c->keyInfo, const_cast<void *>(kPtr));
                            SceneValue kOut;
                            bool       omitted = false;
                            if (!keyAny) {
                                c->status = {SceneError::UNSUPPORTED, {}, "Cannot snapshot set element"};
                                return;
                            }
                            if (const auto s = WriteValueInternal(keyAny, nullptr, kOut, omitted, *c->dense, c->depth + 1); !s) {
                                c->status = s;
                                return;
                            }
                            c->arrOut.push_back(std::move(kOut));
                        }
                    },
                    &ctx);
                if (!ctx.status) {
                    return ctx.status;
                }
                out = stringKeyMap ? SceneValue(std::move(ctx.objOut)) : SceneValue(std::move(ctx.arrOut));
                if (options.sparse && defaultValue && defaultValue->Data()) {
                    SceneValue defVal;
                    bool       defOmit = false;
                    if (WriteValueInternal(*defaultValue, nullptr, defVal, defOmit, dense, depth + 1) && out == defVal) {
                        outOmitted = true;
                    }
                }
                return {};
            }

            if (IsNestedStructType(info)) {
                SceneValueObject nested;
                if (const auto s = WriteObjectInternal(value, nested, options, depth + 1); !s) {
                    return s;
                }
                if (options.sparse && nested.empty()) {
                    outOmitted = true;
                    return {};
                }
                out = SceneValue(std::move(nested));
                return {};
            }

            return {SceneError::UNSUPPORTED, {}, "Unsupported reflected field type '" + std::string(info->name) + "'"};
        }

        SceneStatus WriteObjectInternal(const Any                    &object,
                                        SceneValueObject             &outFields,
                                        const SceneReflectionOptions &options,
                                        uint32_t                      depth)
        {
            if (depth > MAX_REFLECTION_DEPTH) {
                return {SceneError::INVALID_INPUT, {}, "Reflected object nesting exceeds depth limit"};
            }
            const TypeNode *node = GetTypeNode(object);
            if (!node || !object.Data() || !node->info) {
                return {SceneError::INVALID_INPUT, {}, "Object has no registered reflection type"};
            }
            const Any defaultObj = options.sparse ? MakeAny(node->info->registeredId) : Any{};
            for (const auto &[memberName, member] : node->members) {
                if (!member.getterConstFn || !member.info) {
                    continue;
                }
                const Any fieldVal = member.getterConstFn(object.Data());
                if (!fieldVal) {
                    continue;
                }
                Any        defField;
                const Any *defPtr = nullptr;
                if (options.sparse && defaultObj && defaultObj.Data()) {
                    defField = member.getterConstFn(defaultObj.Data());
                    defPtr   = defField ? &defField : nullptr;
                }
                SceneValue outVal;
                bool       omitted = false;
                if (const auto s = WriteValueInternal(fieldVal, defPtr, outVal, omitted, options, depth + 1); !s) {
                    return {s.code, std::string(memberName), s.message};
                }
                if (!omitted) {
                    outFields[std::string(memberName)] = std::move(outVal);
                }
            }
            return {};
        }

        SceneStatus ReadObjectInto(const SceneValueObject       &fields,
                                   const TypeInfoRT             *type,
                                   void                         *targetStorage,
                                   const SceneReflectionOptions &options,
                                   uint32_t                      depth);

        SceneStatus ReadValueInto(const SceneValue             &value,
                                  const TypeInfoRT             *type,
                                  void                         *targetStorage,
                                  const SceneReflectionOptions &options,
                                  uint32_t                      depth)
        {
            if (depth > MAX_REFLECTION_DEPTH) {
                return {SceneError::INVALID_INPUT, {}, "Reflected value nesting exceeds depth limit"};
            }
            if (!type || !targetStorage) {
                return {SceneError::INVALID_INPUT, {}, "Missing target type or storage"};
            }
            if (IsLeafType(type)) {
                Any fieldAny;
                if (!LeafSceneValueToAny(value, type, fieldAny, options) || !fieldAny.Data()) {
                    return {SceneError::INVALID_INPUT, {},
                            "Scene value cannot convert to reflected type '" + std::string(type->name) + "'"};
                }
                if (!AssignReflectedStorage(type, fieldAny.Data(), targetStorage)) {
                    return {SceneError::UNSUPPORTED, {}, "Reflected type is not copyable"};
                }
                return {};
            }
            if (IsSequenceType(type)) {
                const auto *arr = std::get_if<SceneValueArray>(&value.data);
                if (!arr) {
                    return {SceneError::INVALID_INPUT, {}, "Expected array value for sequence type '" + std::string(type->name) + "'"};
                }
                if (arr->size() > MAX_SEQUENCE_ELEMENTS) {
                    return {SceneError::INVALID_INPUT, {}, "Sequence count exceeds budget"};
                }
                const auto *elemInfo = ResolveValueTypeInfo(type->containerInfo);
                if (!elemInfo) {
                    return {SceneError::UNSUPPORTED, {}, "Sequence element type is not registered"};
                }
                SequenceVisitor visitor(type->containerInfo, targetStorage);
                while (visitor.Count() > 0) {
                    visitor.Erase(visitor.Count() - 1);
                }
                for (const auto &elem : *arr) {
                    void *slot = visitor.Emplace();
                    if (!slot) {
                        return {SceneError::UNSUPPORTED, {}, "Could not emplace sequence element"};
                    }
                    if (const auto s = ReadValueInto(elem, elemInfo, slot, options, depth + 1); !s) {
                        return s;
                    }
                }
                return {};
            }
            if (IsFixedArrayType(type)) {
                const auto *arr  = std::get_if<SceneValueArray>(&value.data);
                auto       *view = type->containerInfo->fixedArrayView;
                if (!arr || arr->size() != view->Count()) {
                    return {SceneError::INVALID_INPUT, {}, "Fixed array size mismatch for '" + std::string(type->name) + "'"};
                }
                const auto *elemInfo = ResolveValueTypeInfo(type->containerInfo);
                for (size_t i = 0; i < arr->size(); ++i) {
                    void *slot = view->GetByIndex(targetStorage, i);
                    if (!slot) {
                        return {SceneError::UNSUPPORTED, {}, "Could not access fixed array slot"};
                    }
                    if (const auto s = ReadValueInto((*arr)[i], elemInfo, slot, options, depth + 1); !s) {
                        return s;
                    }
                }
                return {};
            }
            if (IsOptionalType(type)) {
                auto *view = type->containerInfo->optionalView;
                if (std::holds_alternative<std::monostate>(value.data)) {
                    view->Reset(targetStorage);
                    return {};
                }
                const auto *elemInfo = ResolveValueTypeInfo(type->containerInfo);
                void       *slot     = view->EmplaceDefault(targetStorage);
                if (!slot) {
                    return {SceneError::UNSUPPORTED, {}, "Could not emplace optional value"};
                }
                return ReadValueInto(value, elemInfo, slot, options, depth + 1);
            }
            if (IsAssociativeType(type)) {
                auto       *view    = type->containerInfo->associativeView;
                const auto *keyInfo = ResolveKeyTypeInfo(type->containerInfo);
                const auto *valInfo = view->IsMap() ? ResolveValueTypeInfo(type->containerInfo) : nullptr;
                view->Clear(targetStorage);
                if (view->IsMap() && keyInfo->registeredId == TypeInfo<std::string>::RegisteredId()) {
                    const auto *obj = std::get_if<SceneValueObject>(&value.data);
                    if (!obj) {
                        return {SceneError::INVALID_INPUT, {}, "Expected object for string-keyed map '" + std::string(type->name) + "'"};
                    }
                    if (obj->size() > MAX_SEQUENCE_ELEMENTS) {
                        return {SceneError::INVALID_INPUT, {}, "Map entry count exceeds budget"};
                    }
                    for (const auto &[k, v] : *obj) {
                        void *slot = view->EmplaceDefault(targetStorage, &k);
                        if (!slot) {
                            return {SceneError::UNSUPPORTED, k, "Could not insert map entry"};
                        }
                        if (const auto s = ReadValueInto(v, valInfo, slot, options, depth + 1); !s) {
                            return s;
                        }
                    }
                    return {};
                }
                const auto *arr = std::get_if<SceneValueArray>(&value.data);
                if (!arr) {
                    return {SceneError::INVALID_INPUT, {}, "Expected array for associative container '" + std::string(type->name) + "'"};
                }
                if (arr->size() > MAX_SEQUENCE_ELEMENTS) {
                    return {SceneError::INVALID_INPUT, {}, "Associative container count exceeds budget"};
                }
                for (const auto &entry : *arr) {
                    if (view->IsMap()) {
                        const auto *pairObj = std::get_if<SceneValueObject>(&entry.data);
                        if (!pairObj || !pairObj->contains("key") || !pairObj->contains("value")) {
                            return {SceneError::INVALID_INPUT, {}, "Map array entry requires 'key' and 'value'"};
                        }
                        Any keyAny;
                        if (const auto s = SceneValueToReflectedValue(pairObj->at("key"), keyInfo, keyAny, options); !s) {
                            return s;
                        }
                        void *slot = view->EmplaceDefault(targetStorage, keyAny.Data());
                        if (!slot) {
                            return {SceneError::UNSUPPORTED, {}, "Could not insert map entry"};
                        }
                        if (const auto s = ReadValueInto(pairObj->at("value"), valInfo, slot, options, depth + 1); !s) {
                            return s;
                        }
                    } else {
                        Any keyAny;
                        if (const auto s = SceneValueToReflectedValue(entry, keyInfo, keyAny, options); !s) {
                            return s;
                        }
                        if (!view->InsertKey(targetStorage, keyAny.Data())) {
                            return {SceneError::UNSUPPORTED, {}, "Could not insert set element"};
                        }
                    }
                }
                return {};
            }
            if (IsNestedStructType(type)) {
                const auto *obj = std::get_if<SceneValueObject>(&value.data);
                if (!obj) {
                    return {SceneError::INVALID_INPUT, {}, "Expected object value for nested struct '" + std::string(type->name) + "'"};
                }
                return ReadObjectInto(*obj, type, targetStorage, options, depth + 1);
            }
            return {SceneError::UNSUPPORTED, {}, "Unsupported reflected type '" + std::string(type->name) + "'"};
        }

        SceneStatus ReadObjectInto(const SceneValueObject       &fields,
                                   const TypeInfoRT             *type,
                                   void                         *targetStorage,
                                   const SceneReflectionOptions &options,
                                   uint32_t                      depth)
        {
            if (depth > MAX_REFLECTION_DEPTH) {
                return {SceneError::INVALID_INPUT, {}, "Reflected object nesting exceeds depth limit"};
            }
            if (!type || !targetStorage) {
                return {SceneError::INVALID_INPUT, {}, "Missing reflection type or storage"};
            }
            const TypeNode *node = GetTypeNode(type->registeredId);
            if (!node) {
                return {SceneError::NOT_FOUND, {}, "Unregistered reflection type"};
            }
            for (const auto &[memberName, member] : node->members) {
                const auto fit = fields.find(std::string(memberName));
                if (fit == fields.end() || !member.setterFn || !member.info) {
                    continue;
                }
                Any fieldVal = member.getterConstFn ? member.getterConstFn(targetStorage) : MakeAny(member.info->registeredId);
                if (!fieldVal || !fieldVal.Data()) {
                    return {SceneError::UNSUPPORTED, std::string(memberName), "Reflected member value is not constructible"};
                }
                if (const auto s = ReadValueInto(fit->second, member.info, fieldVal.Data(), options, depth + 1); !s) {
                    return {s.code, std::string(memberName), s.message};
                }
                if (!member.setterFn(targetStorage, fieldVal.Data())) {
                    return {SceneError::INVALID_INPUT, std::string(memberName), "Reflected setter rejected scene value"};
                }
            }
            return {};
        }
    } // namespace

    std::string FormatProjectAssetRef(const Uuid &id)
    {
        if (!id) {
            return {};
        }
        if (auto *db = AssetDataBase::Get()) {
            if (const auto src = db->FindAsset(id); src && !src->path.GetStr().empty()) {
                return src->path.GetStr();
            }
        }
        return id.ToString();
    }

    Uuid ResolveProjectAssetUuid(const std::string &ref)
    {
        if (ref.empty()) {
            return {};
        }
        if (const auto parsed = Uuid::CreateFromString(ref); parsed) {
            return parsed;
        }
        if (auto *db = AssetDataBase::Get()) {
            if (const auto src = db->FindAsset("workspace", FilePath(ref))) {
                return src->uuid;
            }
            if (const auto src = db->FindAsset("engine", FilePath(ref))) {
                return src->uuid;
            }
        }
        if (auto *mgr = AssetManager::Get()) {
            if (const auto id = mgr->ResolveAssetPath(ref, AssetLoadPolicy::AllowCook); id) {
                return id;
            }
        }
        return {};
    }

    SceneReflectionOptions MakeProjectReflectionOptions(bool sparse)
    {
        return {sparse, FormatProjectAssetRef, ResolveProjectAssetUuid};
    }

    Uuid ResolveComponentTypeByName(std::string_view componentName)
    {
        if (const auto *node = SerializationContext::Get()->FindType(componentName); node && node->info) {
            return node->info->registeredId;
        }
        return Uuid::CreateWithSeed(Fnv1a32(componentName));
    }

    std::string ResolveComponentNameByType(const Uuid &componentType)
    {
        if (const auto *info = ComponentFactory::Get()->Find(componentType); info && !info->name.empty()) {
            return info->name;
        }
        if (const auto *node = GetTypeNode(componentType); node && node->info && !node->info->name.empty()) {
            return std::string(node->info->name);
        }
        if (const auto *dataType = ComponentFactory::Get()->GetPersistentDataType(componentType); dataType && !dataType->name.empty()) {
            const std::string_view dataName = dataType->name;
            if (dataName.size() > 4 && dataName.ends_with("Data")) {
                const std::string stem(dataName.substr(0, dataName.size() - 4));
                if (Uuid::CreateWithSeed(Fnv1a32(stem)) == componentType) {
                    return stem;
                }
                const std::string withComp = stem + "Component";
                if (Uuid::CreateWithSeed(Fnv1a32(withComp)) == componentType) {
                    return withComp;
                }
            }
        }
        return componentType.ToString();
    }

    bool CanRepresentReflectedType(const TypeInfoRT *type)
    {
        std::unordered_set<Uuid> visiting;
        return CanRepresentRecursive(type, visiting, 0);
    }

    SceneStatus ReflectedValueToSceneValue(const Any &value, SceneValue &out, const SceneReflectionOptions &options)
    {
        bool omitted = false;
        return WriteValueInternal(value, nullptr, out, omitted, options, 0);
    }

    SceneStatus SceneValueToReflectedValue(const SceneValue           &value,
                                           const TypeInfoRT           *targetType,
                                           Any                        &out,
                                           const SceneReflectionOptions &options)
    {
        if (!targetType) {
            return {SceneError::INVALID_INPUT, {}, "Missing target reflection type"};
        }
        if (IsLeafType(targetType)) {
            Any result;
            if (!LeafSceneValueToAny(value, targetType, result, options)) {
                return {SceneError::INVALID_INPUT, {}, "Scene value cannot convert to reflected type '" + std::string(targetType->name) + "'"};
            }
            out = std::move(result);
            return {};
        }
        Any instance = MakeAny(targetType->registeredId);
        if (!instance || !instance.Data()) {
            return {SceneError::UNSUPPORTED, {}, "Reflection type is not default constructible"};
        }
        if (const auto s = ReadValueInto(value, targetType, instance.Data(), options, 0); !s) {
            return s;
        }
        out = std::move(instance);
        return {};
    }

    SceneStatus WriteReflectedObjectToFields(const Any &object, SceneValueObject &outFields, const SceneReflectionOptions &options)
    {
        return WriteObjectInternal(object, outFields, options, 0);
    }

    SceneStatus ReadReflectedObjectFromFields(const SceneValueObject       &fields,
                                              const TypeInfoRT             *type,
                                              Any                          &out,
                                              const SceneReflectionOptions &options)
    {
        if (!type) {
            return {SceneError::INVALID_INPUT, {}, "Missing reflection type"};
        }
        Any instance = MakeAny(type->registeredId);
        if (!instance || !instance.Data()) {
            return {SceneError::UNSUPPORTED, {}, "Reflection type is not default constructible"};
        }
        if (const auto s = ReadObjectInto(fields, type, instance.Data(), options, 0); !s) {
            return s;
        }
        out = std::move(instance);
        return {};
    }

} // namespace sky::scene
