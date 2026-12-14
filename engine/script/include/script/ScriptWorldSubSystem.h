//
// Created on 2026/12/15.
//

#pragma once

#include <framework/world/World.h>
#include <script/ScriptStatus.h>

#include <string_view>
#include <vector>

namespace sky::script {

    class IScriptBackend;
    class ScriptComponent;

    // World-level orchestrator that instantiates, ticks, reloads, and tears down ScriptComponents.
    class ScriptWorldSubSystem : public IWorldSubSystem {
    public:
        static constexpr const char *SUBSYSTEM_NAME = "Script";

        ScriptWorldSubSystem()           = default;
        ~ScriptWorldSubSystem() override = default;

        static void RegisterWorldSubSystem();
        static void UnregisterWorldSubSystem();

        void OnAttachToWorld(World &world) override;
        void OnDetachFromWorld(World &world) override;
        void OnWorldReset(World &world) override;

        void StartSimulation() override;
        void StopSimulation() override;
        void Tick(float time) override;

        void RegisterComponent(ScriptComponent *component);
        void UnregisterComponent(ScriptComponent *component);

        bool   IsSimulating() const;
        size_t GetComponentCount() const;

    private:
        static IScriptBackend *ResolveBackend(std::string_view languageId, std::string_view scriptPath);
        void                   EnsureComponentStarted(ScriptComponent &component);
        void                   TeardownComponent(ScriptComponent &component);
        void                   TeardownAll(bool preserveEditorTickers);

        World                          *ownerWorld = nullptr;
        std::vector<ScriptComponent *>  components;
        bool                            simulating = false;
    };

} // namespace sky::script
