//
// Created on 2026/12/14.
//

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sky::script {

    enum class ScriptErrorCode : uint8_t {
        OK = 0,
        NOT_INITIALIZED,
        ALREADY_INITIALIZED,
        BACKEND_NOT_FOUND,
        INVALID_ARGUMENT,
        TYPE_NOT_FOUND,
        MEMBER_NOT_FOUND,
        FUNCTION_NOT_FOUND,
        READ_ONLY,
        TYPE_MISMATCH,
        OVERFLOW_RANGE,
        OUT_OF_RANGE,
        IO_ERROR,
        COMPILE_ERROR,
        RUNTIME_ERROR,
        STALE_HANDLE,
        UNSUPPORTED,
        INTERNAL_ERROR,
        END
    };

    enum class ScriptExecutionModel : uint8_t {
        INTERPRETED = 0,
        JIT_MANAGED,
        AOT_NATIVE,
        WASM_SANDBOX,
        END
    };

    enum class ScriptCapabilities : uint32_t {
        NONE              = 0,
        EVAL_STRING       = 1u << 0,
        RUN_FILE          = 1u << 1,
        LOAD_MODULE       = 1u << 2,
        HOT_RELOAD        = 1u << 3,
        MULTI_CONTEXT     = 1u << 4,
        REFLECTION_BRIDGE = 1u << 5,
        STATIC_C_ABI      = 1u << 6,
        DEBUGGER          = 1u << 7,
    };

    constexpr uint32_t SCRIPT_CAPABILITIES_VALID_MASK =
        static_cast<uint32_t>(ScriptCapabilities::EVAL_STRING) |
        static_cast<uint32_t>(ScriptCapabilities::RUN_FILE) |
        static_cast<uint32_t>(ScriptCapabilities::LOAD_MODULE) |
        static_cast<uint32_t>(ScriptCapabilities::HOT_RELOAD) |
        static_cast<uint32_t>(ScriptCapabilities::MULTI_CONTEXT) |
        static_cast<uint32_t>(ScriptCapabilities::REFLECTION_BRIDGE) |
        static_cast<uint32_t>(ScriptCapabilities::STATIC_C_ABI) |
        static_cast<uint32_t>(ScriptCapabilities::DEBUGGER);

    inline constexpr ScriptCapabilities operator|(ScriptCapabilities lhs, ScriptCapabilities rhs)
    {
        return static_cast<ScriptCapabilities>(static_cast<uint32_t>(lhs) | static_cast<uint32_t>(rhs));
    }

    inline constexpr ScriptCapabilities operator&(ScriptCapabilities lhs, ScriptCapabilities rhs)
    {
        return static_cast<ScriptCapabilities>(static_cast<uint32_t>(lhs) & static_cast<uint32_t>(rhs));
    }

    inline constexpr bool HasCapability(ScriptCapabilities flags, ScriptCapabilities cap)
    {
        return (static_cast<uint32_t>(flags) & static_cast<uint32_t>(cap)) != 0;
    }

    struct ScriptDiagnostic {
        ScriptErrorCode code = ScriptErrorCode::OK;
        std::string     message;
        std::string     sourceName;
        uint32_t        line = 0;
        std::string     traceback;

        bool Ok() const
        {
            return code == ScriptErrorCode::OK;
        }

        explicit operator bool() const
        {
            return Ok();
        }

        static ScriptDiagnostic Success()
        {
            return {};
        }

        static ScriptDiagnostic Error(ScriptErrorCode  inCode,
                                      std::string_view inMessage,
                                      std::string_view inSourceName = {},
                                      uint32_t         inLine       = 0,
                                      std::string_view inTraceback  = {})
        {
            ScriptDiagnostic diag;
            diag.code       = inCode;
            diag.message    = std::string(inMessage);
            diag.sourceName = std::string(inSourceName);
            diag.line       = inLine;
            diag.traceback  = std::string(inTraceback);
            return diag;
        }
    };

    struct ScriptBackendDesc {
        std::string              languageId;
        std::string              displayName;
        ScriptExecutionModel     executionModel = ScriptExecutionModel::INTERPRETED;
        ScriptCapabilities       capabilities   = ScriptCapabilities::NONE;
        std::vector<std::string> fileExtensions;
    };

    struct ScriptRuntimeConfig {
        std::string              runtimeHome;
        std::vector<std::string> searchPaths;
        std::string              entryAssembly;
        bool                     enableDebug = false;
    };

} // namespace sky::script
