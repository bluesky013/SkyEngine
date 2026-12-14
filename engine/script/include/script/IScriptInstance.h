//
// Created on 2026/12/15.
//

#pragma once

#include <script/ScriptStatus.h>

#include <string>
#include <string_view>

namespace sky {
    class Actor;
    class Any;
    class World;
} // namespace sky

namespace sky::script {

    struct ScriptInstanceDesc {
        std::string languageId;
        std::string scriptPath;
        std::string moduleName;
        std::string className;
    };

    // Backend-neutral live behavior instance bound to a World Actor.
    class IScriptInstance {
    public:
        IScriptInstance()          = default;
        virtual ~IScriptInstance() = default;

        virtual std::string_view GetLanguageId() const = 0;
        virtual bool             IsValid() const       = 0;

        virtual ScriptDiagnostic OnCreate(World *world, Actor *actor)                 = 0;
        virtual ScriptDiagnostic OnStart()                                            = 0;
        virtual ScriptDiagnostic OnTick(float deltaTime)                              = 0;
        virtual void             OnDestroy()                                          = 0;
        virtual ScriptDiagnostic SetProperty(std::string_view name, const Any &value) = 0;
        virtual ScriptDiagnostic GetProperty(std::string_view name, Any &outValue) const = 0;
    };

} // namespace sky::script
