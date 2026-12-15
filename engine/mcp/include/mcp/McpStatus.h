//
// Created on 2026/12/15.
//

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace sky::mcp {

    enum class McpErrorCode : uint32_t {
        OK = 0,
        INVALID_REQUEST,
        UNAUTHORIZED,
        FORBIDDEN_TIER,
        NOT_FOUND,
        CONFLICT_STATE,
        OVERLOADED,
        TIMEOUT,
        CANCELLED,
        INTERNAL_ERROR,
        UNSUPPORTED,
        END
    };

    enum class McpPermissionTier : uint32_t {
        READ_ONLY = 0,
        EDITOR_SAFE,
        ASSET_AND_CONSOLE,
        SCRIPT_EXEC,
        END
    };

    constexpr bool IsValidMcpErrorCode(uint32_t raw)
    {
        return raw < static_cast<uint32_t>(McpErrorCode::END);
    }

    inline bool ParseMcpErrorCode(uint32_t raw, McpErrorCode &out)
    {
        if (!IsValidMcpErrorCode(raw)) {
            return false;
        }
        out = static_cast<McpErrorCode>(raw);
        return true;
    }

    constexpr std::string_view McpErrorCodeToString(McpErrorCode code)
    {
        switch (code) {
        case McpErrorCode::OK:
            return "OK";
        case McpErrorCode::INVALID_REQUEST:
            return "INVALID_REQUEST";
        case McpErrorCode::UNAUTHORIZED:
            return "UNAUTHORIZED";
        case McpErrorCode::FORBIDDEN_TIER:
            return "FORBIDDEN_TIER";
        case McpErrorCode::NOT_FOUND:
            return "NOT_FOUND";
        case McpErrorCode::CONFLICT_STATE:
            return "CONFLICT_STATE";
        case McpErrorCode::OVERLOADED:
            return "OVERLOADED";
        case McpErrorCode::TIMEOUT:
            return "TIMEOUT";
        case McpErrorCode::CANCELLED:
            return "CANCELLED";
        case McpErrorCode::INTERNAL_ERROR:
            return "INTERNAL_ERROR";
        case McpErrorCode::UNSUPPORTED:
            return "UNSUPPORTED";
        case McpErrorCode::END:
        default:
            return "UNKNOWN";
        }
    }

    constexpr bool IsValidMcpPermissionTier(uint32_t raw)
    {
        return raw < static_cast<uint32_t>(McpPermissionTier::END);
    }

    inline bool ParseMcpPermissionTier(uint32_t raw, McpPermissionTier &out)
    {
        if (!IsValidMcpPermissionTier(raw)) {
            return false;
        }
        out = static_cast<McpPermissionTier>(raw);
        return true;
    }

    constexpr std::string_view McpPermissionTierToString(McpPermissionTier tier)
    {
        switch (tier) {
        case McpPermissionTier::READ_ONLY:
            return "READ_ONLY";
        case McpPermissionTier::EDITOR_SAFE:
            return "EDITOR_SAFE";
        case McpPermissionTier::ASSET_AND_CONSOLE:
            return "ASSET_AND_CONSOLE";
        case McpPermissionTier::SCRIPT_EXEC:
            return "SCRIPT_EXEC";
        case McpPermissionTier::END:
        default:
            return "UNKNOWN";
        }
    }

    constexpr bool IsTierAllowed(McpPermissionTier activeTier, McpPermissionTier requiredTier)
    {
        const auto activeRaw   = static_cast<uint32_t>(activeTier);
        const auto requiredRaw = static_cast<uint32_t>(requiredTier);
        return IsValidMcpPermissionTier(activeRaw) && IsValidMcpPermissionTier(requiredRaw) && activeRaw >= requiredRaw;
    }

    struct McpStatus {
        McpErrorCode code = McpErrorCode::OK;
        std::string  message;
        std::string  detailJson;

        bool Ok() const
        {
            return code == McpErrorCode::OK;
        }

        explicit operator bool() const
        {
            return Ok();
        }

        static McpStatus Success()
        {
            return {};
        }

        static McpStatus Error(McpErrorCode inCode, std::string inMessage, std::string inDetailJson = {})
        {
            McpStatus status;
            status.code       = IsValidMcpErrorCode(static_cast<uint32_t>(inCode)) ? inCode : McpErrorCode::INTERNAL_ERROR;
            status.message    = std::move(inMessage);
            status.detailJson = std::move(inDetailJson);
            return status;
        }
    };

} // namespace sky::mcp
