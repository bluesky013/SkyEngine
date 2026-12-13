#include <usd/UsdReflectionBridge.h>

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
#include <usd/UsdSceneStage.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>
#include <unordered_set>

namespace sky::usd {
    namespace {
        constexpr uint32_t MAX_REFLECTION_DEPTH  = 16;
        constexpr uint32_t MAX_SEQUENCE_ELEMENTS = 65536;

        template <typename... Ts>
        struct TypeList {};

        template <typename T>
        struct IsStdVector : std::false_type {};
        template <typename E>
        struct IsStdVector<std::vector<E>> : std::true_type {};

        using DirectUsdScalarTypes = TypeList<bool, int32_t, uint32_t, int64_t, uint64_t, float, double, std::string, Vector2, Vector3, Vector4, Quaternion>;
        using ExtraUsdScalarTypes  = TypeList<int8_t, uint8_t, int16_t, uint16_t, char, Name, Uuid, Color>;

        template <typename... Ts>
        bool MatchesAnyTypeId(TypeList<Ts...>, const Uuid &id)
        {
            return id && ((id == TypeInfo<Ts>::RegisteredId()) || ...);
        }

        template <typename... Ts>
        bool TryAssignDirectToUsd(TypeList<Ts...>, const Any &value, UsdValue &out)
        {
            if (!value || !value.Info() || !value.Info()->registeredId)
                return false;
            const auto assign = [&](auto tag) {
                using T = decltype(tag);
                if (const auto *v = value.GetAsConst<T>()) {
                    out = *v;
                    return true;
                }
                return false;
            };
            return (assign(Ts{}) || ...);
        }

        template <typename Dst, typename... Srcs>
        bool TryWidenToUsd(const Any &value, UsdValue &out)
        {
            const auto widen = [&](auto tag) {
                using Src = decltype(tag);
                if (const auto *v = value.GetAsConst<Src>()) {
                    out = static_cast<Dst>(*v);
                    return true;
                }
                return false;
            };
            return (widen(Srcs{}) || ...);
        }

        template <typename... Ts>
        bool TryAssignExactFromUsd(TypeList<Ts...>, const Uuid &id, const UsdValue &value, Any &out)
        {
            if (!id)
                return false;
            const auto extract = [&](auto tag) {
                using T = decltype(tag);
                if (id != TypeInfo<T>::RegisteredId())
                    return false;
                if (const auto *v = std::get_if<T>(&value)) {
                    out = Any(*v);
                    return true;
                }
                return false;
            };
            return (extract(Ts{}) || ...);
        }

        template <typename Target>
        bool TryExtractIntegral(const UsdValue &value, Any &out)
        {
            if constexpr (std::is_signed_v<Target>) {
                int64_t raw = 0;
                if (const auto *v = std::get_if<int32_t>(&value))
                    raw = *v;
                else if (const auto *v = std::get_if<int64_t>(&value))
                    raw = *v;
                else
                    return false;
                if (raw < static_cast<int64_t>(std::numeric_limits<Target>::min()) ||
                    raw > static_cast<int64_t>(std::numeric_limits<Target>::max())) {
                    return false;
                }
                out = Any(static_cast<Target>(raw));
                return true;
            } else {
                uint64_t raw = 0;
                if (const auto *v = std::get_if<uint32_t>(&value))
                    raw = *v;
                else if (const auto *v = std::get_if<uint64_t>(&value))
                    raw = *v;
                else if (const auto *v = std::get_if<int32_t>(&value); v && *v >= 0)
                    raw = static_cast<uint64_t>(*v);
                else if (const auto *v = std::get_if<int64_t>(&value); v && *v >= 0)
                    raw = static_cast<uint64_t>(*v);
                else
                    return false;
                if (raw > static_cast<uint64_t>(std::numeric_limits<Target>::max()))
                    return false;
                out = Any(static_cast<Target>(raw));
                return true;
            }
        }

        template <typename... Ts>
        bool TryExtractAnyIntegral(TypeList<Ts...>, const Uuid &id, const UsdValue &value, Any &out)
        {
            bool matched = false;
            const auto check = [&](auto tag) -> bool {
                using T = decltype(tag);
                if (id != TypeInfo<T>::RegisteredId())
                    return false;
                matched = true;
                return TryExtractIntegral<T>(value, out);
            };
            const bool ok = (check(Ts{}) || ...);
            return matched && ok;
        }

        uint64_t ReadEnumRaw(const TypeInfoRT *info, const void *ptr)
        {
            if (info == nullptr || ptr == nullptr) {
                return 0;
            }
            if (info->readEnum != nullptr) {
                int64_t  signedVal   = 0;
                uint64_t unsignedVal = 0;
                if (info->readEnum(ptr, signedVal, unsignedVal)) {
                    return unsignedVal;
                }
            }
            uint64_t raw = 0;
            if (info->staticInfo != nullptr) {
                std::memcpy(&raw, ptr, std::min<size_t>(info->staticInfo->size, sizeof(raw)));
            }
            return raw;
        }

        Any MakeEnumAny(const TypeInfoRT *info, uint64_t raw)
        {
            return Any::CreateEnum(info, static_cast<int64_t>(raw));
        }

        template <typename T>
        bool SameScalar(const T &a, const T &b)
        {
            if constexpr (std::is_same_v<T, Vector2>)
                return a.x == b.x && a.y == b.y;
            else if constexpr (std::is_same_v<T, Vector3>)
                return a.x == b.x && a.y == b.y && a.z == b.z;
            else if constexpr (std::is_same_v<T, Vector4>)
                return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
            else if constexpr (std::is_same_v<T, Quaternion>)
                return a.w == b.w && a.x == b.x && a.y == b.y && a.z == b.z;
            else
                return a == b;
        }

        bool SameUsdValue(const UsdValue &a, const UsdValue &b)
        {
            if (a.index() != b.index())
                return false;
            return std::visit(
                [&b](const auto &lhs) -> bool {
                    using T         = std::decay_t<decltype(lhs)>;
                    const auto &rhs = std::get<T>(b);
                    if constexpr (IsStdVector<T>::value) {
                        if (lhs.size() != rhs.size())
                            return false;
                        for (size_t i = 0; i < lhs.size(); ++i) {
                            if (!SameScalar(lhs[i], rhs[i]))
                                return false;
                        }
                        return true;
                    } else {
                        return SameScalar(lhs, rhs);
                    }
                },
                a);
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

        bool IsScalarLeafType(const TypeInfoRT *info)
        {
            return info && (IsRegisteredEnumType(info) || MatchesAnyTypeId(DirectUsdScalarTypes{}, info->registeredId) ||
                            MatchesAnyTypeId(ExtraUsdScalarTypes{}, info->registeredId));
        }

        bool IsSequenceType(const TypeInfoRT *info)
        {
            return info && !IsScalarLeafType(info) && info->containerInfo && info->containerInfo->sequenceView && info->containerInfo->GetValueTypeId();
        }

        bool IsPackedSequenceType(const TypeInfoRT *info)
        {
            return IsSequenceType(info) && IsScalarLeafType(FindRegisteredTypeInfo(info->containerInfo->GetValueTypeId()));
        }

        bool IsNestedStructType(const TypeInfoRT *info)
        {
            if (!info || IsScalarLeafType(info) || IsSequenceType(info))
                return false;
            const auto *node = GetTypeNode(info->registeredId);
            return node && !node->members.empty() && node->enums.empty();
        }

        bool ScalarAnyToUsdValue(const Any &value, UsdValue &out, const UsdReflectionOptions &options)
        {
            if (!value || !value.Info() || !value.Info()->registeredId)
                return false;
            const auto *info = value.Info();

            // Registered enums serialize by symbolic name for readable diffs and safe whitelist decoding.
            if (const TypeNode *node = GetTypeNode(info->registeredId);
                (node && !node->enums.empty()) || (info->staticInfo && info->staticInfo->isEnum)) {
                if (!node || node->enums.empty())
                    return false;
                const auto it = node->enums.find(ReadEnumRaw(info, value.Data()));
                if (it == node->enums.end())
                    return false;
                out = std::string(it->second);
                return true;
            }

            if (TryAssignDirectToUsd(DirectUsdScalarTypes{}, value, out) || TryWidenToUsd<int32_t, int8_t, int16_t, char>(value, out) ||
                TryWidenToUsd<uint32_t, uint8_t, uint16_t>(value, out)) {
                return true;
            }
            if (const auto *v = value.GetAsConst<Name>()) {
                out = std::string(v->GetStr());
                return true;
            }
            if (const auto *v = value.GetAsConst<Color>()) {
                out = Vector4(v->r, v->g, v->b, v->a);
                return true;
            }
            if (const auto *v = value.GetAsConst<Uuid>()) {
                if (!*v) {
                    out = UsdAssetPath{};
                    return true;
                }
                const std::string formatted = options.formatAssetRef ? options.formatAssetRef(*v) : std::string{};
                // Keep a uniform SdfAssetPath schema type across layers so path/UUID overrides never mismatch.
                out = UsdAssetPath{formatted.empty() ? v->ToString() : formatted};
                return true;
            }
            return false;
        }

        bool ScalarUsdValueToAny(const UsdValue &value, const TypeInfoRT *targetType, Any &out, const UsdReflectionOptions &options)
        {
            if (!targetType || !targetType->registeredId)
                return false;

            // Whitelist-checked enum decoding: only explicitly registered enumerators are accepted.
            if (const TypeNode *node = GetTypeNode(targetType->registeredId);
                (node && !node->enums.empty()) || (targetType->staticInfo && targetType->staticInfo->isEnum)) {
                if (!node || node->enums.empty())
                    return false;
                if (const auto *text = std::get_if<std::string>(&value)) {
                    for (const auto &[raw, label] : node->enums) {
                        if (label == *text) {
                            out = MakeEnumAny(targetType, raw);
                            return static_cast<bool>(out);
                        }
                    }
                    return false;
                }
                uint64_t raw = 0;
                if (const auto *u = std::get_if<uint32_t>(&value))
                    raw = *u;
                else if (const auto *i = std::get_if<int32_t>(&value); i && *i >= 0)
                    raw = static_cast<uint64_t>(*i);
                else
                    return false;
                if (!node->enums.contains(raw))
                    return false;
                out = MakeEnumAny(targetType, raw);
                return static_cast<bool>(out);
            }

            const Uuid id = targetType->registeredId;
            if (TryAssignExactFromUsd(TypeList<bool, Vector2, Vector3, Vector4, Quaternion>{}, id, value, out))
                return true;
            if (MatchesAnyTypeId(TypeList<int8_t, uint8_t, int16_t, uint16_t, char, int32_t, uint32_t, int64_t, uint64_t>{}, id)) {
                return TryExtractAnyIntegral(TypeList<int8_t, uint8_t, int16_t, uint16_t, char, int32_t, uint32_t, int64_t, uint64_t>{}, id,
                                             value, out);
            }
            if (id == TypeInfo<float>::RegisteredId()) {
                if (const auto *v = std::get_if<float>(&value)) {
                    out = Any(*v);
                    return true;
                }
                if (const auto *v = std::get_if<double>(&value);
                    v && (!std::isfinite(*v) || std::abs(*v) <= static_cast<double>(std::numeric_limits<float>::max()))) {
                    out = Any(static_cast<float>(*v));
                    return true;
                }
                return false;
            }
            if (id == TypeInfo<double>::RegisteredId()) {
                if (const auto *v = std::get_if<double>(&value)) {
                    out = Any(*v);
                    return true;
                }
                if (const auto *v = std::get_if<float>(&value)) {
                    out = Any(static_cast<double>(*v));
                    return true;
                }
                return false;
            }
            if (id == TypeInfo<std::string>::RegisteredId()) {
                if (const auto *v = std::get_if<std::string>(&value)) {
                    out = Any(*v);
                    return true;
                }
                if (const auto *v = std::get_if<UsdAssetPath>(&value)) {
                    out = Any(v->path);
                    return true;
                }
                return false;
            }
            if (id == TypeInfo<Name>::RegisteredId()) {
                if (const auto *v = std::get_if<std::string>(&value)) {
                    out = Any(Name(v->c_str()));
                    return true;
                }
                return false;
            }
            if (id == TypeInfo<Color>::RegisteredId()) {
                if (const auto *v = std::get_if<Vector4>(&value)) {
                    out = Any(Color{v->x, v->y, v->z, v->w});
                    return true;
                }
                return false;
            }
            if (id == TypeInfo<Uuid>::RegisteredId()) {
                std::string ref;
                if (const auto *v = std::get_if<UsdAssetPath>(&value))
                    ref = v->path;
                else if (const auto *v = std::get_if<std::string>(&value))
                    ref = *v;
                else
                    return false;
                if (ref.empty()) {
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
                // Non-empty asset path or malformed UUID fails explicitly rather than silently clearing the reference.
                return false;
            }
            return false;
        }

        template <typename DstElem>
        bool PackSequenceElements(SequenceVisitor &visitor, const TypeInfoRT *elemInfo, const UsdReflectionOptions &options, UsdValue &out)
        {
            const size_t         count = visitor.Count();
            std::vector<DstElem> arr;
            arr.reserve(count);
            for (size_t i = 0; i < count; ++i) {
                const Any elemAny = Any::Create(elemInfo, visitor.GetByIndex(i));
                UsdValue  elemUsd;
                if (!ScalarAnyToUsdValue(elemAny, elemUsd, options))
                    return false;
                const auto *typed = std::get_if<DstElem>(&elemUsd);
                if (!typed)
                    return false;
                arr.push_back(*typed);
            }
            out = std::move(arr);
            return true;
        }

        bool SequenceAnyToUsdArray(const Any &value, UsdValue &out, const UsdReflectionOptions &options)
        {
            const auto *info = value.Info();
            if (!IsPackedSequenceType(info) || !value.Data())
                return false;
            const auto     *elemInfo = FindRegisteredTypeInfo(info->containerInfo->GetValueTypeId());
            SequenceVisitor visitor(info->containerInfo, const_cast<void *>(value.Data()));
            if (visitor.Count() > MAX_SEQUENCE_ELEMENTS)
                return false;

            if (IsRegisteredEnumType(elemInfo))
                return PackSequenceElements<std::string>(visitor, elemInfo, options, out);

            const Uuid eid     = elemInfo->registeredId;
            bool       matched = false;
            const auto tryPack = [&]<typename Dst, typename... Srcs>(TypeList<Srcs...>) -> bool {
                if (!MatchesAnyTypeId(TypeList<Srcs...>{}, eid))
                    return false;
                matched = true;
                return PackSequenceElements<Dst>(visitor, elemInfo, options, out);
            };
            const bool ok = tryPack.template operator()<bool>(TypeList<bool>{}) ||
                            tryPack.template operator()<int32_t>(TypeList<int8_t, int16_t, int32_t, char>{}) ||
                            tryPack.template operator()<uint32_t>(TypeList<uint8_t, uint16_t, uint32_t>{}) ||
                            tryPack.template operator()<int64_t>(TypeList<int64_t>{}) ||
                            tryPack.template operator()<uint64_t>(TypeList<uint64_t>{}) ||
                            tryPack.template operator()<float>(TypeList<float>{}) ||
                            tryPack.template operator()<double>(TypeList<double>{}) ||
                            tryPack.template operator()<std::string>(TypeList<std::string, Name>{}) ||
                            tryPack.template operator()<Vector2>(TypeList<Vector2>{}) ||
                            tryPack.template operator()<Vector3>(TypeList<Vector3>{}) ||
                            tryPack.template operator()<Vector4>(TypeList<Vector4, Color>{}) ||
                            tryPack.template operator()<Quaternion>(TypeList<Quaternion>{}) ||
                            tryPack.template operator()<UsdAssetPath>(TypeList<Uuid>{});
            return matched && ok;
        }

        bool TryAnyToUsdLeaf(const Any &value, UsdValue &out, const UsdReflectionOptions &options)
        {
            return value && value.Info() && (ScalarAnyToUsdValue(value, out, options) || SequenceAnyToUsdArray(value, out, options));
        }

        bool AssignReflectedStorage(const TypeInfoRT *info, const void *src, void *dst)
        {
            if (!info || !src || !dst)
                return false;
            if (info->copy) {
                if (info->destructor)
                    info->destructor(dst);
                info->copy(src, dst);
                return true;
            }
            if (info->staticInfo && info->staticInfo->isTrivial) {
                std::memcpy(dst, src, info->staticInfo->size);
                return true;
            }
            return false;
        }

        bool UnpackUsdArrayIntoSequence(const UsdValue             &value,
                                        const TypeInfoRT           *seqType,
                                        void                       *targetStorage,
                                        const UsdReflectionOptions &options)
        {
            if (!IsPackedSequenceType(seqType) || !targetStorage)
                return false;
            const auto *elemInfo = FindRegisteredTypeInfo(seqType->containerInfo->GetValueTypeId());
            if (!elemInfo || (!elemInfo->copy && !(elemInfo->staticInfo && elemInfo->staticInfo->isTrivial)))
                return false;

            return std::visit(
                [&](const auto &srcVec) -> bool {
                    using T = std::decay_t<decltype(srcVec)>;
                    if constexpr (!IsStdVector<T>::value) {
                        return false;
                    } else {
                        if (srcVec.size() > MAX_SEQUENCE_ELEMENTS)
                            return false;
                        SequenceVisitor visitor(seqType->containerInfo, targetStorage);
                        while (visitor.Count() > 0)
                            visitor.Erase(visitor.Count() - 1);
                        for (const auto &elem : srcVec) {
                            UsdValue elemUsd;
                            if constexpr (std::is_same_v<T, std::vector<bool>>)
                                elemUsd = static_cast<bool>(elem);
                            else
                                elemUsd = elem;
                            Any elemAny;
                            if (!ScalarUsdValueToAny(elemUsd, elemInfo, elemAny, options) || !elemAny.Data())
                                return false;
                            void *slot = visitor.Emplace();
                            if (!slot || !AssignReflectedStorage(elemInfo, elemAny.Data(), slot))
                                return false;
                        }
                        return true;
                    }
                },
                value);
        }

        bool CanRepresentTypeRecursive(const TypeInfoRT *type, std::unordered_set<Uuid> &visiting, uint32_t depth)
        {
            if (!type || depth > MAX_REFLECTION_DEPTH)
                return false;
            if (type->staticInfo && (type->staticInfo->isPointer || type->staticInfo->isAssociativeContainer))
                return false;
            if (IsScalarLeafType(type) || IsPackedSequenceType(type))
                return true;
            if (IsSequenceType(type))
                return CanRepresentTypeRecursive(FindRegisteredTypeInfo(type->containerInfo->GetValueTypeId()), visiting, depth + 1);
            if (IsNestedStructType(type)) {
                if (!visiting.insert(type->registeredId).second)
                    return false;
                const auto *node = GetTypeNode(type->registeredId);
                for (const auto &[memberName, member] : node->members) {
                    (void)memberName;
                    if (member.info && !CanRepresentTypeRecursive(member.info, visiting, depth + 1)) {
                        visiting.erase(type->registeredId);
                        return false;
                    }
                }
                visiting.erase(type->registeredId);
                return true;
            }
            return false;
        }

        Status WriteReflectedValueInternal(UsdSceneStage              &stage,
                                           const std::string          &primPath,
                                           const std::string          &attrPath,
                                           const Any                  &value,
                                           const Any                  *defaultValue,
                                           const UsdReflectionOptions &options,
                                           uint32_t                    depth);

        Status WriteReflectedObjectInternal(UsdSceneStage              &stage,
                                            const std::string          &primPath,
                                            std::string_view            attrPrefix,
                                            const Any                  &object,
                                            const UsdReflectionOptions &options,
                                            uint32_t                    depth)
        {
            if (depth > MAX_REFLECTION_DEPTH)
                return {Error::INVALID_INPUT, primPath, "Reflected object nesting exceeds depth limit"};
            const TypeNode *node = GetTypeNode(object);
            if (!node || !object.Data() || !node->info)
                return {Error::INVALID_INPUT, primPath, "Object has no registered reflection type"};

            const Any defaultObj = options.sparse ? MakeAny(node->info->registeredId) : Any{};
            for (const auto &[memberName, member] : node->members) {
                if (!member.getterConstFn || !member.info)
                    continue;
                const Any fieldVal = member.getterConstFn(object.Data());
                if (!fieldVal)
                    continue;

                Any        defaultField;
                const Any *defaultFieldPtr = nullptr;
                if (options.sparse && defaultObj && defaultObj.Data()) {
                    defaultField    = member.getterConstFn(defaultObj.Data());
                    defaultFieldPtr = defaultField ? &defaultField : nullptr;
                }

                const std::string attrName = std::string(attrPrefix) + std::string(memberName);
                if (const auto status = WriteReflectedValueInternal(stage, primPath, attrName, fieldVal, defaultFieldPtr, options, depth + 1);
                    !status) {
                    return status;
                }
            }
            return {};
        }

        Status WriteReflectedValueInternal(UsdSceneStage              &stage,
                                           const std::string          &primPath,
                                           const std::string          &attrPath,
                                           const Any                  &value,
                                           const Any                  *defaultValue,
                                           const UsdReflectionOptions &options,
                                           uint32_t                    depth)
        {
            if (depth > MAX_REFLECTION_DEPTH)
                return {Error::INVALID_INPUT, primPath + "." + attrPath, "Reflected value nesting exceeds depth limit"};
            if (!value || !value.Info() || !value.Data())
                return {Error::INVALID_INPUT, primPath + "." + attrPath, "Empty reflected value"};

            UsdValue usdVal;
            if (TryAnyToUsdLeaf(value, usdVal, options)) {
                if (options.sparse && defaultValue && *defaultValue) {
                    UsdValue defUsd;
                    if (TryAnyToUsdLeaf(*defaultValue, defUsd, options) && SameUsdValue(usdVal, defUsd))
                        return {};
                }
                return stage.SetAttribute(primPath, attrPath, usdVal);
            }

            const auto *info = value.Info();
            if (IsSequenceType(info)) {
                const auto *elemInfo = FindRegisteredTypeInfo(info->containerInfo->GetValueTypeId());
                if (!elemInfo)
                    return {Error::UNSUPPORTED, primPath + "." + attrPath, "Sequence element type is not registered"};
                SequenceVisitor visitor(info->containerInfo, const_cast<void *>(value.Data()));
                const size_t    count = visitor.Count();
                if (count > MAX_SEQUENCE_ELEMENTS)
                    return {Error::INVALID_INPUT, primPath + "." + attrPath, "Sequence element count exceeds budget"};

                if (options.sparse && count == 0 && defaultValue && defaultValue->Data()) {
                    SequenceVisitor defVisitor(info->containerInfo, const_cast<void *>(defaultValue->Data()));
                    if (defVisitor.Count() == 0 && stage.ListAttributes(primPath, attrPath + ":").empty())
                        return {};
                }

                const std::string elemPrefix = attrPath + ":";
                if (const auto cleared = stage.ClearAttributesWithPrefix(primPath, elemPrefix); !cleared)
                    return cleared;
                if (const auto status = stage.SetAttribute(primPath, elemPrefix + "count", static_cast<uint32_t>(count)); !status)
                    return status;

                // Indexed composite elements write densely so stronger sublayer rewrites never leak stale weaker fields.
                UsdReflectionOptions denseOptions = options;
                denseOptions.sparse               = false;
                for (size_t i = 0; i < count; ++i) {
                    const Any         elemAny  = Any::Create(elemInfo, visitor.GetByIndex(i));
                    const std::string elemPath = elemPrefix + "i" + std::to_string(i);
                    if (!elemAny)
                        return {Error::UNSUPPORTED, primPath + "." + elemPath, "Cannot snapshot sequence element"};
                    if (const auto status = WriteReflectedValueInternal(stage, primPath, elemPath, elemAny, nullptr, denseOptions, depth + 1);
                        !status) {
                        return status;
                    }
                }
                return {};
            }

            if (IsNestedStructType(info))
                return WriteReflectedObjectInternal(stage, primPath, attrPath + ":", value, options, depth + 1);

            return {Error::UNSUPPORTED, primPath + "." + attrPath,
                    "Unsupported reflected field type '" + std::string(info->name) + "'"};
        }

        Status ReadReflectedObjectInto(const UsdSceneStage        &stage,
                                       const std::string          &primPath,
                                       std::string_view            attrPrefix,
                                       const TypeInfoRT           *type,
                                       void                       *targetStorage,
                                       const UsdReflectionOptions &options,
                                       uint32_t                    depth);

        Status ReadReflectedValueInto(const UsdSceneStage        &stage,
                                      const std::string          &primPath,
                                      const std::string          &attrPath,
                                      const TypeInfoRT           *type,
                                      void                       *targetStorage,
                                      bool                       &outFound,
                                      const UsdReflectionOptions &options,
                                      uint32_t                    depth)
        {
            outFound = false;
            if (depth > MAX_REFLECTION_DEPTH)
                return {Error::INVALID_INPUT, primPath + "." + attrPath, "Reflected value nesting exceeds depth limit"};
            if (!type || !targetStorage)
                return {Error::INVALID_INPUT, primPath + "." + attrPath, "Missing target type or storage"};

            if (IsPackedSequenceType(type)) {
                UsdAttributeInfo info;
                if (const auto status = stage.ReadAttribute(primPath, attrPath, info); !status)
                    return status;
                if (!info.exists)
                    return {};
                if (!UnpackUsdArrayIntoSequence(info.value, type, targetStorage, options)) {
                    return {Error::INVALID_INPUT, primPath + "." + attrPath,
                            "USD array attribute cannot convert to reflected sequence '" + std::string(type->name) + "'"};
                }
                outFound = true;
                return {};
            }

            if (IsSequenceType(type)) {
                const auto *elemInfo = FindRegisteredTypeInfo(type->containerInfo->GetValueTypeId());
                if (!elemInfo)
                    return {Error::UNSUPPORTED, primPath + "." + attrPath, "Sequence element type is not registered"};
                const std::string elemPrefix = attrPath + ":";
                UsdAttributeInfo  countInfo;
                if (const auto status = stage.ReadAttribute(primPath, elemPrefix + "count", countInfo); !status)
                    return status;
                if (!countInfo.exists)
                    return {};
                uint32_t count = 0;
                if (const auto *u = std::get_if<uint32_t>(&countInfo.value))
                    count = *u;
                else if (const auto *i = std::get_if<int32_t>(&countInfo.value); i && *i >= 0)
                    count = static_cast<uint32_t>(*i);
                else
                    return {Error::INVALID_INPUT, primPath + "." + elemPrefix + "count", "Sequence count must be a non-negative integer"};
                if (count > MAX_SEQUENCE_ELEMENTS)
                    return {Error::INVALID_INPUT, primPath + "." + elemPrefix + "count", "Sequence count exceeds budget"};

                SequenceVisitor visitor(type->containerInfo, targetStorage);
                while (visitor.Count() > 0)
                    visitor.Erase(visitor.Count() - 1);
                for (uint32_t i = 0; i < count; ++i) {
                    const std::string elemPath = elemPrefix + "i" + std::to_string(i);
                    void             *slot     = visitor.Emplace();
                    if (!slot)
                        return {Error::UNSUPPORTED, primPath + "." + elemPath, "Could not emplace sequence element"};
                    bool elemFound = false;
                    if (const auto status = ReadReflectedValueInto(stage, primPath, elemPath, elemInfo, slot, elemFound, options, depth + 1);
                        !status) {
                        return status;
                    }
                }
                outFound = true;
                return {};
            }

            if (IsNestedStructType(type)) {
                const std::string subPrefix = attrPath + ":";
                if (stage.ListAttributes(primPath, subPrefix).empty())
                    return {};
                if (const auto status = ReadReflectedObjectInto(stage, primPath, subPrefix, type, targetStorage, options, depth + 1); !status)
                    return status;
                outFound = true;
                return {};
            }

            UsdAttributeInfo info;
            if (const auto status = stage.ReadAttribute(primPath, attrPath, info); !status)
                return status;
            if (!info.exists)
                return {};
            Any fieldAny;
            if (!ScalarUsdValueToAny(info.value, type, fieldAny, options) || !fieldAny.Data()) {
                return {Error::INVALID_INPUT, primPath + "." + attrPath,
                        "USD attribute value cannot convert to reflected type '" + std::string(type->name) + "'"};
            }
            if (!AssignReflectedStorage(type, fieldAny.Data(), targetStorage))
                return {Error::UNSUPPORTED, primPath + "." + attrPath, "Reflected type is not copyable"};
            outFound = true;
            return {};
        }

        Status ReadReflectedObjectInto(const UsdSceneStage        &stage,
                                       const std::string          &primPath,
                                       std::string_view            attrPrefix,
                                       const TypeInfoRT           *type,
                                       void                       *targetStorage,
                                       const UsdReflectionOptions &options,
                                       uint32_t                    depth)
        {
            if (depth > MAX_REFLECTION_DEPTH)
                return {Error::INVALID_INPUT, primPath, "Reflected object nesting exceeds depth limit"};
            if (!type || !targetStorage)
                return {Error::INVALID_INPUT, primPath, "Missing reflection type or storage"};
            const TypeNode *node = GetTypeNode(type->registeredId);
            if (!node)
                return {Error::NOT_FOUND, primPath, "Unregistered reflection type"};

            for (const auto &[memberName, member] : node->members) {
                if (!member.setterFn || !member.info)
                    continue;
                const std::string attrName = std::string(attrPrefix) + std::string(memberName);

                Any fieldVal = member.getterConstFn ? member.getterConstFn(targetStorage) : MakeAny(member.info->registeredId);
                if (!fieldVal || !fieldVal.Data()) {
                    // Skip absent non-constructible members unless an attribute actually exists in USD.
                    UsdAttributeInfo probe;
                    const bool       hasSingle = static_cast<bool>(stage.ReadAttribute(primPath, attrName, probe)) && probe.exists;
                    const bool       hasPrefix = !stage.ListAttributes(primPath, attrName + ":").empty();
                    if (!hasSingle && !hasPrefix)
                        continue;
                    return {Error::UNSUPPORTED, primPath + "." + attrName, "Reflected member value is not constructible"};
                }

                bool found = false;
                if (const auto status = ReadReflectedValueInto(stage, primPath, attrName, member.info, fieldVal.Data(), found, options, depth + 1);
                    !status) {
                    return status;
                }
                if (found && !member.setterFn(targetStorage, fieldVal.Data()))
                    return {Error::INVALID_INPUT, primPath + "." + attrName, "Reflected setter rejected USD attribute value"};
            }
            return {};
        }
    } // namespace

    std::string FormatProjectAssetRef(const Uuid &id)
    {
        if (!id)
            return {};
        if (auto *db = AssetDataBase::Get()) {
            if (const auto src = db->FindAsset(id); src && !src->path.GetStr().empty())
                return src->path.GetStr();
        }
        return id.ToString();
    }

    Uuid ResolveProjectAssetUuid(const std::string &ref)
    {
        if (ref.empty())
            return {};
        if (const auto parsed = Uuid::CreateFromString(ref); parsed)
            return parsed;
        if (auto *db = AssetDataBase::Get()) {
            if (const auto src = db->FindAsset("workspace", FilePath(ref)))
                return src->uuid;
            if (const auto src = db->FindAsset("engine", FilePath(ref)))
                return src->uuid;
        }
        if (auto *mgr = AssetManager::Get()) {
            if (const auto id = mgr->ResolveAssetPath(ref, AssetLoadPolicy::AllowCook); id)
                return id;
        }
        return {};
    }

    UsdReflectionOptions MakeProjectReflectionOptions(bool sparse)
    {
        return {sparse, FormatProjectAssetRef, ResolveProjectAssetUuid};
    }

    bool CanRepresentReflectedTypeInUsd(const TypeInfoRT *type)
    {
        std::unordered_set<Uuid> visiting;
        return CanRepresentTypeRecursive(type, visiting, 0);
    }

    Status WriteReflectedValueToUsd(UsdSceneStage              &stage,
                                    const std::string          &primPath,
                                    const std::string          &attrPath,
                                    const Any                  &value,
                                    const UsdReflectionOptions &options)
    {
        return WriteReflectedValueInternal(stage, primPath, attrPath, value, nullptr, options, 0);
    }

    Status WriteReflectedObjectToUsd(UsdSceneStage              &stage,
                                     const std::string          &primPath,
                                     std::string_view            attrPrefix,
                                     const Any                  &object,
                                     const UsdReflectionOptions &options)
    {
        return WriteReflectedObjectInternal(stage, primPath, attrPrefix, object, options, 0);
    }

    Status ReadReflectedObjectFromUsd(const UsdSceneStage        &stage,
                                      const std::string          &primPath,
                                      std::string_view            attrPrefix,
                                      const TypeInfoRT           *type,
                                      Any                        &out,
                                      const UsdReflectionOptions &options)
    {
        if (!type)
            return {Error::INVALID_INPUT, primPath, "Missing reflection type"};
        Any instance = MakeAny(type->registeredId);
        if (!instance || !instance.Data())
            return {Error::UNSUPPORTED, primPath, "Reflection type is not default constructible"};
        if (const auto status = ReadReflectedObjectInto(stage, primPath, attrPrefix, type, instance.Data(), options, 0); !status)
            return status;
        out = std::move(instance);
        return {};
    }

} // namespace sky::usd
