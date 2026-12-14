//
// Created on 2026/12/14.
//

#pragma once

#include <script/IScriptInstance.h>
#include <script/ScriptStatus.h>

#include <memory>
#include <span>
#include <string_view>

namespace sky {
    class Any;
} // namespace sky

namespace sky::script {

    class ScriptObject;

    // Active execution context (e.g. CPython interpreter, Mono AppDomain, or Lua VM).
    class IScriptRuntime {
    public:
        IScriptRuntime()          = default;
        virtual ~IScriptRuntime() = default;

        virtual const ScriptBackendDesc &GetDesc() const = 0;
        virtual bool                     IsInitialized() const = 0;

        virtual ScriptDiagnostic Init(const ScriptRuntimeConfig &config) = 0;
        virtual void             Shutdown()                              = 0;
        virtual void             Tick(float deltaTime)
        {
            (void)deltaTime;
        }

        virtual ScriptDiagnostic EvalString(std::string_view source, std::string_view sourceName = "<string>")
        {
            (void)source;
            (void)sourceName;
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "EvalString is not supported by this backend");
        }

        virtual ScriptDiagnostic RunFile(std::string_view path)
        {
            (void)path;
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "RunFile is not supported by this backend");
        }

        virtual ScriptDiagnostic LoadModule(std::string_view modulePathOrName)
        {
            (void)modulePathOrName;
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "LoadModule is not supported by this backend");
        }

        virtual ScriptDiagnostic InvokeGlobal(std::string_view     entryPoint,
                                              std::span<const Any> args,
                                              Any                 *outResult = nullptr)
        {
            (void)entryPoint;
            (void)args;
            (void)outResult;
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "InvokeGlobal is not supported by this backend");
        }

        virtual ScriptDiagnostic ReloadModule(std::string_view moduleId)
        {
            (void)moduleId;
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "ReloadModule is not supported by this backend");
        }

        virtual ScriptDiagnostic SetGlobal(std::string_view name, const ScriptObject &value)
        {
            (void)name;
            (void)value;
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "SetGlobal is not supported by this backend");
        }

        virtual ScriptDiagnostic GetGlobal(std::string_view name, Any &outValue)
        {
            (void)name;
            (void)outValue;
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "GetGlobal is not supported by this backend");
        }

        virtual ScriptDiagnostic CreateInstance(const ScriptInstanceDesc         &desc,
                                                std::unique_ptr<IScriptInstance> &outInstance)
        {
            (void)desc;
            (void)outInstance;
            return ScriptDiagnostic::Error(ScriptErrorCode::UNSUPPORTED, "CreateInstance is not supported by this backend");
        }

        virtual void CollectGarbage()
        {
        }
    };

    // Language backend registered by a plugin into ScriptBackendRegistry.
    class IScriptBackend {
    public:
        IScriptBackend()          = default;
        virtual ~IScriptBackend() = default;

        virtual const ScriptBackendDesc &GetDesc() const     = 0;
        virtual IScriptRuntime          *GetDefaultRuntime() = 0;

        // Returns nullptr when the backend does not advertise MULTI_CONTEXT.
        virtual std::unique_ptr<IScriptRuntime> CreateRuntime()
        {
            return nullptr;
        }
    };

} // namespace sky::script
