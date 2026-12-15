//
// Created on 2026/12/15.
//

#pragma once

#include <framework/world/Component.h>
#include <script/IScriptInstance.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sky::script {

    class ScriptWorldSubSystem;

    struct ScriptPropertyOverride {
        std::string name;
        std::string valueJson;
    };

    struct ScriptComponentData {
        std::string                         languageId;
        std::string                         scriptPath;
        std::string                         moduleName;
        std::string                         className;
        bool                                enabled      = true;
        bool                                tickInEditor = false;
        std::vector<ScriptPropertyOverride> propertyOverrides;
    };

    // Backend-neutral actor script component driven by ScriptWorldSubSystem on main-thread safe points.
    class ScriptComponent : public ComponentAdaptor<ScriptComponentData> {
    public:
        ScriptComponent()           = default;
        ~ScriptComponent() override = default;

        static void Reflect(SerializationContext *context);

        COMPONENT_RUNTIME_INFO(ScriptComponent)

        void OnAttachToWorld() override;
        void OnDetachFromWorld() override;
        void OnDataChanged(std::string_view fieldName = {}) override;

        IScriptInstance        *GetInstance() const;
        const ScriptDiagnostic &GetLastDiagnostic() const;
        bool                    IsStarted() const;
        bool                    IsStartupAttempted() const;
        bool                    IsReloadPending() const;

        // Defers reload to the next ScriptWorldSubSystem::Tick safe point.
        void RequestReload();

    private:
        friend class ScriptWorldSubSystem;

        void BindInstance(std::unique_ptr<IScriptInstance> inInstance);
        void UnbindInstance();
        void SetStarted(bool value);
        void SetStartupAttempted(bool value);
        void SetLastDiagnostic(ScriptDiagnostic diag);
        void ClearReloadPending();

        std::unique_ptr<IScriptInstance> instance;
        ScriptDiagnostic                 lastDiagnostic;
        bool                             started          = false;
        bool                             startupAttempted = false;
        bool                             reloadPending    = false;
    };

} // namespace sky::script
