//
// Created on 2026/12/14.
//

#include <script/ScriptReflectionBridge.h>

#include <framework/serialization/SerializationContext.h>

#include <cstring>
#include <limits>
#include <type_traits>
#include <utility>

namespace sky::script {
namespace {

    template <typename T>
    ScriptDiagnostic MakeNarrowSigned(const TypeInfoRT *info, int64_t value, Any &out)
    {
        if (value < static_cast<int64_t>(std::numeric_limits<T>::min()) ||
            value > static_cast<int64_t>(std::numeric_limits<T>::max())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::OVERFLOW_RANGE, "signed integer value out of range");
        }
        const auto narrow = static_cast<T>(value);
        out               = Any::Create(info, &narrow);
        return out ? ScriptDiagnostic::Success()
                   : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to create signed integer value");
    }

    template <typename T>
    ScriptDiagnostic MakeNarrowUnsigned(const TypeInfoRT *info, uint64_t value, Any &out)
    {
        if (value > static_cast<uint64_t>(std::numeric_limits<T>::max())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::OVERFLOW_RANGE, "unsigned integer value out of range");
        }
        const auto narrow = static_cast<T>(value);
        out               = Any::Create(info, &narrow);
        return out ? ScriptDiagnostic::Success()
                   : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to create unsigned integer value");
    }

    bool IsSignedEnumInRange(size_t sizeBytes, int64_t value)
    {
        switch (sizeBytes) {
        case 1:
            return value >= std::numeric_limits<int8_t>::min() && value <= std::numeric_limits<int8_t>::max();
        case 2:
            return value >= std::numeric_limits<int16_t>::min() && value <= std::numeric_limits<int16_t>::max();
        case 4:
            return value >= std::numeric_limits<int32_t>::min() && value <= std::numeric_limits<int32_t>::max();
        case 8:
            return true;
        default:
            return false;
        }
    }

    bool IsUnsignedEnumInRange(size_t sizeBytes, uint64_t value)
    {
        switch (sizeBytes) {
        case 1:
            return value <= std::numeric_limits<uint8_t>::max();
        case 2:
            return value <= std::numeric_limits<uint16_t>::max();
        case 4:
            return value <= std::numeric_limits<uint32_t>::max();
        case 8:
            return true;
        default:
            return false;
        }
    }

    const TypeInfoRT *ResolveElementTypeInfo(const ContainerInfo *containerInfo)
    {
        if (containerInfo == nullptr) {
            return nullptr;
        }
        if (containerInfo->valueTypeInfo != nullptr) {
            return containerInfo->valueTypeInfo;
        }
        return ScriptReflectionBridge::FindTypeInfo(containerInfo->GetValueTypeId());
    }

    const TypeInfoRT *ResolveKeyTypeInfo(const ContainerInfo *containerInfo)
    {
        if (containerInfo == nullptr) {
            return nullptr;
        }
        if (containerInfo->keyTypeInfo != nullptr) {
            return containerInfo->keyTypeInfo;
        }
        return ScriptReflectionBridge::FindTypeInfo(containerInfo->GetKeyTypeId());
    }

    bool ShouldBorrowInPlace(const TypeInfoRT *info)
    {
        if (info == nullptr || info->staticInfo == nullptr) {
            return false;
        }
        if (info->containerInfo != nullptr) {
            return true;
        }
        if (info->staticInfo->isFundamental || info->staticInfo->isEnum || ScriptReflectionBridge::IsStringType(info)) {
            return false;
        }
        return ScriptReflectionBridge::FindTypeNode(info) != nullptr;
    }

} // namespace

    const TypeInfoRT *ScriptReflectionBridge::FindTypeInfo(const Uuid &id)
    {
        if (!static_cast<bool>(id)) {
            return nullptr;
        }
        if (const auto *node = SerializationContext::Get()->FindTypeById(id); node != nullptr && node->info != nullptr) {
            return node->info;
        }
        if (id == TypeInfo<bool>::RegisteredId()) {
            return TypeInfo<bool>::RtInfo();
        }
        if (id == TypeInfo<char>::RegisteredId()) {
            return TypeInfo<char>::RtInfo();
        }
        if (id == TypeInfo<int8_t>::RegisteredId()) {
            return TypeInfo<int8_t>::RtInfo();
        }
        if (id == TypeInfo<uint8_t>::RegisteredId()) {
            return TypeInfo<uint8_t>::RtInfo();
        }
        if (id == TypeInfo<int16_t>::RegisteredId()) {
            return TypeInfo<int16_t>::RtInfo();
        }
        if (id == TypeInfo<uint16_t>::RegisteredId()) {
            return TypeInfo<uint16_t>::RtInfo();
        }
        if (id == TypeInfo<int32_t>::RegisteredId()) {
            return TypeInfo<int32_t>::RtInfo();
        }
        if (id == TypeInfo<uint32_t>::RegisteredId()) {
            return TypeInfo<uint32_t>::RtInfo();
        }
        if (id == TypeInfo<int64_t>::RegisteredId()) {
            return TypeInfo<int64_t>::RtInfo();
        }
        if (id == TypeInfo<uint64_t>::RegisteredId()) {
            return TypeInfo<uint64_t>::RtInfo();
        }
        if (id == TypeInfo<float>::RegisteredId()) {
            return TypeInfo<float>::RtInfo();
        }
        if (id == TypeInfo<double>::RegisteredId()) {
            return TypeInfo<double>::RtInfo();
        }
        if (id == TypeInfo<std::string>::RegisteredId()) {
            return TypeInfo<std::string>::RtInfo();
        }
        return nullptr;
    }

    const TypeNode *ScriptReflectionBridge::FindTypeNode(std::string_view name)
    {
        return SerializationContext::Get()->FindType(name);
    }

    const TypeNode *ScriptReflectionBridge::FindTypeNode(const TypeInfoRT *info)
    {
        if (info == nullptr) {
            return nullptr;
        }
        return SerializationContext::Get()->FindTypeById(info->registeredId);
    }

    const TypeNode *ScriptReflectionBridge::FindTypeNodeById(const Uuid &id)
    {
        return SerializationContext::Get()->FindTypeById(id);
    }

    std::vector<std::string> ScriptReflectionBridge::GetAllTypeNames()
    {
        const auto              &all = SerializationContext::Get()->GetAllTypes();
        std::vector<std::string> result;
        result.reserve(all.size());
        for (const auto &entry : all) {
            result.emplace_back(entry.first);
        }
        return result;
    }

    bool ScriptReflectionBridge::IsStringType(const TypeInfoRT *info)
    {
        return detail::SameTypeInfo(info, TypeInfo<std::string>::RtInfo());
    }

    bool ScriptReflectionBridge::IsUnsignedInteger(const TypeInfoRT *info)
    {
        if (info == nullptr || info->staticInfo == nullptr) {
            return false;
        }
        const auto kind = info->staticInfo->primitiveKind;
        return kind == PrimitiveKind::UINT8 || kind == PrimitiveKind::UINT16 || kind == PrimitiveKind::UINT32 ||
               kind == PrimitiveKind::UINT64 || (kind == PrimitiveKind::CHAR && !std::is_signed_v<char>);
    }

    bool ScriptReflectionBridge::IsSignedInteger(const TypeInfoRT *info)
    {
        if (info == nullptr || info->staticInfo == nullptr) {
            return false;
        }
        const auto kind = info->staticInfo->primitiveKind;
        return kind == PrimitiveKind::INT8 || kind == PrimitiveKind::INT16 || kind == PrimitiveKind::INT32 ||
               kind == PrimitiveKind::INT64 || (kind == PrimitiveKind::CHAR && std::is_signed_v<char>);
    }

    bool ScriptReflectionBridge::IsFloatingPoint(const TypeInfoRT *info)
    {
        if (info == nullptr || info->staticInfo == nullptr) {
            return false;
        }
        const auto kind = info->staticInfo->primitiveKind;
        return kind == PrimitiveKind::FLOAT || kind == PrimitiveKind::DOUBLE;
    }

    ScriptDiagnostic ScriptReflectionBridge::ReadBool(const TypeInfoRT *info, const void *data, bool &out)
    {
        if (info == nullptr || info->staticInfo == nullptr || data == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "null type info or data");
        }
        if (info->staticInfo->primitiveKind != PrimitiveKind::BOOL) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "expected bool type");
        }
        out = *static_cast<const bool *>(data);
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::ReadInt64(const TypeInfoRT *info, const void *data, int64_t &out)
    {
        if (info == nullptr || info->staticInfo == nullptr || data == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "null type info or data");
        }
        if (info->staticInfo->isEnum) {
            if (info->readEnum == nullptr) {
                return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "enum reader unavailable");
            }
            int64_t  signedVal   = 0;
            uint64_t unsignedVal = 0;
            if (!info->readEnum(data, signedVal, unsignedVal)) {
                return ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to read enum value");
            }
            if (!info->staticInfo->isSigned &&
                unsignedVal > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
                return ScriptDiagnostic::Error(ScriptErrorCode::OVERFLOW_RANGE, "unsigned enum exceeds int64 range");
            }
            out = info->staticInfo->isSigned ? signedVal : static_cast<int64_t>(unsignedVal);
            return ScriptDiagnostic::Success();
        }
        switch (info->staticInfo->primitiveKind) {
        case PrimitiveKind::CHAR:
            out = static_cast<int64_t>(*static_cast<const char *>(data));
            return ScriptDiagnostic::Success();
        case PrimitiveKind::INT8:
            out = static_cast<int64_t>(*static_cast<const int8_t *>(data));
            return ScriptDiagnostic::Success();
        case PrimitiveKind::INT16:
            out = static_cast<int64_t>(*static_cast<const int16_t *>(data));
            return ScriptDiagnostic::Success();
        case PrimitiveKind::INT32:
            out = static_cast<int64_t>(*static_cast<const int32_t *>(data));
            return ScriptDiagnostic::Success();
        case PrimitiveKind::INT64:
            out = *static_cast<const int64_t *>(data);
            return ScriptDiagnostic::Success();
        case PrimitiveKind::UINT8:
            out = static_cast<int64_t>(*static_cast<const uint8_t *>(data));
            return ScriptDiagnostic::Success();
        case PrimitiveKind::UINT16:
            out = static_cast<int64_t>(*static_cast<const uint16_t *>(data));
            return ScriptDiagnostic::Success();
        case PrimitiveKind::UINT32:
            out = static_cast<int64_t>(*static_cast<const uint32_t *>(data));
            return ScriptDiagnostic::Success();
        case PrimitiveKind::UINT64: {
            const auto value = *static_cast<const uint64_t *>(data);
            if (value > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
                return ScriptDiagnostic::Error(ScriptErrorCode::OVERFLOW_RANGE, "uint64 exceeds int64 range");
            }
            out = static_cast<int64_t>(value);
            return ScriptDiagnostic::Success();
        }
        default:
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "expected integer or enum type");
        }
    }

    ScriptDiagnostic ScriptReflectionBridge::ReadUint64(const TypeInfoRT *info, const void *data, uint64_t &out)
    {
        if (info == nullptr || info->staticInfo == nullptr || data == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "null type info or data");
        }
        if (info->staticInfo->isEnum) {
            if (info->readEnum == nullptr) {
                return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "enum reader unavailable");
            }
            int64_t  signedVal   = 0;
            uint64_t unsignedVal = 0;
            if (!info->readEnum(data, signedVal, unsignedVal)) {
                return ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to read enum value");
            }
            if (info->staticInfo->isSigned && signedVal < 0) {
                return ScriptDiagnostic::Error(ScriptErrorCode::OVERFLOW_RANGE, "negative enum cannot convert to uint64");
            }
            out = info->staticInfo->isSigned ? static_cast<uint64_t>(signedVal) : unsignedVal;
            return ScriptDiagnostic::Success();
        }
        switch (info->staticInfo->primitiveKind) {
        case PrimitiveKind::UINT8:
            out = static_cast<uint64_t>(*static_cast<const uint8_t *>(data));
            return ScriptDiagnostic::Success();
        case PrimitiveKind::UINT16:
            out = static_cast<uint64_t>(*static_cast<const uint16_t *>(data));
            return ScriptDiagnostic::Success();
        case PrimitiveKind::UINT32:
            out = static_cast<uint64_t>(*static_cast<const uint32_t *>(data));
            return ScriptDiagnostic::Success();
        case PrimitiveKind::UINT64:
            out = *static_cast<const uint64_t *>(data);
            return ScriptDiagnostic::Success();
        case PrimitiveKind::CHAR:
        case PrimitiveKind::INT8:
        case PrimitiveKind::INT16:
        case PrimitiveKind::INT32:
        case PrimitiveKind::INT64: {
            int64_t    signedVal = 0;
            const auto diag      = ReadInt64(info, data, signedVal);
            if (!diag) {
                return diag;
            }
            if (signedVal < 0) {
                return ScriptDiagnostic::Error(ScriptErrorCode::OVERFLOW_RANGE, "negative integer cannot convert to uint64");
            }
            out = static_cast<uint64_t>(signedVal);
            return ScriptDiagnostic::Success();
        }
        default:
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "expected integer or enum type");
        }
    }

    ScriptDiagnostic ScriptReflectionBridge::ReadDouble(const TypeInfoRT *info, const void *data, double &out)
    {
        if (info == nullptr || info->staticInfo == nullptr || data == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "null type info or data");
        }
        switch (info->staticInfo->primitiveKind) {
        case PrimitiveKind::FLOAT:
            out = static_cast<double>(*static_cast<const float *>(data));
            return ScriptDiagnostic::Success();
        case PrimitiveKind::DOUBLE:
            out = *static_cast<const double *>(data);
            return ScriptDiagnostic::Success();
        default:
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "expected floating point type");
        }
    }

    ScriptDiagnostic ScriptReflectionBridge::ReadString(const TypeInfoRT *info, const void *data, std::string &out)
    {
        if (info == nullptr || data == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "null type info or data");
        }
        if (!IsStringType(info)) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "expected string type");
        }
        out = *static_cast<const std::string *>(data);
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::MakeBool(const TypeInfoRT *info, bool value, Any &out)
    {
        if (info == nullptr || info->staticInfo == nullptr || info->staticInfo->primitiveKind != PrimitiveKind::BOOL) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "expected bool target type");
        }
        out = Any::Create(info, &value);
        return out ? ScriptDiagnostic::Success()
                   : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to create bool value");
    }

    ScriptDiagnostic ScriptReflectionBridge::MakeInt64(const TypeInfoRT *info, int64_t value, Any &out)
    {
        if (info == nullptr || info->staticInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "null target type info");
        }
        if (info->staticInfo->isEnum) {
            if (info->staticInfo->isSigned) {
                if (!IsSignedEnumInRange(info->staticInfo->size, value)) {
                    return ScriptDiagnostic::Error(ScriptErrorCode::OVERFLOW_RANGE, "signed enum value out of range");
                }
            } else {
                if (value < 0 || !IsUnsignedEnumInRange(info->staticInfo->size, static_cast<uint64_t>(value))) {
                    return ScriptDiagnostic::Error(ScriptErrorCode::OVERFLOW_RANGE, "unsigned enum value out of range");
                }
            }
            out = Any::CreateEnum(info, value);
            return out ? ScriptDiagnostic::Success()
                       : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to create enum value");
        }
        switch (info->staticInfo->primitiveKind) {
        case PrimitiveKind::CHAR:
            return MakeNarrowSigned<char>(info, value, out);
        case PrimitiveKind::INT8:
            return MakeNarrowSigned<int8_t>(info, value, out);
        case PrimitiveKind::INT16:
            return MakeNarrowSigned<int16_t>(info, value, out);
        case PrimitiveKind::INT32:
            return MakeNarrowSigned<int32_t>(info, value, out);
        case PrimitiveKind::INT64:
            out = Any::Create(info, &value);
            return out ? ScriptDiagnostic::Success()
                       : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to create int64 value");
        case PrimitiveKind::UINT8:
        case PrimitiveKind::UINT16:
        case PrimitiveKind::UINT32:
        case PrimitiveKind::UINT64:
            if (value < 0) {
                return ScriptDiagnostic::Error(ScriptErrorCode::OVERFLOW_RANGE, "negative value for unsigned target type");
            }
            return MakeUint64(info, static_cast<uint64_t>(value), out);
        default:
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "target type is not integer or enum");
        }
    }

    ScriptDiagnostic ScriptReflectionBridge::MakeUint64(const TypeInfoRT *info, uint64_t value, Any &out)
    {
        if (info == nullptr || info->staticInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "null target type info");
        }
        if (info->staticInfo->isEnum) {
            if (info->staticInfo->isSigned) {
                if (value > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ||
                    !IsSignedEnumInRange(info->staticInfo->size, static_cast<int64_t>(value))) {
                    return ScriptDiagnostic::Error(ScriptErrorCode::OVERFLOW_RANGE, "enum value exceeds signed range");
                }
            } else if (!IsUnsignedEnumInRange(info->staticInfo->size, value)) {
                return ScriptDiagnostic::Error(ScriptErrorCode::OVERFLOW_RANGE, "unsigned enum value out of range");
            }
            out = Any::CreateEnum(info, static_cast<int64_t>(value));
            return out ? ScriptDiagnostic::Success()
                       : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to create enum value");
        }
        switch (info->staticInfo->primitiveKind) {
        case PrimitiveKind::UINT8:
            return MakeNarrowUnsigned<uint8_t>(info, value, out);
        case PrimitiveKind::UINT16:
            return MakeNarrowUnsigned<uint16_t>(info, value, out);
        case PrimitiveKind::UINT32:
            return MakeNarrowUnsigned<uint32_t>(info, value, out);
        case PrimitiveKind::UINT64:
            out = Any::Create(info, &value);
            return out ? ScriptDiagnostic::Success()
                       : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to create uint64 value");
        case PrimitiveKind::CHAR:
        case PrimitiveKind::INT8:
        case PrimitiveKind::INT16:
        case PrimitiveKind::INT32:
        case PrimitiveKind::INT64:
            if (value > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
                return ScriptDiagnostic::Error(ScriptErrorCode::OVERFLOW_RANGE, "unsigned value exceeds signed target range");
            }
            return MakeInt64(info, static_cast<int64_t>(value), out);
        default:
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "target type is not integer or enum");
        }
    }

    ScriptDiagnostic ScriptReflectionBridge::MakeDouble(const TypeInfoRT *info, double value, Any &out)
    {
        if (info == nullptr || info->staticInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "null target type info");
        }
        if (info->staticInfo->primitiveKind == PrimitiveKind::FLOAT) {
            const auto narrow = static_cast<float>(value);
            out               = Any::Create(info, &narrow);
            return out ? ScriptDiagnostic::Success()
                       : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to create float value");
        }
        if (info->staticInfo->primitiveKind == PrimitiveKind::DOUBLE) {
            out = Any::Create(info, &value);
            return out ? ScriptDiagnostic::Success()
                       : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to create double value");
        }
        return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "target type is not floating point");
    }

    ScriptDiagnostic ScriptReflectionBridge::MakeString(const TypeInfoRT *info, std::string_view value, Any &out)
    {
        if (!IsStringType(info)) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "target type is not string");
        }
        const std::string owned(value);
        out = Any::Create(info, &owned);
        return out ? ScriptDiagnostic::Success()
                   : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to create string value");
    }

    ScriptDiagnostic ScriptReflectionBridge::Construct(const TypeNode &node, std::span<const Any> args, ScriptObject &out)
    {
        if (node.info == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "type node has null type info");
        }
        std::vector<Any> mutableArgs;
        mutableArgs.reserve(args.size());
        for (const auto &arg : args) {
            mutableArgs.push_back(arg);
        }

        for (const auto &ctr : node.constructList) {
            if (ctr.argsNum != mutableArgs.size() || ctr.constructFn == nullptr) {
                continue;
            }
            if (ctr.checkFn != nullptr && !ctr.checkFn(mutableArgs.data())) {
                continue;
            }
            Any constructed = ctr.constructFn(mutableArgs.data());
            if (constructed) {
                out = ScriptObject::FromOwned(std::move(constructed));
                return ScriptDiagnostic::Success();
            }
        }
        return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT,
                                       "no matching constructor for '" + std::string(node.info->name) + "'");
    }

    ScriptDiagnostic ScriptReflectionBridge::GetMember(const ScriptObject &owner, std::string_view memberName, ScriptObject &out)
    {
        if (!owner.IsValid()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "owner object is invalid");
        }
        const auto *node = FindTypeNode(owner.Info());
        if (node == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "owner type is not registered");
        }
        const auto iter = node->members.find(memberName);
        if (iter == node->members.end()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::MEMBER_NOT_FOUND,
                                           "member '" + std::string(memberName) + "' not found");
        }
        const auto &member = iter->second;

        // Direct composite/container fields bind in-place so nested mutations update the owner.
        if (member.addressFn != nullptr && ShouldBorrowInPlace(member.info)) {
            if (owner.IsMutable() && !member.isConst) {
                void *addr = member.addressFn(owner.MutableData());
                if (addr != nullptr) {
                    out = ScriptObject::BorrowMutable(addr, member.info, owner.Anchor());
                    return ScriptDiagnostic::Success();
                }
            } else {
                const void *addr = member.addressFn(const_cast<void *>(owner.ConstData()));
                if (addr != nullptr) {
                    out = ScriptObject::BorrowConst(addr, member.info, owner.Anchor());
                    return ScriptDiagnostic::Success();
                }
            }
        }

        if (member.getterConstFn != nullptr) {
            Any value = member.getterConstFn(owner.ConstData());
            if (!value) {
                return ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "member getter returned empty value");
            }
            out = ScriptObject::FromOwned(std::move(value));
            return ScriptDiagnostic::Success();
        }
        if (member.getterFn != nullptr && owner.IsMutable()) {
            Any value = member.getterFn(owner.MutableData());
            if (!value) {
                return ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "member getter returned empty value");
            }
            out = ScriptObject::FromOwned(std::move(value));
            return ScriptDiagnostic::Success();
        }
        return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "member has no accessible getter");
    }

    ScriptDiagnostic ScriptReflectionBridge::SetMember(ScriptObject &owner, std::string_view memberName, const Any &value)
    {
        if (!owner.IsValid()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "owner object is invalid");
        }
        if (!owner.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "cannot modify member on const object");
        }
        const auto *node = FindTypeNode(owner.Info());
        if (node == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "owner type is not registered");
        }
        const auto iter = node->members.find(memberName);
        if (iter == node->members.end()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::MEMBER_NOT_FOUND,
                                           "member '" + std::string(memberName) + "' not found");
        }
        const auto &member = iter->second;
        // Getter/setter bindings whose getter returns const T& set isConst while still providing setterFn.
        if (member.setterFn == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY,
                                           "member '" + std::string(memberName) + "' is read-only");
        }
        if (!value || !detail::SameTypeInfo(value.Info(), member.info)) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "member value type mismatch");
        }
        if (!member.setterFn(owner.MutableData(), value.Data())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "member setter rejected value");
        }
        if (member.valueChangedFn != nullptr) {
            member.valueChangedFn(owner.MutableData());
        }
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::InvokeFunction(ScriptObject        &owner,
                                                            std::string_view     funcName,
                                                            std::span<const Any> args,
                                                            Any                 &outResult)
    {
        if (!owner.IsValid()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "owner object is invalid");
        }
        const auto *node = FindTypeNode(owner.Info());
        if (node == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "owner type is not registered");
        }
        const auto iter = node->functions.find(funcName);
        if (iter == node->functions.end()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::FUNCTION_NOT_FOUND,
                                           "function '" + std::string(funcName) + "' not found");
        }
        const auto &fn = iter->second;
        if (owner.IsConst() && !fn.isConst) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY,
                                           "cannot invoke non-const function on const object");
        }
        if (fn.memberFun == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "function target is null");
        }
        if (args.size() != fn.argsNum) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "function argument count mismatch");
        }

        std::vector<Any> mutableArgs;
        mutableArgs.reserve(args.size());
        for (const auto &arg : args) {
            mutableArgs.push_back(arg);
        }
        if (fn.checkFn != nullptr && !fn.checkFn(mutableArgs.data())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "function argument type mismatch");
        }

        void *targetPtr = owner.IsMutable() ? owner.MutableData() : const_cast<void *>(owner.ConstData());
        outResult       = fn.memberFun(targetPtr, mutableArgs.data());
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::AssignElement(const TypeInfoRT *elementInfo, void *dstSlot, const Any &value)
    {
        if (elementInfo == nullptr || elementInfo->staticInfo == nullptr || dstSlot == nullptr || !value) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "invalid element assignment target or value");
        }
        if (!detail::SameTypeInfo(elementInfo, value.Info())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "element type mismatch");
        }
        if (elementInfo->copyAssign != nullptr) {
            elementInfo->copyAssign(value.Data(), dstSlot);
            return ScriptDiagnostic::Success();
        }
        if (elementInfo->copy != nullptr) {
            if (elementInfo->destructor != nullptr) {
                elementInfo->destructor(dstSlot);
            }
            elementInfo->copy(value.Data(), dstSlot);
            return ScriptDiagnostic::Success();
        }
        if (elementInfo->staticInfo->isTrivial && elementInfo->staticInfo->size > 0) {
            std::memcpy(dstSlot, value.Data(), elementInfo->staticInfo->size);
            return ScriptDiagnostic::Success();
        }
        return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "element type is not assignable");
    }

    ScriptDiagnostic ScriptReflectionBridge::ObjectEquals(const ScriptObject &lhs, const ScriptObject &rhs, bool &outEqual)
    {
        if (!lhs.IsValid() || !rhs.IsValid()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "cannot compare invalid script objects");
        }
        if (!detail::SameTypeInfo(lhs.Info(), rhs.Info())) {
            outEqual = false;
            return ScriptDiagnostic::Success();
        }
        outEqual = Any::EqualsRaw(lhs.Info(), lhs.ConstData(), rhs.ConstData());
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::SequenceLength(const ScriptObject &seq, size_t &outCount)
    {
        if (!seq.IsValid() || seq.Info()->containerInfo == nullptr || seq.Info()->containerInfo->sequenceView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a sequence container");
        }
        outCount = seq.Info()->containerInfo->sequenceView->Count(seq.ConstData());
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::SequenceGet(const ScriptObject &seq, size_t index, Any &outValue)
    {
        if (!seq.IsValid() || seq.Info()->containerInfo == nullptr || seq.Info()->containerInfo->sequenceView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a sequence container");
        }
        const auto *containerInfo = seq.Info()->containerInfo;
        const auto *view          = containerInfo->sequenceView;
        if (index >= view->Count(seq.ConstData())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::OUT_OF_RANGE, "sequence index out of range");
        }
        const auto *elemInfo = ResolveElementTypeInfo(containerInfo);
        if (elemInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown sequence element type");
        }
        const void *elemPtr = view->GetConstByIndex(seq.ConstData(), index);
        outValue            = Any::Create(elemInfo, elemPtr);
        return outValue ? ScriptDiagnostic::Success()
                        : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to copy sequence element");
    }

    ScriptDiagnostic ScriptReflectionBridge::SequenceSet(ScriptObject &seq, size_t index, const Any &value)
    {
        if (!seq.IsValid() || seq.Info()->containerInfo == nullptr || seq.Info()->containerInfo->sequenceView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a sequence container");
        }
        if (!seq.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "sequence is read-only");
        }
        const auto *containerInfo = seq.Info()->containerInfo;
        auto       *view          = containerInfo->sequenceView;
        if (index >= view->Count(seq.ConstData())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::OUT_OF_RANGE, "sequence index out of range");
        }
        const auto *elemInfo = ResolveElementTypeInfo(containerInfo);
        if (elemInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown sequence element type");
        }
        void *slot = view->GetByIndex(seq.MutableData(), index);
        return AssignElement(elemInfo, slot, value);
    }

    ScriptDiagnostic ScriptReflectionBridge::SequenceAppend(ScriptObject &seq, const Any &value)
    {
        if (!seq.IsValid() || seq.Info()->containerInfo == nullptr || seq.Info()->containerInfo->sequenceView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a sequence container");
        }
        if (!seq.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "sequence is read-only");
        }
        const auto *containerInfo = seq.Info()->containerInfo;
        auto       *view          = containerInfo->sequenceView;
        const auto *elemInfo      = ResolveElementTypeInfo(containerInfo);
        if (elemInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown sequence element type");
        }
        if (!value || !detail::SameTypeInfo(elemInfo, value.Info())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "sequence element type mismatch");
        }
        void *slot = view->Emplace(seq.MutableData());
        if (slot == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "sequence element is not default-constructible");
        }
        const auto diag = AssignElement(elemInfo, slot, value);
        if (!diag) {
            view->EraseByIndex(seq.MutableData(), view->Count(seq.ConstData()) - 1);
        }
        return diag;
    }

    ScriptDiagnostic ScriptReflectionBridge::SequenceErase(ScriptObject &seq, size_t index)
    {
        if (!seq.IsValid() || seq.Info()->containerInfo == nullptr || seq.Info()->containerInfo->sequenceView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a sequence container");
        }
        if (!seq.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "sequence is read-only");
        }
        auto *view = seq.Info()->containerInfo->sequenceView;
        if (index >= view->Count(seq.ConstData())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::OUT_OF_RANGE, "sequence index out of range");
        }
        view->EraseByIndex(seq.MutableData(), index);
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::SequenceClear(ScriptObject &seq)
    {
        if (!seq.IsValid() || seq.Info()->containerInfo == nullptr || seq.Info()->containerInfo->sequenceView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a sequence container");
        }
        if (!seq.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "sequence is read-only");
        }
        seq.Info()->containerInfo->sequenceView->Clear(seq.MutableData());
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::SequenceContains(const ScriptObject &seq, const Any &value, bool &outFound)
    {
        if (!seq.IsValid() || seq.Info()->containerInfo == nullptr || seq.Info()->containerInfo->sequenceView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a sequence container");
        }
        const auto *containerInfo = seq.Info()->containerInfo;
        const auto *elemInfo      = ResolveElementTypeInfo(containerInfo);
        if (elemInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown sequence element type");
        }
        if (!value || !detail::SameTypeInfo(elemInfo, value.Info())) {
            outFound = false;
            return ScriptDiagnostic::Success();
        }
        const auto *view  = containerInfo->sequenceView;
        const auto  count = view->Count(seq.ConstData());
        outFound          = false;
        for (size_t i = 0; i < count; ++i) {
            if (Any::EqualsRaw(elemInfo, view->GetConstByIndex(seq.ConstData(), i), value.Data())) {
                outFound = true;
                break;
            }
        }
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::SequenceReplaceAll(ScriptObject &seq, std::span<const Any> values)
    {
        if (!seq.IsValid() || seq.Info()->containerInfo == nullptr || seq.Info()->containerInfo->sequenceView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a sequence container");
        }
        if (!seq.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "sequence is read-only");
        }
        const auto *containerInfo = seq.Info()->containerInfo;
        const auto *elemInfo      = ResolveElementTypeInfo(containerInfo);
        if (elemInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown sequence element type");
        }
        for (const auto &item : values) {
            if (!item || !detail::SameTypeInfo(elemInfo, item.Info())) {
                return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "sequence element type mismatch");
            }
        }
        if (!values.empty() && elemInfo->placeFunc == nullptr &&
            (elemInfo->staticInfo == nullptr || !elemInfo->staticInfo->isTrivial)) {
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "sequence element is not default-constructible");
        }
        auto *view = containerInfo->sequenceView;
        view->Clear(seq.MutableData());
        view->Reserve(seq.MutableData(), values.size());
        for (const auto &item : values) {
            void *slot = view->Emplace(seq.MutableData());
            if (slot == nullptr) {
                return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "sequence element is not default-constructible");
            }
            const auto diag = AssignElement(elemInfo, slot, item);
            if (!diag) {
                return diag;
            }
        }
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::FixedArrayLength(const ScriptObject &arr, size_t &outCount)
    {
        if (!arr.IsValid() || arr.Info()->containerInfo == nullptr || arr.Info()->containerInfo->fixedArrayView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a fixed array");
        }
        outCount = arr.Info()->containerInfo->fixedArrayView->Count();
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::FixedArrayGet(const ScriptObject &arr, size_t index, Any &outValue)
    {
        if (!arr.IsValid() || arr.Info()->containerInfo == nullptr || arr.Info()->containerInfo->fixedArrayView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a fixed array");
        }
        const auto *containerInfo = arr.Info()->containerInfo;
        const auto *view          = containerInfo->fixedArrayView;
        if (index >= view->Count()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::OUT_OF_RANGE, "fixed array index out of range");
        }
        const auto *elemInfo = ResolveElementTypeInfo(containerInfo);
        if (elemInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown fixed array element type");
        }
        outValue = Any::Create(elemInfo, view->GetConstByIndex(arr.ConstData(), index));
        return outValue ? ScriptDiagnostic::Success()
                        : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to copy fixed array element");
    }

    ScriptDiagnostic ScriptReflectionBridge::FixedArraySet(ScriptObject &arr, size_t index, const Any &value)
    {
        if (!arr.IsValid() || arr.Info()->containerInfo == nullptr || arr.Info()->containerInfo->fixedArrayView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a fixed array");
        }
        if (!arr.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "fixed array is read-only");
        }
        const auto *containerInfo = arr.Info()->containerInfo;
        auto       *view          = containerInfo->fixedArrayView;
        if (index >= view->Count()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::OUT_OF_RANGE, "fixed array index out of range");
        }
        const auto *elemInfo = ResolveElementTypeInfo(containerInfo);
        if (elemInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown fixed array element type");
        }
        return AssignElement(elemInfo, view->GetByIndex(arr.MutableData(), index), value);
    }

    ScriptDiagnostic ScriptReflectionBridge::FixedArrayContains(const ScriptObject &arr, const Any &value, bool &outFound)
    {
        if (!arr.IsValid() || arr.Info()->containerInfo == nullptr || arr.Info()->containerInfo->fixedArrayView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a fixed array");
        }
        const auto *containerInfo = arr.Info()->containerInfo;
        const auto *elemInfo      = ResolveElementTypeInfo(containerInfo);
        if (elemInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown fixed array element type");
        }
        if (!value || !detail::SameTypeInfo(elemInfo, value.Info())) {
            outFound = false;
            return ScriptDiagnostic::Success();
        }
        const auto *view  = containerInfo->fixedArrayView;
        const auto  count = view->Count();
        outFound          = false;
        for (size_t i = 0; i < count; ++i) {
            if (Any::EqualsRaw(elemInfo, view->GetConstByIndex(arr.ConstData(), i), value.Data())) {
                outFound = true;
                break;
            }
        }
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::FixedArrayReplaceAll(ScriptObject &arr, std::span<const Any> values)
    {
        if (!arr.IsValid() || arr.Info()->containerInfo == nullptr || arr.Info()->containerInfo->fixedArrayView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not a fixed array");
        }
        if (!arr.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "fixed array is read-only");
        }
        const auto *containerInfo = arr.Info()->containerInfo;
        auto       *view          = containerInfo->fixedArrayView;
        if (values.size() != view->Count()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "fixed array length mismatch");
        }
        const auto *elemInfo = ResolveElementTypeInfo(containerInfo);
        if (elemInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown fixed array element type");
        }
        for (const auto &item : values) {
            if (!item || !detail::SameTypeInfo(elemInfo, item.Info())) {
                return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "fixed array element type mismatch");
            }
        }
        for (size_t i = 0; i < values.size(); ++i) {
            const auto diag = AssignElement(elemInfo, view->GetByIndex(arr.MutableData(), i), values[i]);
            if (!diag) {
                return diag;
            }
        }
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::OptionalHasValue(const ScriptObject &opt, bool &outHasValue)
    {
        if (!opt.IsValid() || opt.Info()->containerInfo == nullptr || opt.Info()->containerInfo->optionalView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an optional");
        }
        outHasValue = opt.Info()->containerInfo->optionalView->HasValue(opt.ConstData());
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::OptionalGet(const ScriptObject &opt, Any &outValue)
    {
        if (!opt.IsValid() || opt.Info()->containerInfo == nullptr || opt.Info()->containerInfo->optionalView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an optional");
        }
        const auto *containerInfo = opt.Info()->containerInfo;
        const auto *view          = containerInfo->optionalView;
        if (!view->HasValue(opt.ConstData())) {
            outValue = Any();
            return ScriptDiagnostic::Success();
        }
        const auto *elemInfo = ResolveElementTypeInfo(containerInfo);
        if (elemInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown optional value type");
        }
        outValue = Any::Create(elemInfo, view->GetConstValue(opt.ConstData()));
        return outValue ? ScriptDiagnostic::Success()
                        : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to copy optional value");
    }

    ScriptDiagnostic ScriptReflectionBridge::OptionalSet(ScriptObject &opt, const Any &value)
    {
        if (!opt.IsValid() || opt.Info()->containerInfo == nullptr || opt.Info()->containerInfo->optionalView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an optional");
        }
        if (!opt.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "optional is read-only");
        }
        const auto *containerInfo = opt.Info()->containerInfo;
        auto       *view          = containerInfo->optionalView;
        const auto *elemInfo      = ResolveElementTypeInfo(containerInfo);
        if (elemInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown optional value type");
        }
        if (!value || !detail::SameTypeInfo(elemInfo, value.Info())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "optional value type mismatch");
        }
        const bool hadValue = view->HasValue(opt.ConstData());
        void      *slot     = hadValue ? view->GetValue(opt.MutableData()) : view->EmplaceDefault(opt.MutableData());
        if (slot == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "optional value is not default-constructible");
        }
        const auto diag = AssignElement(elemInfo, slot, value);
        if (!diag && !hadValue) {
            view->Reset(opt.MutableData());
        }
        return diag;
    }

    ScriptDiagnostic ScriptReflectionBridge::OptionalReset(ScriptObject &opt)
    {
        if (!opt.IsValid() || opt.Info()->containerInfo == nullptr || opt.Info()->containerInfo->optionalView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an optional");
        }
        if (!opt.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "optional is read-only");
        }
        opt.Info()->containerInfo->optionalView->Reset(opt.MutableData());
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::AssociativeCount(const ScriptObject &assoc, size_t &outCount)
    {
        if (!assoc.IsValid() || assoc.Info()->containerInfo == nullptr ||
            assoc.Info()->containerInfo->associativeView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an associative container");
        }
        outCount = assoc.Info()->containerInfo->associativeView->Count(assoc.ConstData());
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::AssociativeContains(const ScriptObject &assoc, const Any &key, bool &outFound)
    {
        if (!assoc.IsValid() || assoc.Info()->containerInfo == nullptr ||
            assoc.Info()->containerInfo->associativeView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an associative container");
        }
        const auto *containerInfo = assoc.Info()->containerInfo;
        const auto *keyInfo       = ResolveKeyTypeInfo(containerInfo);
        if (keyInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown associative key type");
        }
        if (!key || !detail::SameTypeInfo(keyInfo, key.Info())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "associative key type mismatch");
        }
        outFound = containerInfo->associativeView->FindConst(assoc.ConstData(), key.Data()) != nullptr;
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::AssociativeGet(const ScriptObject &assoc, const Any &key, Any &outValue)
    {
        if (!assoc.IsValid() || assoc.Info()->containerInfo == nullptr ||
            assoc.Info()->containerInfo->associativeView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an associative container");
        }
        const auto *containerInfo = assoc.Info()->containerInfo;
        const auto *view          = containerInfo->associativeView;
        const auto *keyInfo       = ResolveKeyTypeInfo(containerInfo);
        const auto *valInfo       = ResolveElementTypeInfo(containerInfo);
        if (keyInfo == nullptr || (view->IsMap() && valInfo == nullptr)) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown associative key or value type");
        }
        if (!key || !detail::SameTypeInfo(keyInfo, key.Info())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "associative key type mismatch");
        }
        const void *found = view->FindConst(assoc.ConstData(), key.Data());
        if (found == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::OUT_OF_RANGE, "key not found");
        }
        const auto *targetInfo = view->IsMap() ? valInfo : keyInfo;
        outValue               = Any::Create(targetInfo, found);
        return outValue ? ScriptDiagnostic::Success()
                        : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to copy associative entry");
    }

    ScriptDiagnostic ScriptReflectionBridge::AssociativeSet(ScriptObject &assoc, const Any &key, const Any &value)
    {
        if (!assoc.IsValid() || assoc.Info()->containerInfo == nullptr ||
            assoc.Info()->containerInfo->associativeView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an associative container");
        }
        if (!assoc.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "associative container is read-only");
        }
        const auto *containerInfo = assoc.Info()->containerInfo;
        auto       *view          = containerInfo->associativeView;
        const auto *keyInfo       = ResolveKeyTypeInfo(containerInfo);
        const auto *valInfo       = ResolveElementTypeInfo(containerInfo);
        if (keyInfo == nullptr || (view->IsMap() && valInfo == nullptr)) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown associative key or value type");
        }
        if (!key || !detail::SameTypeInfo(keyInfo, key.Info())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "associative key type mismatch");
        }
        if (!view->IsMap()) {
            return view->InsertKey(assoc.MutableData(), key.Data())
                       ? ScriptDiagnostic::Success()
                       : ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "failed to insert key into set");
        }
        if (!value || !detail::SameTypeInfo(valInfo, value.Info())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "associative value type mismatch");
        }
        const bool existed = view->FindConst(assoc.ConstData(), key.Data()) != nullptr;
        void      *slot    = existed ? view->Find(assoc.MutableData(), key.Data())
                                     : view->EmplaceDefault(assoc.MutableData(), key.Data());
        if (slot == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "map value is not default-constructible");
        }
        const auto diag = AssignElement(valInfo, slot, value);
        if (!diag && !existed) {
            view->Erase(assoc.MutableData(), key.Data());
        }
        return diag;
    }

    ScriptDiagnostic ScriptReflectionBridge::AssociativeErase(ScriptObject &assoc, const Any &key, bool &outErased)
    {
        if (!assoc.IsValid() || assoc.Info()->containerInfo == nullptr ||
            assoc.Info()->containerInfo->associativeView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an associative container");
        }
        if (!assoc.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "associative container is read-only");
        }
        const auto *containerInfo = assoc.Info()->containerInfo;
        const auto *keyInfo       = ResolveKeyTypeInfo(containerInfo);
        if (keyInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown associative key type");
        }
        if (!key || !detail::SameTypeInfo(keyInfo, key.Info())) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "associative key type mismatch");
        }
        outErased = containerInfo->associativeView->Erase(assoc.MutableData(), key.Data());
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::AssociativeClear(ScriptObject &assoc)
    {
        if (!assoc.IsValid() || assoc.Info()->containerInfo == nullptr ||
            assoc.Info()->containerInfo->associativeView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an associative container");
        }
        if (!assoc.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "associative container is read-only");
        }
        assoc.Info()->containerInfo->associativeView->Clear(assoc.MutableData());
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic ScriptReflectionBridge::AssociativeKeys(const ScriptObject &assoc, std::vector<Any> &outKeys)
    {
        if (!assoc.IsValid() || assoc.Info()->containerInfo == nullptr ||
            assoc.Info()->containerInfo->associativeView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an associative container");
        }
        const auto *containerInfo = assoc.Info()->containerInfo;
        const auto *keyInfo       = ResolveKeyTypeInfo(containerInfo);
        if (keyInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown associative key type");
        }
        struct CollectCtx {
            const TypeInfoRT *keyInfo;
            std::vector<Any> *keys;
            bool              ok = true;
        };
        outKeys.clear();
        outKeys.reserve(containerInfo->associativeView->Count(assoc.ConstData()));
        CollectCtx ctx{keyInfo, &outKeys, true};
        containerInfo->associativeView->ForEachConst(
            assoc.ConstData(),
            [](const void *keyPtr, const void *, void *user) {
                auto *c = static_cast<CollectCtx *>(user);
                if (!c->ok) {
                    return;
                }
                Any copied = Any::Create(c->keyInfo, keyPtr);
                if (!copied) {
                    c->ok = false;
                    return;
                }
                c->keys->push_back(std::move(copied));
            },
            &ctx);
        return ctx.ok ? ScriptDiagnostic::Success()
                      : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to copy associative key");
    }

    ScriptDiagnostic ScriptReflectionBridge::AssociativeEntries(const ScriptObject              &assoc,
                                                                std::vector<std::pair<Any, Any>> &outEntries)
    {
        if (!assoc.IsValid() || assoc.Info()->containerInfo == nullptr ||
            assoc.Info()->containerInfo->associativeView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an associative container");
        }
        const auto *containerInfo = assoc.Info()->containerInfo;
        const auto *view          = containerInfo->associativeView;
        const auto *keyInfo       = ResolveKeyTypeInfo(containerInfo);
        const auto *valInfo       = ResolveElementTypeInfo(containerInfo);
        if (keyInfo == nullptr || (view->IsMap() && valInfo == nullptr)) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown associative key or value type");
        }
        struct CollectCtx {
            const TypeInfoRT                 *keyInfo;
            const TypeInfoRT                 *valInfo;
            bool                              isMap;
            std::vector<std::pair<Any, Any>> *entries;
            bool                              ok = true;
        };
        outEntries.clear();
        outEntries.reserve(view->Count(assoc.ConstData()));
        CollectCtx ctx{keyInfo, valInfo, view->IsMap(), &outEntries, true};
        view->ForEachConst(
            assoc.ConstData(),
            [](const void *keyPtr, const void *valPtr, void *user) {
                auto *c = static_cast<CollectCtx *>(user);
                if (!c->ok) {
                    return;
                }
                Any copiedKey = Any::Create(c->keyInfo, keyPtr);
                if (!copiedKey) {
                    c->ok = false;
                    return;
                }
                Any copiedVal;
                if (c->isMap) {
                    copiedVal = Any::Create(c->valInfo, valPtr);
                    if (!copiedVal) {
                        c->ok = false;
                        return;
                    }
                }
                c->entries->emplace_back(std::move(copiedKey), std::move(copiedVal));
            },
            &ctx);
        return ctx.ok ? ScriptDiagnostic::Success()
                      : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to copy associative entry");
    }

    ScriptDiagnostic ScriptReflectionBridge::AssociativeReplaceAll(ScriptObject                            &assoc,
                                                                   std::span<const std::pair<Any, Any>>     entries)
    {
        if (!assoc.IsValid() || assoc.Info()->containerInfo == nullptr ||
            assoc.Info()->containerInfo->associativeView == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object is not an associative container");
        }
        if (!assoc.IsMutable()) {
            return ScriptDiagnostic::Error(ScriptErrorCode::READ_ONLY, "associative container is read-only");
        }
        const auto *containerInfo = assoc.Info()->containerInfo;
        auto       *view          = containerInfo->associativeView;
        const auto *keyInfo       = ResolveKeyTypeInfo(containerInfo);
        const auto *valInfo       = ResolveElementTypeInfo(containerInfo);
        if (keyInfo == nullptr || (view->IsMap() && valInfo == nullptr)) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "unknown associative key or value type");
        }
        for (const auto &[k, v] : entries) {
            if (!k || !detail::SameTypeInfo(keyInfo, k.Info())) {
                return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "associative key type mismatch");
            }
            if (view->IsMap() && (!v || !detail::SameTypeInfo(valInfo, v.Info()))) {
                return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "associative value type mismatch");
            }
        }
        if (view->IsMap() && !entries.empty() && valInfo->placeFunc == nullptr &&
            (valInfo->staticInfo == nullptr || !valInfo->staticInfo->isTrivial)) {
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "map value is not default-constructible");
        }
        view->Clear(assoc.MutableData());
        for (const auto &[k, v] : entries) {
            const auto diag = AssociativeSet(assoc, k, v);
            if (!diag) {
                return diag;
            }
        }
        return ScriptDiagnostic::Success();
    }

} // namespace sky::script
