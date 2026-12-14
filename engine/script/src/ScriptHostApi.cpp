//
// Created on 2026/12/14.
//

#include <script/ScriptHostApi.h>

#include <core/environment/Singleton.h>
#include <core/logger/Logger.h>
#include <framework/serialization/SerializationContext.h>
#include <script/ScriptReflectionBridge.h>
#include <script/ScriptStatus.h>
#include <script/ScriptValue.h>

#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky::script {
namespace {

    // Shared across module DLLs via Environment so C ABI handles remain valid across host and plugin boundaries.
    class ScriptHostHandleTable : public Singleton<ScriptHostHandleTable> {
    public:
        ~ScriptHostHandleTable() override = default;

        SkyScriptObjectHandle Insert(ScriptObject object)
        {
            std::lock_guard<std::mutex> lock(tableMutex);
            const auto                  handle = nextHandle++;
            objects.emplace(handle, std::move(object));
            return handle;
        }

        bool Find(SkyScriptObjectHandle handle, ScriptObject &out) const
        {
            std::lock_guard<std::mutex> lock(tableMutex);
            const auto                  iter = objects.find(handle);
            if (iter == objects.end()) {
                return false;
            }
            out = iter->second;
            return true;
        }

        bool Remove(SkyScriptObjectHandle handle)
        {
            std::lock_guard<std::mutex> lock(tableMutex);
            return objects.erase(handle) > 0;
        }

    private:
        friend class Singleton<ScriptHostHandleTable>;
        ScriptHostHandleTable() = default;

        mutable std::mutex                                     tableMutex;
        SkyScriptObjectHandle                                  nextHandle = 1;
        std::unordered_map<SkyScriptObjectHandle, ScriptObject> objects;
    };

    thread_local std::string g_lastError;

    SkyScriptResultCode SetResult(const ScriptDiagnostic &diag)
    {
        g_lastError = diag.Ok() ? std::string() : diag.message;
        return static_cast<SkyScriptResultCode>(diag.code);
    }

    char *DupUtf8(const std::string &text)
    {
        auto *buf = new char[text.size() + 1];
        std::memcpy(buf, text.data(), text.size());
        buf[text.size()] = '\0';
        return buf;
    }

    ScriptDiagnostic ToCValue(const ScriptObject &object, SkyScriptValueC &outValue)
    {
        SkyScriptValueC temp{};
        if (!object.IsValid()) {
            temp.kind = SKY_SCRIPT_VALUE_NONE;
            outValue  = temp;
            return ScriptDiagnostic::Success();
        }
        const auto *info = object.Info();
        if (info->staticInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "missing static type info");
        }
        if (info->staticInfo->primitiveKind == PrimitiveKind::BOOL) {
            bool       flag = false;
            const auto diag = ScriptReflectionBridge::ReadBool(info, object.ConstData(), flag);
            if (!diag) {
                return diag;
            }
            temp.kind        = SKY_SCRIPT_VALUE_BOOL;
            temp.payload.i64 = flag ? 1 : 0;
            outValue         = temp;
            return ScriptDiagnostic::Success();
        }
        if (ScriptReflectionBridge::IsStringType(info)) {
            std::string text;
            const auto  diag = ScriptReflectionBridge::ReadString(info, object.ConstData(), text);
            if (!diag) {
                return diag;
            }
            temp.kind         = SKY_SCRIPT_VALUE_STRING;
            temp.payload.utf8 = DupUtf8(text);
            temp.stringLength = static_cast<uint32_t>(text.size());
            outValue          = temp;
            return ScriptDiagnostic::Success();
        }
        if (ScriptReflectionBridge::IsFloatingPoint(info)) {
            double     number = 0.0;
            const auto diag   = ScriptReflectionBridge::ReadDouble(info, object.ConstData(), number);
            if (!diag) {
                return diag;
            }
            temp.kind        = SKY_SCRIPT_VALUE_DOUBLE;
            temp.payload.f64 = number;
            outValue         = temp;
            return ScriptDiagnostic::Success();
        }
        if (info->staticInfo->isEnum) {
            if (info->staticInfo->isSigned) {
                int64_t    raw  = 0;
                const auto diag = ScriptReflectionBridge::ReadInt64(info, object.ConstData(), raw);
                if (!diag) {
                    return diag;
                }
                temp.kind        = SKY_SCRIPT_VALUE_INT64;
                temp.payload.i64 = raw;
                outValue         = temp;
                return ScriptDiagnostic::Success();
            }
            uint64_t   raw  = 0;
            const auto diag = ScriptReflectionBridge::ReadUint64(info, object.ConstData(), raw);
            if (!diag) {
                return diag;
            }
            temp.kind        = SKY_SCRIPT_VALUE_UINT64;
            temp.payload.u64 = raw;
            outValue         = temp;
            return ScriptDiagnostic::Success();
        }
        if (ScriptReflectionBridge::IsUnsignedInteger(info)) {
            uint64_t   raw  = 0;
            const auto diag = ScriptReflectionBridge::ReadUint64(info, object.ConstData(), raw);
            if (!diag) {
                return diag;
            }
            temp.kind        = SKY_SCRIPT_VALUE_UINT64;
            temp.payload.u64 = raw;
            outValue         = temp;
            return ScriptDiagnostic::Success();
        }
        if (ScriptReflectionBridge::IsSignedInteger(info)) {
            int64_t    raw  = 0;
            const auto diag = ScriptReflectionBridge::ReadInt64(info, object.ConstData(), raw);
            if (!diag) {
                return diag;
            }
            temp.kind        = SKY_SCRIPT_VALUE_INT64;
            temp.payload.i64 = raw;
            outValue         = temp;
            return ScriptDiagnostic::Success();
        }

        temp.kind                 = SKY_SCRIPT_VALUE_OBJECT;
        temp.payload.objectHandle = ScriptHostHandleTable::Get()->Insert(object);
        outValue                  = temp;
        return ScriptDiagnostic::Success();
    }

    ScriptDiagnostic FromCValue(const SkyScriptValueC &inValue, const TypeInfoRT *targetInfo, Any &out)
    {
        if (targetInfo == nullptr || targetInfo->staticInfo == nullptr) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "unknown target type");
        }
        if (inValue.kind >= SKY_SCRIPT_VALUE_END) {
            return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "invalid C value kind");
        }
        switch (inValue.kind) {
        case SKY_SCRIPT_VALUE_BOOL:
            return ScriptReflectionBridge::MakeBool(targetInfo, inValue.payload.i64 != 0, out);
        case SKY_SCRIPT_VALUE_INT64:
            if (ScriptReflectionBridge::IsFloatingPoint(targetInfo)) {
                return ScriptReflectionBridge::MakeDouble(targetInfo, static_cast<double>(inValue.payload.i64), out);
            }
            return ScriptReflectionBridge::MakeInt64(targetInfo, inValue.payload.i64, out);
        case SKY_SCRIPT_VALUE_UINT64:
            if (ScriptReflectionBridge::IsFloatingPoint(targetInfo)) {
                return ScriptReflectionBridge::MakeDouble(targetInfo, static_cast<double>(inValue.payload.u64), out);
            }
            return ScriptReflectionBridge::MakeUint64(targetInfo, inValue.payload.u64, out);
        case SKY_SCRIPT_VALUE_DOUBLE:
            return ScriptReflectionBridge::MakeDouble(targetInfo, inValue.payload.f64, out);
        case SKY_SCRIPT_VALUE_STRING: {
            if (inValue.payload.utf8 == nullptr) {
                return ScriptReflectionBridge::MakeString(targetInfo, std::string_view{}, out);
            }
            const std::string_view text(inValue.payload.utf8,
                                        inValue.stringLength > 0 ? inValue.stringLength : std::strlen(inValue.payload.utf8));
            return ScriptReflectionBridge::MakeString(targetInfo, text, out);
        }
        case SKY_SCRIPT_VALUE_OBJECT: {
            ScriptObject obj;
            if (!ScriptHostHandleTable::Get()->Find(inValue.payload.objectHandle, obj)) {
                return ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "unknown script object handle");
            }
            if (!detail::SameTypeInfo(obj.Info(), targetInfo)) {
                return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "object handle type mismatch");
            }
            out = obj.ToAny();
            return out ? ScriptDiagnostic::Success()
                       : ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "failed to copy object value");
        }
        case SKY_SCRIPT_VALUE_NONE:
        default:
            return ScriptDiagnostic::Error(ScriptErrorCode::TYPE_MISMATCH, "cannot convert empty value");
        }
    }

    void ApiLog(uint32_t level, const char *tag, const char *message)
    {
        const char *safeTag = tag != nullptr ? tag : "Script";
        const char *safeMsg = message != nullptr ? message : "";
        switch (level) {
        case 0:
            LOG_I(safeTag, "%s", safeMsg);
            break;
        case 1:
            LOG_W(safeTag, "%s", safeMsg);
            break;
        default:
            LOG_E(safeTag, "%s", safeMsg);
            break;
        }
    }

    uint32_t ApiHasType(const char *typeName)
    {
        if (typeName == nullptr) {
            return 0;
        }
        return ScriptReflectionBridge::FindTypeNode(typeName) != nullptr ? 1u : 0u;
    }

    SkyScriptResultCode ApiCreateObject(const char *typeName, SkyScriptObjectHandle *outHandle)
    {
        if (typeName == nullptr || outHandle == nullptr) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "null typeName or outHandle"));
        }
        const auto *node = ScriptReflectionBridge::FindTypeNode(typeName);
        if (node == nullptr) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND,
                                                     "type '" + std::string(typeName) + "' not registered"));
        }
        ScriptObject object;
        const auto   diag = ScriptReflectionBridge::Construct(*node, {}, object);
        if (!diag) {
            return SetResult(diag);
        }
        *outHandle = ScriptHostHandleTable::Get()->Insert(std::move(object));
        return SetResult(ScriptDiagnostic::Success());
    }

    SkyScriptResultCode ApiDestroyObject(SkyScriptObjectHandle handle)
    {
        if (!ScriptHostHandleTable::Get()->Remove(handle)) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "invalid object handle"));
        }
        return SetResult(ScriptDiagnostic::Success());
    }

    SkyScriptResultCode ApiGetMember(SkyScriptObjectHandle handle, const char *memberName, SkyScriptValueC *outValue)
    {
        if (memberName == nullptr || outValue == nullptr) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "null memberName or outValue"));
        }
        ScriptObject owner;
        if (!ScriptHostHandleTable::Get()->Find(handle, owner)) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "invalid object handle"));
        }
        ScriptObject memberObj;
        const auto   getDiag = ScriptReflectionBridge::GetMember(owner, memberName, memberObj);
        if (!getDiag) {
            return SetResult(getDiag);
        }
        return SetResult(ToCValue(memberObj, *outValue));
    }

    SkyScriptResultCode ApiSetMember(SkyScriptObjectHandle handle, const char *memberName, const SkyScriptValueC *value)
    {
        if (memberName == nullptr || value == nullptr) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "null memberName or value"));
        }
        ScriptObject owner;
        if (!ScriptHostHandleTable::Get()->Find(handle, owner)) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "invalid object handle"));
        }
        const auto *node = ScriptReflectionBridge::FindTypeNode(owner.Info());
        if (node == nullptr) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "owner type not registered"));
        }
        const auto iter = node->members.find(memberName);
        if (iter == node->members.end()) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::MEMBER_NOT_FOUND, "member not found"));
        }
        Any        converted;
        const auto convDiag = FromCValue(*value, iter->second.info, converted);
        if (!convDiag) {
            return SetResult(convDiag);
        }
        return SetResult(ScriptReflectionBridge::SetMember(owner, memberName, converted));
    }

    SkyScriptResultCode ApiInvokeMethod(SkyScriptObjectHandle  handle,
                                        const char            *methodName,
                                        const SkyScriptValueC *args,
                                        uint32_t               argCount,
                                        SkyScriptValueC       *outResult)
    {
        if (methodName == nullptr || (argCount > 0 && args == nullptr)) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "null methodName or args"));
        }
        ScriptObject owner;
        if (!ScriptHostHandleTable::Get()->Find(handle, owner)) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "invalid object handle"));
        }
        const auto *node = ScriptReflectionBridge::FindTypeNode(owner.Info());
        if (node == nullptr) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::TYPE_NOT_FOUND, "owner type not registered"));
        }
        const auto iter = node->functions.find(methodName);
        if (iter == node->functions.end()) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::FUNCTION_NOT_FOUND, "function not found"));
        }
        const auto &fn = iter->second;
        if (argCount != fn.argsNum) {
            return SetResult(ScriptDiagnostic::Error(ScriptErrorCode::INVALID_ARGUMENT, "argument count mismatch"));
        }
        std::vector<Any> anyArgs;
        anyArgs.reserve(argCount);
        for (uint32_t i = 0; i < argCount; ++i) {
            const TypeInfoRT *argInfo = i < fn.argTypes.size() ? fn.argTypes[i] : nullptr;
            Any               converted;
            const auto        convDiag = FromCValue(args[i], argInfo, converted);
            if (!convDiag) {
                return SetResult(convDiag);
            }
            anyArgs.push_back(std::move(converted));
        }
        Any        result;
        const auto callDiag = ScriptReflectionBridge::InvokeFunction(owner, methodName, anyArgs, result);
        if (!callDiag) {
            return SetResult(callDiag);
        }
        if (outResult != nullptr) {
            if (!result) {
                std::memset(outResult, 0, sizeof(*outResult));
                outResult->kind = SKY_SCRIPT_VALUE_NONE;
            } else {
                const auto outDiag = ToCValue(ScriptObject::FromOwned(std::move(result)), *outResult);
                if (!outDiag) {
                    return SetResult(outDiag);
                }
            }
        }
        return SetResult(ScriptDiagnostic::Success());
    }

    void ApiFreeString(const char *utf8)
    {
        delete[] utf8;
    }

    const char *ApiGetLastError()
    {
        return g_lastError.c_str();
    }

    const SkyScriptHostApiV1 g_hostApiV1 = {
        SCRIPT_HOST_ABI_VERSION_1,
        static_cast<uint32_t>(sizeof(SkyScriptHostApiV1)),
        &ApiLog,
        &ApiHasType,
        &ApiCreateObject,
        &ApiDestroyObject,
        &ApiGetMember,
        &ApiSetMember,
        &ApiInvokeMethod,
        &ApiFreeString,
        &ApiGetLastError,
    };

} // namespace

    const SkyScriptHostApiV1 *GetScriptHostApiV1()
    {
        return &g_hostApiV1;
    }

} // namespace sky::script
