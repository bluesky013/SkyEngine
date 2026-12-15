//
// Created on 2026/12/15.
//

#pragma once

#include <framework/serialization/SerializationContext.h>
#include <mcp/McpStatus.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace sky::mcp {

    struct McpSchemaOptions {
        uint32_t maxDepth       = 8;
        bool     includeReadOnly = true;
    };

    // Builds JSON Schema Draft 2020-12 documents directly from SerializationContext metadata.
    class McpSchemaBuilder {
    public:
        static McpStatus BuildTypeSchemaJson(std::string_view        typeName,
                                             std::string            &outSchemaJson,
                                             const McpSchemaOptions &options = {});

        static McpStatus BuildTypeSchemaJson(const TypeNode         &node,
                                             std::string            &outSchemaJson,
                                             const McpSchemaOptions &options = {});

        static McpStatus DescribeTypeJson(std::string_view        typeName,
                                          std::string            &outDescriptionJson,
                                          const McpSchemaOptions &options = {});
    };

} // namespace sky::mcp
