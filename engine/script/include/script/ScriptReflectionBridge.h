//
// Created on 2026/12/14.
//

#pragma once

#include <script/ScriptStatus.h>
#include <script/ScriptValue.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sky {
    struct TypeNode;
    namespace serialize {
        struct TypeMemberNode;
    }
} // namespace sky

namespace sky::script {

    // Language-agnostic reflection bridge shared by interpreted and managed script backends.
    class ScriptReflectionBridge {
    public:
        static const TypeInfoRT *FindTypeInfo(const Uuid &id);
        static const TypeNode   *FindTypeNode(std::string_view name);
        static const TypeNode   *FindTypeNode(const TypeInfoRT *info);
        static const TypeNode   *FindTypeNodeById(const Uuid &id);
        static std::vector<std::string> GetAllTypeNames();

        static bool IsStringType(const TypeInfoRT *info);
        static bool IsUnsignedInteger(const TypeInfoRT *info);
        static bool IsSignedInteger(const TypeInfoRT *info);
        static bool IsFloatingPoint(const TypeInfoRT *info);

        static ScriptDiagnostic ReadBool(const TypeInfoRT *info, const void *data, bool &out);
        static ScriptDiagnostic ReadInt64(const TypeInfoRT *info, const void *data, int64_t &out);
        static ScriptDiagnostic ReadUint64(const TypeInfoRT *info, const void *data, uint64_t &out);
        static ScriptDiagnostic ReadDouble(const TypeInfoRT *info, const void *data, double &out);
        static ScriptDiagnostic ReadString(const TypeInfoRT *info, const void *data, std::string &out);

        static ScriptDiagnostic MakeBool(const TypeInfoRT *info, bool value, Any &out);
        static ScriptDiagnostic MakeInt64(const TypeInfoRT *info, int64_t value, Any &out);
        static ScriptDiagnostic MakeUint64(const TypeInfoRT *info, uint64_t value, Any &out);
        static ScriptDiagnostic MakeDouble(const TypeInfoRT *info, double value, Any &out);
        static ScriptDiagnostic MakeString(const TypeInfoRT *info, std::string_view value, Any &out);

        static ScriptDiagnostic Construct(const TypeNode &node, std::span<const Any> args, ScriptObject &out);

        static ScriptDiagnostic GetMember(const ScriptObject &owner, std::string_view memberName, ScriptObject &out);
        static ScriptDiagnostic SetMember(ScriptObject &owner, std::string_view memberName, const Any &value);
        static ScriptDiagnostic InvokeFunction(ScriptObject        &owner,
                                               std::string_view     funcName,
                                               std::span<const Any> args,
                                               Any                 &outResult);

        static ScriptDiagnostic AssignElement(const TypeInfoRT *elementInfo, void *dstSlot, const Any &value);
        static ScriptDiagnostic ObjectEquals(const ScriptObject &lhs, const ScriptObject &rhs, bool &outEqual);

        static ScriptDiagnostic SequenceLength(const ScriptObject &seq, size_t &outCount);
        static ScriptDiagnostic SequenceGet(const ScriptObject &seq, size_t index, Any &outValue);
        static ScriptDiagnostic SequenceSet(ScriptObject &seq, size_t index, const Any &value);
        static ScriptDiagnostic SequenceAppend(ScriptObject &seq, const Any &value);
        static ScriptDiagnostic SequenceErase(ScriptObject &seq, size_t index);
        static ScriptDiagnostic SequenceClear(ScriptObject &seq);
        static ScriptDiagnostic SequenceContains(const ScriptObject &seq, const Any &value, bool &outFound);
        static ScriptDiagnostic SequenceReplaceAll(ScriptObject &seq, std::span<const Any> values);

        static ScriptDiagnostic FixedArrayLength(const ScriptObject &arr, size_t &outCount);
        static ScriptDiagnostic FixedArrayGet(const ScriptObject &arr, size_t index, Any &outValue);
        static ScriptDiagnostic FixedArraySet(ScriptObject &arr, size_t index, const Any &value);
        static ScriptDiagnostic FixedArrayContains(const ScriptObject &arr, const Any &value, bool &outFound);
        static ScriptDiagnostic FixedArrayReplaceAll(ScriptObject &arr, std::span<const Any> values);

        static ScriptDiagnostic OptionalHasValue(const ScriptObject &opt, bool &outHasValue);
        static ScriptDiagnostic OptionalGet(const ScriptObject &opt, Any &outValue);
        static ScriptDiagnostic OptionalSet(ScriptObject &opt, const Any &value);
        static ScriptDiagnostic OptionalReset(ScriptObject &opt);

        static ScriptDiagnostic AssociativeCount(const ScriptObject &assoc, size_t &outCount);
        static ScriptDiagnostic AssociativeContains(const ScriptObject &assoc, const Any &key, bool &outFound);
        static ScriptDiagnostic AssociativeGet(const ScriptObject &assoc, const Any &key, Any &outValue);
        static ScriptDiagnostic AssociativeSet(ScriptObject &assoc, const Any &key, const Any &value);
        static ScriptDiagnostic AssociativeErase(ScriptObject &assoc, const Any &key, bool &outErased);
        static ScriptDiagnostic AssociativeClear(ScriptObject &assoc);
        static ScriptDiagnostic AssociativeKeys(const ScriptObject &assoc, std::vector<Any> &outKeys);
        static ScriptDiagnostic AssociativeEntries(const ScriptObject &assoc, std::vector<std::pair<Any, Any>> &outEntries);
        static ScriptDiagnostic AssociativeReplaceAll(ScriptObject &assoc, std::span<const std::pair<Any, Any>> entries);
    };

} // namespace sky::script
