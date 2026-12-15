//
// Created on 2026/12/15.
//

#include "McpJsonReflection.h"

#include <core/memory/Allocator.h>
#include <core/name/Name.h>
#include <core/util/Uuid.h>
#include <framework/serialization/SerializationContext.h>
#include <script/ScriptReflectionBridge.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace sky::mcp {
namespace {

    constexpr uint32_t kMaxJsonDepth = 10;

    McpStatus MapScriptError(const script::ScriptDiagnostic &diag)
    {
        switch (diag.code) {
        case script::ScriptErrorCode::OK:
            return McpStatus::Success();
        case script::ScriptErrorCode::TYPE_NOT_FOUND:
        case script::ScriptErrorCode::MEMBER_NOT_FOUND:
        case script::ScriptErrorCode::FUNCTION_NOT_FOUND:
            return McpStatus::Error(McpErrorCode::NOT_FOUND, diag.message);
        case script::ScriptErrorCode::READ_ONLY:
            return McpStatus::Error(McpErrorCode::CONFLICT_STATE, diag.message);
        case script::ScriptErrorCode::INVALID_ARGUMENT:
        case script::ScriptErrorCode::TYPE_MISMATCH:
        case script::ScriptErrorCode::OVERFLOW_RANGE:
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, diag.message);
        default:
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, diag.message);
        }
    }

    Any MakeDefaultConstructedAny(const TypeInfoRT *targetInfo)
    {
        if (targetInfo == nullptr || targetInfo->staticInfo == nullptr || targetInfo->placeFunc == nullptr) {
            return {};
        }
        const size_t allocSize  = std::max<size_t>(targetInfo->staticInfo->size, 1);
        const size_t allocAlign = std::max<size_t>(targetInfo->staticInfo->alignment, sizeof(void *));
        void        *raw        = AlignMalloc(allocSize, allocAlign);
        if (raw == nullptr) {
            return {};
        }
        targetInfo->placeFunc(raw);
        Any result = Any::Create(targetInfo, raw);
        if (targetInfo->destructor != nullptr) {
            targetInfo->destructor(raw);
        }
        AlignFree(raw);
        return result;
    }

    bool IsNameOrUuidType(const TypeInfoRT *info)
    {
        return sky::detail::SameTypeInfo(info, TypeInfo<Name>::RtInfo()) ||
               sky::detail::SameTypeInfo(info, TypeInfo<Uuid>::RtInfo());
    }

    McpStatus ApplyJsonObjectToScriptObject(const rapidjson::Value &jsonObj, script::ScriptObject &target)
    {
        if (!jsonObj.IsObject()) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected JSON object for struct value");
        }
        const auto *node = script::ScriptReflectionBridge::FindTypeNode(target.Info());
        if (node == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "target struct type is not registered");
        }

        for (auto it = jsonObj.MemberBegin(); it != jsonObj.MemberEnd(); ++it) {
            const std::string_view memberName(it->name.GetString(), it->name.GetStringLength());
            const auto             memIt = node->members.find(memberName);
            if (memIt == node->members.end()) {
                return McpStatus::Error(McpErrorCode::NOT_FOUND,
                                        "member '" + std::string(memberName) + "' not found on '" +
                                            std::string(node->info->name) + "'");
            }
            Any fieldAny;
            const auto convStatus = JsonValueToAny(it->value, memIt->second.info, fieldAny);
            if (!convStatus) {
                return convStatus;
            }
            const auto setDiag = script::ScriptReflectionBridge::SetMember(target, memberName, fieldAny);
            if (!setDiag) {
                return MapScriptError(setDiag);
            }
        }
        return McpStatus::Success();
    }

} // namespace

    McpStatus ScriptObjectToJsonValue(const script::ScriptObject         &object,
                                      rapidjson::Value                   &outValue,
                                      rapidjson::Document::AllocatorType &alloc,
                                      uint32_t                            depth)
    {
        if (!object.IsValid() || object.Info() == nullptr || object.Info()->staticInfo == nullptr) {
            outValue.SetNull();
            return McpStatus::Success();
        }
        if (depth >= kMaxJsonDepth) {
            outValue.SetNull();
            return McpStatus::Success();
        }

        const auto *info       = object.Info();
        const auto *staticInfo = info->staticInfo;

        if (script::ScriptReflectionBridge::IsStringType(info)) {
            std::string text;
            const auto  diag = script::ScriptReflectionBridge::ReadString(info, object.ConstData(), text);
            if (!diag) {
                return MapScriptError(diag);
            }
            outValue.SetString(text.data(), static_cast<rapidjson::SizeType>(text.size()), alloc);
            return McpStatus::Success();
        }
        if (sky::detail::SameTypeInfo(info, TypeInfo<Name>::RtInfo())) {
            const auto &nameRef = *static_cast<const Name *>(object.ConstData());
            const auto  sv      = nameRef.GetStr();
            outValue.SetString(sv.data(), static_cast<rapidjson::SizeType>(sv.size()), alloc);
            return McpStatus::Success();
        }
        if (sky::detail::SameTypeInfo(info, TypeInfo<Uuid>::RtInfo())) {
            const auto text = static_cast<const Uuid *>(object.ConstData())->ToString();
            outValue.SetString(text.data(), static_cast<rapidjson::SizeType>(text.size()), alloc);
            return McpStatus::Success();
        }
        if (staticInfo->primitiveKind == PrimitiveKind::BOOL) {
            bool       b    = false;
            const auto diag = script::ScriptReflectionBridge::ReadBool(info, object.ConstData(), b);
            if (!diag) {
                return MapScriptError(diag);
            }
            outValue.SetBool(b);
            return McpStatus::Success();
        }
        if (script::ScriptReflectionBridge::IsFloatingPoint(info)) {
            double     v    = 0.0;
            const auto diag = script::ScriptReflectionBridge::ReadDouble(info, object.ConstData(), v);
            if (!diag) {
                return MapScriptError(diag);
            }
            outValue.SetDouble(v);
            return McpStatus::Success();
        }
        if (staticInfo->isEnum) {
            uint64_t   rawU = 0;
            int64_t    rawS = 0;
            if (staticInfo->isSigned) {
                const auto diag = script::ScriptReflectionBridge::ReadInt64(info, object.ConstData(), rawS);
                if (!diag) {
                    return MapScriptError(diag);
                }
                rawU = static_cast<uint64_t>(rawS);
            } else {
                const auto diag = script::ScriptReflectionBridge::ReadUint64(info, object.ConstData(), rawU);
                if (!diag) {
                    return MapScriptError(diag);
                }
            }
            if (const auto *enumNode = GetTypeNode(info); enumNode != nullptr) {
                const auto enumIt = enumNode->enums.find(rawU);
                if (enumIt != enumNode->enums.end()) {
                    outValue.SetString(enumIt->second.data(),
                                       static_cast<rapidjson::SizeType>(enumIt->second.size()),
                                       alloc);
                    return McpStatus::Success();
                }
            }
            if (staticInfo->isSigned) {
                outValue.SetInt64(rawS);
            } else {
                outValue.SetUint64(rawU);
            }
            return McpStatus::Success();
        }
        if (script::ScriptReflectionBridge::IsUnsignedInteger(info)) {
            uint64_t   v    = 0;
            const auto diag = script::ScriptReflectionBridge::ReadUint64(info, object.ConstData(), v);
            if (!diag) {
                return MapScriptError(diag);
            }
            outValue.SetUint64(v);
            return McpStatus::Success();
        }
        if (script::ScriptReflectionBridge::IsSignedInteger(info)) {
            int64_t    v    = 0;
            const auto diag = script::ScriptReflectionBridge::ReadInt64(info, object.ConstData(), v);
            if (!diag) {
                return MapScriptError(diag);
            }
            outValue.SetInt64(v);
            return McpStatus::Success();
        }

        if (const auto *cInfo = info->containerInfo; cInfo != nullptr) {
            if (cInfo->optionalView != nullptr) {
                Any        inner;
                const auto diag = script::ScriptReflectionBridge::OptionalGet(object, inner);
                if (!diag) {
                    return MapScriptError(diag);
                }
                if (!inner) {
                    outValue.SetNull();
                    return McpStatus::Success();
                }
                return ScriptObjectToJsonValue(script::ScriptObject::FromOwned(std::move(inner)), outValue, alloc, depth + 1);
            }
            if (cInfo->sequenceView != nullptr) {
                size_t     count = 0;
                const auto lDiag = script::ScriptReflectionBridge::SequenceLength(object, count);
                if (!lDiag) {
                    return MapScriptError(lDiag);
                }
                outValue.SetArray();
                for (size_t i = 0; i < count; ++i) {
                    Any        elem;
                    const auto gDiag = script::ScriptReflectionBridge::SequenceGet(object, i, elem);
                    if (!gDiag) {
                        return MapScriptError(gDiag);
                    }
                    rapidjson::Value elemJson;
                    const auto       st = ScriptObjectToJsonValue(
                        script::ScriptObject::FromOwned(std::move(elem)), elemJson, alloc, depth + 1);
                    if (!st) {
                        return st;
                    }
                    outValue.PushBack(elemJson, alloc);
                }
                return McpStatus::Success();
            }
            if (cInfo->fixedArrayView != nullptr) {
                size_t     count = 0;
                const auto lDiag = script::ScriptReflectionBridge::FixedArrayLength(object, count);
                if (!lDiag) {
                    return MapScriptError(lDiag);
                }
                outValue.SetArray();
                for (size_t i = 0; i < count; ++i) {
                    Any        elem;
                    const auto gDiag = script::ScriptReflectionBridge::FixedArrayGet(object, i, elem);
                    if (!gDiag) {
                        return MapScriptError(gDiag);
                    }
                    rapidjson::Value elemJson;
                    const auto       st = ScriptObjectToJsonValue(
                        script::ScriptObject::FromOwned(std::move(elem)), elemJson, alloc, depth + 1);
                    if (!st) {
                        return st;
                    }
                    outValue.PushBack(elemJson, alloc);
                }
                return McpStatus::Success();
            }
            if (cInfo->associativeView != nullptr) {
                std::vector<std::pair<Any, Any>> entries;
                const auto                       eDiag = script::ScriptReflectionBridge::AssociativeEntries(object, entries);
                if (!eDiag) {
                    return MapScriptError(eDiag);
                }
                if (!cInfo->associativeView->IsMap()) {
                    outValue.SetArray();
                    for (auto &entry : entries) {
                        rapidjson::Value keyJson;
                        const auto       st = ScriptObjectToJsonValue(
                            script::ScriptObject::FromOwned(std::move(entry.first)), keyJson, alloc, depth + 1);
                        if (!st) {
                            return st;
                        }
                        outValue.PushBack(keyJson, alloc);
                    }
                    return McpStatus::Success();
                }
                if (script::ScriptReflectionBridge::IsStringType(cInfo->keyTypeInfo) || IsNameOrUuidType(cInfo->keyTypeInfo)) {
                    outValue.SetObject();
                    for (auto &entry : entries) {
                        rapidjson::Value keyJson;
                        rapidjson::Value valJson;
                        const auto       kst = ScriptObjectToJsonValue(
                            script::ScriptObject::FromOwned(std::move(entry.first)), keyJson, alloc, depth + 1);
                        if (!kst || !keyJson.IsString()) {
                            return kst ? McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "non-string map key") : kst;
                        }
                        const auto vst = ScriptObjectToJsonValue(
                            script::ScriptObject::FromOwned(std::move(entry.second)), valJson, alloc, depth + 1);
                        if (!vst) {
                            return vst;
                        }
                        outValue.AddMember(keyJson, valJson, alloc);
                    }
                    return McpStatus::Success();
                }
                outValue.SetArray();
                for (auto &entry : entries) {
                    rapidjson::Value pairArr(rapidjson::kArrayType);
                    rapidjson::Value keyJson;
                    rapidjson::Value valJson;
                    const auto       kst = ScriptObjectToJsonValue(
                        script::ScriptObject::FromOwned(std::move(entry.first)), keyJson, alloc, depth + 1);
                    if (!kst) {
                        return kst;
                    }
                    const auto vst = ScriptObjectToJsonValue(
                        script::ScriptObject::FromOwned(std::move(entry.second)), valJson, alloc, depth + 1);
                    if (!vst) {
                        return vst;
                    }
                    pairArr.PushBack(keyJson, alloc);
                    pairArr.PushBack(valJson, alloc);
                    outValue.PushBack(pairArr, alloc);
                }
                return McpStatus::Success();
            }
        }

        if (const auto *node = script::ScriptReflectionBridge::FindTypeNode(info); node != nullptr) {
            outValue.SetObject();
            for (const auto &entry : node->members) {
                script::ScriptObject memberObj;
                const auto           gDiag = script::ScriptReflectionBridge::GetMember(object, entry.first, memberObj);
                if (!gDiag) {
                    continue;
                }
                rapidjson::Value fieldVal;
                const auto       st = ScriptObjectToJsonValue(memberObj, fieldVal, alloc, depth + 1);
                if (!st) {
                    continue;
                }
                rapidjson::Value keyVal;
                keyVal.SetString(entry.first.data(), static_cast<rapidjson::SizeType>(entry.first.size()), alloc);
                outValue.AddMember(keyVal, fieldVal, alloc);
            }
            return McpStatus::Success();
        }

        outValue.SetNull();
        return McpStatus::Success();
    }

    McpStatus JsonValueToAny(const rapidjson::Value &jsonVal, const TypeInfoRT *targetInfo, Any &outAny)
    {
        if (targetInfo == nullptr || targetInfo->staticInfo == nullptr) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "target type info is null");
        }

        const auto *staticInfo = targetInfo->staticInfo;

        if (staticInfo->primitiveKind == PrimitiveKind::BOOL) {
            if (!jsonVal.IsBool()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected boolean value");
            }
            const auto diag = script::ScriptReflectionBridge::MakeBool(targetInfo, jsonVal.GetBool(), outAny);
            return MapScriptError(diag);
        }

        if (script::ScriptReflectionBridge::IsStringType(targetInfo)) {
            if (!jsonVal.IsString()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string value");
            }
            const auto diag = script::ScriptReflectionBridge::MakeString(
                targetInfo, std::string_view(jsonVal.GetString(), jsonVal.GetStringLength()), outAny);
            return MapScriptError(diag);
        }

        if (sky::detail::SameTypeInfo(targetInfo, TypeInfo<Name>::RtInfo())) {
            if (!jsonVal.IsString()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected string value for Name");
            }
            outAny = Any(Name(jsonVal.GetString()));
            return McpStatus::Success();
        }

        if (sky::detail::SameTypeInfo(targetInfo, TypeInfo<Uuid>::RtInfo())) {
            if (!jsonVal.IsString()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected UUID string");
            }
            const std::string_view sv(jsonVal.GetString(), jsonVal.GetStringLength());
            if (sv.empty()) {
                outAny = Any(Uuid{});
                return McpStatus::Success();
            }
            const Uuid parsed = Uuid::CreateFromString(sv);
            if (!static_cast<bool>(parsed)) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "invalid UUID string");
            }
            outAny = Any(parsed);
            return McpStatus::Success();
        }

        if (script::ScriptReflectionBridge::IsFloatingPoint(targetInfo)) {
            if (!jsonVal.IsNumber()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected numeric value");
            }
            const auto diag = script::ScriptReflectionBridge::MakeDouble(targetInfo, jsonVal.GetDouble(), outAny);
            return MapScriptError(diag);
        }

        if (staticInfo->isEnum) {
            if (jsonVal.IsString()) {
                const auto *enumNode = GetTypeNode(targetInfo);
                if (enumNode == nullptr) {
                    return McpStatus::Error(McpErrorCode::NOT_FOUND, "enum type is not registered");
                }
                const std::string_view name(jsonVal.GetString(), jsonVal.GetStringLength());
                for (const auto &entry : enumNode->enums) {
                    if (entry.second == name) {
                        if (staticInfo->isSigned) {
                            return MapScriptError(script::ScriptReflectionBridge::MakeInt64(
                                targetInfo, static_cast<int64_t>(entry.first), outAny));
                        }
                        return MapScriptError(
                            script::ScriptReflectionBridge::MakeUint64(targetInfo, entry.first, outAny));
                    }
                }
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST,
                                        "unknown enum label '" + std::string(name) + "'");
            }
            if (staticInfo->isSigned) {
                if (!jsonVal.IsInt64()) {
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected signed integer or enum label");
                }
                return MapScriptError(
                    script::ScriptReflectionBridge::MakeInt64(targetInfo, jsonVal.GetInt64(), outAny));
            }
            if (!jsonVal.IsUint64()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected unsigned integer or enum label");
            }
            return MapScriptError(
                script::ScriptReflectionBridge::MakeUint64(targetInfo, jsonVal.GetUint64(), outAny));
        }

        if (script::ScriptReflectionBridge::IsUnsignedInteger(targetInfo)) {
            if (!jsonVal.IsUint64()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected unsigned integer value");
            }
            return MapScriptError(
                script::ScriptReflectionBridge::MakeUint64(targetInfo, jsonVal.GetUint64(), outAny));
        }

        if (script::ScriptReflectionBridge::IsSignedInteger(targetInfo)) {
            if (!jsonVal.IsInt64()) {
                return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected signed integer value");
            }
            return MapScriptError(
                script::ScriptReflectionBridge::MakeInt64(targetInfo, jsonVal.GetInt64(), outAny));
        }

        if (const auto *cInfo = targetInfo->containerInfo; cInfo != nullptr) {
            if (targetInfo->placeFunc == nullptr) {
                return McpStatus::Error(McpErrorCode::UNSUPPORTED, "container type is not default-constructible");
            }
            Any containerAny = MakeDefaultConstructedAny(targetInfo);
            if (!containerAny) {
                return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "failed to allocate container");
            }
            auto containerObj = script::ScriptObject::FromOwned(std::move(containerAny));

            if (cInfo->optionalView != nullptr) {
                if (jsonVal.IsNull()) {
                    outAny = containerObj.ToAny();
                    return McpStatus::Success();
                }
                Any        inner;
                const auto st = JsonValueToAny(jsonVal, cInfo->valueTypeInfo, inner);
                if (!st) {
                    return st;
                }
                const auto diag = script::ScriptReflectionBridge::OptionalSet(containerObj, inner);
                if (!diag) {
                    return MapScriptError(diag);
                }
                outAny = containerObj.ToAny();
                return McpStatus::Success();
            }

            if (cInfo->sequenceView != nullptr) {
                if (!jsonVal.IsArray()) {
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected JSON array for sequence");
                }
                std::vector<Any> elems;
                elems.reserve(jsonVal.Size());
                for (rapidjson::SizeType i = 0; i < jsonVal.Size(); ++i) {
                    Any        elem;
                    const auto st = JsonValueToAny(jsonVal[i], cInfo->valueTypeInfo, elem);
                    if (!st) {
                        return st;
                    }
                    elems.push_back(std::move(elem));
                }
                const auto diag = script::ScriptReflectionBridge::SequenceReplaceAll(containerObj, elems);
                if (!diag) {
                    return MapScriptError(diag);
                }
                outAny = containerObj.ToAny();
                return McpStatus::Success();
            }

            if (cInfo->fixedArrayView != nullptr) {
                if (!jsonVal.IsArray()) {
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected JSON array for fixed array");
                }
                std::vector<Any> elems;
                elems.reserve(jsonVal.Size());
                for (rapidjson::SizeType i = 0; i < jsonVal.Size(); ++i) {
                    Any        elem;
                    const auto st = JsonValueToAny(jsonVal[i], cInfo->valueTypeInfo, elem);
                    if (!st) {
                        return st;
                    }
                    elems.push_back(std::move(elem));
                }
                const auto diag = script::ScriptReflectionBridge::FixedArrayReplaceAll(containerObj, elems);
                if (!diag) {
                    return MapScriptError(diag);
                }
                outAny = containerObj.ToAny();
                return McpStatus::Success();
            }

            if (cInfo->associativeView != nullptr) {
                std::vector<std::pair<Any, Any>> entries;
                if (!cInfo->associativeView->IsMap()) {
                    if (!jsonVal.IsArray()) {
                        return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected JSON array for set");
                    }
                    for (rapidjson::SizeType i = 0; i < jsonVal.Size(); ++i) {
                        Any        keyAny;
                        const auto st = JsonValueToAny(jsonVal[i], cInfo->keyTypeInfo, keyAny);
                        if (!st) {
                            return st;
                        }
                        entries.emplace_back(std::move(keyAny), Any());
                    }
                } else if (jsonVal.IsObject()) {
                    for (auto it = jsonVal.MemberBegin(); it != jsonVal.MemberEnd(); ++it) {
                        Any        keyAny;
                        Any        valAny;
                        const auto kst = JsonValueToAny(it->name, cInfo->keyTypeInfo, keyAny);
                        if (!kst) {
                            return kst;
                        }
                        const auto vst = JsonValueToAny(it->value, cInfo->valueTypeInfo, valAny);
                        if (!vst) {
                            return vst;
                        }
                        entries.emplace_back(std::move(keyAny), std::move(valAny));
                    }
                } else {
                    return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "expected JSON object for map");
                }
                const auto diag = script::ScriptReflectionBridge::AssociativeReplaceAll(containerObj, entries);
                if (!diag) {
                    return MapScriptError(diag);
                }
                outAny = containerObj.ToAny();
                return McpStatus::Success();
            }
        }

        if (const auto *node = script::ScriptReflectionBridge::FindTypeNode(targetInfo); node != nullptr) {
            script::ScriptObject obj;
            const auto           cDiag = script::ScriptReflectionBridge::Construct(*node, {}, obj);
            if (!cDiag) {
                return MapScriptError(cDiag);
            }
            const auto st = ApplyJsonObjectToScriptObject(jsonVal, obj);
            if (!st) {
                return st;
            }
            outAny = obj.ToAny();
            return McpStatus::Success();
        }

        return McpStatus::Error(McpErrorCode::UNSUPPORTED,
                                "unsupported target type: " + std::string(targetInfo->name));
    }

} // namespace sky::mcp
