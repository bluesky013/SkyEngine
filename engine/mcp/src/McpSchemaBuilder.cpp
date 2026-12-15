//
// Created on 2026/12/15.
//

#include <mcp/McpSchemaBuilder.h>

#include <core/name/Name.h>
#include <core/util/Uuid.h>
#include <framework/serialization/PropertyCommon.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <cstdint>
#include <string>
#include <unordered_set>

namespace sky::mcp {
namespace {

    using JsonValue = rapidjson::Value;
    using JsonAlloc = rapidjson::Document::AllocatorType;

    bool IsStringLikeType(const TypeInfoRT *info)
    {
        if (info == nullptr || info->staticInfo == nullptr) {
            return false;
        }
        return sky::detail::SameTypeInfo(info, TypeInfo<std::string>::RtInfo()) ||
               sky::detail::SameTypeInfo(info, TypeInfo<std::string_view>::RtInfo()) ||
               sky::detail::SameTypeInfo(info, TypeInfo<Name>::RtInfo()) ||
               sky::detail::SameTypeInfo(info, TypeInfo<Uuid>::RtInfo());
    }

    bool TryExtractDouble(const Any &any, double &out)
    {
        if (!any) {
            return false;
        }
        if (const auto *v = any.GetAsConst<double>(); v != nullptr) {
            out = *v;
            return true;
        }
        if (const auto *v = any.GetAsConst<float>(); v != nullptr) {
            out = static_cast<double>(*v);
            return true;
        }
        if (const auto *v = any.GetAsConst<int64_t>(); v != nullptr) {
            out = static_cast<double>(*v);
            return true;
        }
        if (const auto *v = any.GetAsConst<int32_t>(); v != nullptr) {
            out = static_cast<double>(*v);
            return true;
        }
        if (const auto *v = any.GetAsConst<uint64_t>(); v != nullptr) {
            out = static_cast<double>(*v);
            return true;
        }
        if (const auto *v = any.GetAsConst<uint32_t>(); v != nullptr) {
            out = static_cast<double>(*v);
            return true;
        }
        return false;
    }

    bool TryExtractString(const Any &any, std::string &out)
    {
        if (!any) {
            return false;
        }
        if (const auto *v = any.GetAsConst<std::string>(); v != nullptr) {
            out = *v;
            return true;
        }
        if (const auto *v = any.GetAsConst<std::string_view>(); v != nullptr) {
            out = std::string(*v);
            return true;
        }
        if (const auto *v = any.GetAsConst<const char *>(); v != nullptr && *v != nullptr) {
            out = *v;
            return true;
        }
        return false;
    }

    void AddStringMember(JsonValue &obj, const char *key, std::string_view val, JsonAlloc &alloc)
    {
        JsonValue v;
        v.SetString(val.data(), static_cast<rapidjson::SizeType>(val.size()), alloc);
        obj.AddMember(rapidjson::StringRef(key), v, alloc);
    }

    JsonValue BuildSchemaForTypeInfo(const TypeInfoRT        *info,
                                     const McpSchemaOptions  &options,
                                     uint32_t                 depth,
                                     std::unordered_set<Uuid> &visited,
                                     JsonAlloc               &alloc);

    JsonValue BuildSchemaForTypeNode(const TypeNode          &node,
                                     const McpSchemaOptions  &options,
                                     uint32_t                 depth,
                                     std::unordered_set<Uuid> &visited,
                                     JsonAlloc               &alloc)
    {
        JsonValue schema(rapidjson::kObjectType);
        if (node.info == nullptr) {
            AddStringMember(schema, "type", "object", alloc);
            return schema;
        }

        const auto *staticInfo = node.info->staticInfo;
        if (staticInfo != nullptr && staticInfo->isEnum) {
            if (!node.enums.empty()) {
                JsonValue enumNames(rapidjson::kArrayType);
                JsonValue enumValues(rapidjson::kObjectType);
                for (const auto &entry : node.enums) {
                    const uint64_t         rawInt = entry.first;
                    const std::string_view label  = entry.second;

                    JsonValue nameVal;
                    nameVal.SetString(label.data(), static_cast<rapidjson::SizeType>(label.size()), alloc);
                    enumNames.PushBack(nameVal, alloc);

                    JsonValue keyVal;
                    keyVal.SetString(label.data(), static_cast<rapidjson::SizeType>(label.size()), alloc);
                    JsonValue rawVal;
                    if (staticInfo->isSigned) {
                        rawVal.SetInt64(static_cast<int64_t>(rawInt));
                    } else {
                        rawVal.SetUint64(rawInt);
                    }
                    enumValues.AddMember(keyVal, rawVal, alloc);
                }
                AddStringMember(schema, "type", "string", alloc);
                schema.AddMember("enum", enumNames, alloc);
                schema.AddMember("x-enumValues", enumValues, alloc);
            } else {
                AddStringMember(schema, "type", "integer", alloc);
            }
            AddStringMember(schema, "x-skyType", node.info->name, alloc);
            return schema;
        }

        if (depth >= options.maxDepth || visited.find(node.info->registeredId) != visited.end()) {
            AddStringMember(schema, "type", "object", alloc);
            AddStringMember(schema, "x-recursiveRef", node.info->name, alloc);
            return schema;
        }

        visited.insert(node.info->registeredId);

        AddStringMember(schema, "type", "object", alloc);
        AddStringMember(schema, "x-skyType", node.info->name, alloc);
        JsonValue properties(rapidjson::kObjectType);

        for (const auto &entry : node.members) {
            const auto &member   = entry.second;
            const bool  writable = (member.setterFn != nullptr) || (!member.isConst && member.addressFn != nullptr);
            bool        propReadOnly = !writable;
            if (const auto roIt = member.properties.find(static_cast<uint32_t>(CommonPropertyKey::READONLY));
                roIt != member.properties.end()) {
                if (const auto *b = roIt->second.GetAsConst<bool>(); b != nullptr && *b) {
                    propReadOnly = true;
                }
            }
            if (propReadOnly && !options.includeReadOnly) {
                continue;
            }

            JsonValue propSchema = BuildSchemaForTypeInfo(member.info, options, depth + 1, visited, alloc);

            if (propReadOnly && !propSchema.HasMember("readOnly")) {
                propSchema.AddMember("readOnly", true, alloc);
            }

            if (const auto it = member.properties.find(static_cast<uint32_t>(CommonPropertyKey::LABEL));
                it != member.properties.end()) {
                std::string label;
                if (TryExtractString(it->second, label) && !label.empty()) {
                    AddStringMember(propSchema, "title", label, alloc);
                }
            }
            if (const auto it = member.properties.find(static_cast<uint32_t>(CommonPropertyKey::TOOLTIP));
                it != member.properties.end()) {
                std::string tip;
                if (TryExtractString(it->second, tip) && !tip.empty()) {
                    AddStringMember(propSchema, "description", tip, alloc);
                }
            }
            if (const auto it = member.properties.find(static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN));
                it != member.properties.end()) {
                double val = 0.0;
                if (TryExtractDouble(it->second, val)) {
                    propSchema.AddMember("minimum", val, alloc);
                }
            }
            if (const auto it = member.properties.find(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX));
                it != member.properties.end()) {
                double val = 0.0;
                if (TryExtractDouble(it->second, val)) {
                    propSchema.AddMember("maximum", val, alloc);
                }
            }
            if (const auto it = member.properties.find(static_cast<uint32_t>(CommonPropertyKey::RANGE_STEP));
                it != member.properties.end()) {
                double val = 0.0;
                if (TryExtractDouble(it->second, val) && val > 0.0) {
                    propSchema.AddMember("multipleOf", val, alloc);
                }
            }
            if (const auto it = member.properties.find(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE));
                it != member.properties.end()) {
                std::string assetType;
                if (TryExtractString(it->second, assetType) && !assetType.empty()) {
                    AddStringMember(propSchema, "x-assetType", assetType, alloc);
                }
            }
            if (const auto it = member.properties.find(static_cast<uint32_t>(CommonPropertyKey::CATEGORY));
                it != member.properties.end()) {
                std::string cat;
                if (TryExtractString(it->second, cat) && !cat.empty()) {
                    AddStringMember(propSchema, "x-category", cat, alloc);
                }
            }

            JsonValue memberKey;
            memberKey.SetString(entry.first.data(), static_cast<rapidjson::SizeType>(entry.first.size()), alloc);
            properties.AddMember(memberKey, propSchema, alloc);
        }

        schema.AddMember("properties", properties, alloc);
        visited.erase(node.info->registeredId);
        return schema;
    }

    JsonValue BuildSchemaForTypeInfo(const TypeInfoRT        *info,
                                     const McpSchemaOptions  &options,
                                     uint32_t                 depth,
                                     std::unordered_set<Uuid> &visited,
                                     JsonAlloc               &alloc)
    {
        JsonValue schema(rapidjson::kObjectType);
        if (info == nullptr || info->staticInfo == nullptr) {
            return schema;
        }

        const auto *staticInfo = info->staticInfo;
        if (IsStringLikeType(info)) {
            AddStringMember(schema, "type", "string", alloc);
            if (sky::detail::SameTypeInfo(info, TypeInfo<Uuid>::RtInfo())) {
                AddStringMember(schema, "format", "uuid", alloc);
            }
            return schema;
        }
        if (staticInfo->primitiveKind == PrimitiveKind::BOOL) {
            AddStringMember(schema, "type", "boolean", alloc);
            return schema;
        }
        if (staticInfo->primitiveKind == PrimitiveKind::FLOAT || staticInfo->primitiveKind == PrimitiveKind::DOUBLE) {
            AddStringMember(schema, "type", "number", alloc);
            return schema;
        }
        if (staticInfo->isEnum) {
            if (const auto *enumNode = GetTypeNode(info); enumNode != nullptr) {
                return BuildSchemaForTypeNode(*enumNode, options, depth, visited, alloc);
            }
            AddStringMember(schema, "type", "integer", alloc);
            return schema;
        }
        if (staticInfo->isInteger) {
            AddStringMember(schema, "type", "integer", alloc);
            return schema;
        }

        if (const auto *cInfo = info->containerInfo; cInfo != nullptr) {
            if (depth >= options.maxDepth) {
                AddStringMember(schema, "type", "object", alloc);
                return schema;
            }
            if (cInfo->optionalView != nullptr) {
                JsonValue anyOf(rapidjson::kArrayType);
                anyOf.PushBack(BuildSchemaForTypeInfo(cInfo->valueTypeInfo, options, depth + 1, visited, alloc), alloc);
                JsonValue nullSchema(rapidjson::kObjectType);
                AddStringMember(nullSchema, "type", "null", alloc);
                anyOf.PushBack(nullSchema, alloc);
                schema.AddMember("anyOf", anyOf, alloc);
                return schema;
            }
            if (cInfo->sequenceView != nullptr) {
                AddStringMember(schema, "type", "array", alloc);
                schema.AddMember("items",
                                 BuildSchemaForTypeInfo(cInfo->valueTypeInfo, options, depth + 1, visited, alloc),
                                 alloc);
                return schema;
            }
            if (cInfo->fixedArrayView != nullptr) {
                const uint64_t count = static_cast<uint64_t>(cInfo->fixedArrayView->Count());
                AddStringMember(schema, "type", "array", alloc);
                schema.AddMember("minItems", count, alloc);
                schema.AddMember("maxItems", count, alloc);
                schema.AddMember("items",
                                 BuildSchemaForTypeInfo(cInfo->valueTypeInfo, options, depth + 1, visited, alloc),
                                 alloc);
                return schema;
            }
            if (cInfo->associativeView != nullptr) {
                if (!cInfo->associativeView->IsMap()) {
                    AddStringMember(schema, "type", "array", alloc);
                    schema.AddMember("uniqueItems", true, alloc);
                    schema.AddMember("items",
                                     BuildSchemaForTypeInfo(cInfo->keyTypeInfo, options, depth + 1, visited, alloc),
                                     alloc);
                    return schema;
                }
                if (IsStringLikeType(cInfo->keyTypeInfo)) {
                    AddStringMember(schema, "type", "object", alloc);
                    schema.AddMember("additionalProperties",
                                     BuildSchemaForTypeInfo(cInfo->valueTypeInfo, options, depth + 1, visited, alloc),
                                     alloc);
                    return schema;
                }
                AddStringMember(schema, "type", "array", alloc);
                JsonValue entrySchema(rapidjson::kObjectType);
                AddStringMember(entrySchema, "type", "array", alloc);
                JsonValue prefixItems(rapidjson::kArrayType);
                prefixItems.PushBack(BuildSchemaForTypeInfo(cInfo->keyTypeInfo, options, depth + 1, visited, alloc), alloc);
                prefixItems.PushBack(BuildSchemaForTypeInfo(cInfo->valueTypeInfo, options, depth + 1, visited, alloc), alloc);
                entrySchema.AddMember("prefixItems", prefixItems, alloc);
                schema.AddMember("items", entrySchema, alloc);
                return schema;
            }
        }

        if (const auto *nestedNode = GetTypeNode(info); nestedNode != nullptr) {
            return BuildSchemaForTypeNode(*nestedNode, options, depth, visited, alloc);
        }

        AddStringMember(schema, "type", "object", alloc);
        if (!info->name.empty()) {
            AddStringMember(schema, "x-skyType", info->name, alloc);
        }
        return schema;
    }

    std::string SerializeDocument(const rapidjson::Document &doc)
    {
        rapidjson::StringBuffer                          buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        doc.Accept(writer);
        return std::string(buffer.GetString(), buffer.GetSize());
    }

} // namespace

    McpStatus McpSchemaBuilder::BuildTypeSchemaJson(std::string_view        typeName,
                                                    std::string            &outSchemaJson,
                                                    const McpSchemaOptions &options)
    {
        if (typeName.empty()) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "typeName is empty");
        }
        auto *ctx = SerializationContext::Get();
        if (ctx == nullptr) {
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "SerializationContext unavailable");
        }
        const auto *node = ctx->FindType(typeName);
        if (node == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "type '" + std::string(typeName) + "' is not registered");
        }
        return BuildTypeSchemaJson(*node, outSchemaJson, options);
    }

    McpStatus McpSchemaBuilder::BuildTypeSchemaJson(const TypeNode         &node,
                                                    std::string            &outSchemaJson,
                                                    const McpSchemaOptions &options)
    {
        if (node.info == nullptr) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "TypeNode has null TypeInfoRT");
        }

        rapidjson::Document      doc;
        auto                    &alloc = doc.GetAllocator();
        std::unordered_set<Uuid> visited;
        JsonValue                root = BuildSchemaForTypeNode(node, options, 0, visited, alloc);
        AddStringMember(root, "$schema", "https://json-schema.org/draft/2020-12/schema", alloc);
        static_cast<JsonValue &>(doc) = std::move(root);
        outSchemaJson                 = SerializeDocument(doc);
        return McpStatus::Success();
    }

    McpStatus McpSchemaBuilder::DescribeTypeJson(std::string_view        typeName,
                                                 std::string            &outDescriptionJson,
                                                 const McpSchemaOptions &options)
    {
        if (typeName.empty()) {
            return McpStatus::Error(McpErrorCode::INVALID_REQUEST, "typeName is empty");
        }
        auto *ctx = SerializationContext::Get();
        if (ctx == nullptr) {
            return McpStatus::Error(McpErrorCode::INTERNAL_ERROR, "SerializationContext unavailable");
        }
        const auto *node = ctx->FindType(typeName);
        if (node == nullptr || node->info == nullptr) {
            return McpStatus::Error(McpErrorCode::NOT_FOUND, "type '" + std::string(typeName) + "' is not registered");
        }

        rapidjson::Document      doc(rapidjson::kObjectType);
        auto                    &alloc = doc.GetAllocator();
        std::unordered_set<Uuid> visited;

        AddStringMember(doc, "name", node->info->name, alloc);
        AddStringMember(doc, "typeId", node->info->registeredId.ToString(), alloc);
        doc.AddMember("isEnum", node->info->staticInfo != nullptr && node->info->staticInfo->isEnum, alloc);

        JsonValue schema = BuildSchemaForTypeNode(*node, options, 0, visited, alloc);
        doc.AddMember("schema", schema, alloc);

        JsonValue functions(rapidjson::kArrayType);
        for (const auto &fnEntry : node->functions) {
            JsonValue fnObj(rapidjson::kObjectType);
            AddStringMember(fnObj, "name", fnEntry.first, alloc);
            fnObj.AddMember("argCount", fnEntry.second.argsNum, alloc);
            fnObj.AddMember("isConst", fnEntry.second.isConst, alloc);
            if (fnEntry.second.returnType != nullptr && !fnEntry.second.returnType->name.empty()) {
                AddStringMember(fnObj, "returnType", fnEntry.second.returnType->name, alloc);
            }
            functions.PushBack(fnObj, alloc);
        }
        doc.AddMember("functions", functions, alloc);

        outDescriptionJson = SerializeDocument(doc);
        return McpStatus::Success();
    }

} // namespace sky::mcp
