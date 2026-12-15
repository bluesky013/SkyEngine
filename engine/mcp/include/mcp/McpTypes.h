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
#include <vector>

namespace sky::mcp {

    enum class McpContentKind : uint8_t {
        TEXT = 0,
        IMAGE,
        RESOURCE_LINK,
        END
    };

    constexpr bool IsValidMcpContentKind(uint32_t raw)
    {
        return raw < static_cast<uint32_t>(McpContentKind::END);
    }

    struct McpContentBlock {
        McpContentKind kind = McpContentKind::TEXT;
        std::string    textOrBase64;
        std::string    mimeType = "text/plain";
        std::string    uri;
    };

    struct McpToolDesc {
        std::string       name;
        std::string       description;
        std::string       inputSchemaJson = R"({"type":"object","properties":{}})";
        McpPermissionTier requiredTier    = McpPermissionTier::READ_ONLY;
        bool              readOnlyHint    = true;
        bool              destructiveHint = false;
        bool              idempotentHint  = true;
        bool              isAsync         = false;
        uint32_t          timeoutMs       = 10000;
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
        McpStatus                    status;
        std::vector<McpContentBlock> content;
        std::string                  contentJson;
        std::string                  textContent;
        std::string                  mimeType = "application/json";

        static McpToolResult OkJson(std::string json)
        {
            McpToolResult res;
            res.status      = McpStatus::Success();
            res.contentJson = std::move(json);
            res.mimeType    = "application/json";
            McpContentBlock block;
            block.kind         = McpContentKind::TEXT;
            block.textOrBase64 = res.contentJson;
            block.mimeType     = "application/json";
            res.content.push_back(std::move(block));
            return res;
        }

        static McpToolResult OkText(std::string text, std::string mime = "text/plain")
        {
            McpToolResult res;
            res.status      = McpStatus::Success();
            res.textContent = std::move(text);
            res.mimeType    = std::move(mime);
            McpContentBlock block;
            block.kind         = McpContentKind::TEXT;
            block.textOrBase64 = res.textContent;
            block.mimeType     = res.mimeType;
            res.content.push_back(std::move(block));
            return res;
        }

        static McpToolResult OkImage(std::string base64Data,
                                     std::string mime         = "image/png",
                                     std::string metadataJson = {})
        {
            McpToolResult res;
            res.status      = McpStatus::Success();
            res.mimeType    = mime;
            res.contentJson = metadataJson;

            McpContentBlock imageBlock;
            imageBlock.kind         = McpContentKind::IMAGE;
            imageBlock.textOrBase64 = std::move(base64Data);
            imageBlock.mimeType     = std::move(mime);
            res.content.push_back(std::move(imageBlock));

            if (!metadataJson.empty()) {
                McpContentBlock metaBlock;
                metaBlock.kind         = McpContentKind::TEXT;
                metaBlock.textOrBase64 = std::move(metadataJson);
                metaBlock.mimeType     = "application/json";
                res.content.push_back(std::move(metaBlock));
            }
            return res;
        }

        static McpToolResult OkBlocks(std::vector<McpContentBlock> blocks, std::string structuredJson = {})
        {
            McpToolResult res;
            res.status      = McpStatus::Success();
            res.content     = std::move(blocks);
            res.contentJson = std::move(structuredJson);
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
