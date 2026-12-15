//
// Created on 2026/12/15.
//

#pragma once

#include <mcp/McpStatus.h>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace sky::mcp {

    struct McpToolDesc {
        std::string       name;
        std::string       description;
        std::string       inputSchemaJson = R"({"type":"object","properties":{}})";
        McpPermissionTier requiredTier    = McpPermissionTier::READ_ONLY;
        bool              readOnlyHint    = true;
        bool              destructiveHint = false;
        bool              idempotentHint  = true;
        bool              isAsync         = false;
    };

    struct McpResourceDesc {
        std::string       uri;
        bool              isTemplate   = false;
        std::string       name;
        std::string       description;
        std::string       mimeType     = "application/json";
        McpPermissionTier requiredTier = McpPermissionTier::READ_ONLY;
    };

    struct McpToolInvocation {
        uint64_t          requestId     = 0;
        std::string       toolName;
        std::string       argumentsJson = "{}";
        McpPermissionTier activeTier    = McpPermissionTier::READ_ONLY;
    };

    struct McpToolResult {
        McpStatus   status;
        std::string contentJson;
        std::string textContent;
        std::string mimeType = "application/json";

        static McpToolResult OkJson(std::string json)
        {
            McpToolResult res;
            res.status      = McpStatus::Success();
            res.contentJson = std::move(json);
            res.mimeType    = "application/json";
            return res;
        }

        static McpToolResult OkText(std::string text, std::string mime = "text/plain")
        {
            McpToolResult res;
            res.status      = McpStatus::Success();
            res.textContent = std::move(text);
            res.mimeType    = std::move(mime);
            return res;
        }

        static McpToolResult FromError(McpStatus err)
        {
            McpToolResult res;
            res.status = std::move(err);
            return res;
        }
    };

    struct McpResourceReadRequest {
        uint64_t                                     requestId  = 0;
        std::string                                  uri;
        std::unordered_map<std::string, std::string> pathParams;
        McpPermissionTier                            activeTier = McpPermissionTier::READ_ONLY;
    };

    struct McpResourceResult {
        McpStatus   status;
        std::string uri;
        std::string mimeType = "application/json";
        std::string content;
        bool        isBinaryBase64 = false;

        static McpResourceResult Ok(std::string inUri, std::string inContent, std::string inMime = "application/json")
        {
            McpResourceResult res;
            res.status   = McpStatus::Success();
            res.uri      = std::move(inUri);
            res.content  = std::move(inContent);
            res.mimeType = std::move(inMime);
            return res;
        }

        static McpResourceResult FromError(std::string inUri, McpStatus err)
        {
            McpResourceResult res;
            res.status = std::move(err);
            res.uri    = std::move(inUri);
            return res;
        }
    };

    using McpContinuation    = std::function<void(McpToolResult)>;
    using McpToolHandler     = std::function<void(const McpToolInvocation &, McpContinuation)>;
    using McpResourceHandler = std::function<McpResourceResult(const McpResourceReadRequest &)>;

} // namespace sky::mcp
