//
// Created on 2026/12/15.
//

#pragma once

#include <framework/serialization/Any.h>
#include <mcp/McpStatus.h>
#include <rapidjson/document.h>
#include <script/ScriptValue.h>

#include <cstdint>

namespace sky::mcp {

    // Serializes a reflected ScriptObject (primitives, enums, structs, containers) to a RapidJSON Value.
    McpStatus ScriptObjectToJsonValue(const script::ScriptObject        &object,
                                      rapidjson::Value                  &outValue,
                                      rapidjson::Document::AllocatorType &alloc,
                                      uint32_t                           depth = 0);

    // Converts a RapidJSON Value to a strongly typed Any matching targetInfo via ScriptReflectionBridge.
    McpStatus JsonValueToAny(const rapidjson::Value &jsonVal, const TypeInfoRT *targetInfo, Any &outAny);

} // namespace sky::mcp
