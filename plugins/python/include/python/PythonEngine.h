//
// Created by blues on 2024/6/2.
//

#pragma once

#include <core/environment/Singleton.h>
#include <script/IScriptBackend.h>

#include <atomic>
#include <string>
#include <string_view>

struct _ts;
typedef struct _ts PyThreadState;

namespace sky::py {

    class PythonEngine : public Singleton<PythonEngine>, public script::IScriptRuntime {
    public:
        PythonEngine();
        ~PythonEngine() override = default;

        const script::ScriptBackendDesc &GetDesc() const override;
        bool                             IsInitialized() const override
        {
            return isInited.load(std::memory_order_acquire);
        }

        script::ScriptDiagnostic Init(const script::ScriptRuntimeConfig &config) override;
        bool                     Init();
        void                     Shutdown() override;

        script::ScriptDiagnostic EvalString(std::string_view source, std::string_view sourceName = "<string>") override;
        script::ScriptDiagnostic RunFile(std::string_view path) override;
        script::ScriptDiagnostic LoadModule(std::string_view moduleName) override;
        script::ScriptDiagnostic ReloadModule(std::string_view moduleId) override;
        script::ScriptDiagnostic InvokeGlobal(std::string_view     entryPoint,
                                              std::span<const Any> args,
                                              Any                 *outResult = nullptr) override;
        script::ScriptDiagnostic SetGlobal(std::string_view name, const script::ScriptObject &value) override;
        script::ScriptDiagnostic GetGlobal(std::string_view name, Any &outValue) override;
        script::ScriptDiagnostic CreateInstance(const script::ScriptInstanceDesc         &desc,
                                                std::unique_ptr<script::IScriptInstance> &outInstance) override;
        void                     CollectGarbage() override;

        bool RunString(std::string_view source);

        bool IsInited() const
        {
            return isInited.load(std::memory_order_acquire);
        }

        uint64_t GetSessionGeneration() const
        {
            return sessionGeneration.load(std::memory_order_acquire);
        }

    private:
        static std::string ResolveHome(std::string_view configHome);

        script::ScriptBackendDesc desc;
        PyThreadState            *savedThreadState = nullptr;
        std::atomic<bool>         isInited{false};
        std::atomic<uint64_t>     sessionGeneration{0};
    };

    class PythonBackend final : public script::IScriptBackend {
    public:
        const script::ScriptBackendDesc &GetDesc() const override;
        script::IScriptRuntime          *GetDefaultRuntime() override;
    };

} // namespace sky::py
