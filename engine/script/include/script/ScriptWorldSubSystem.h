//
// Created on 2026/12/15.
//

#pragma once

#include <framework/world/World.h>
#include <script/ScriptStatus.h>

#include <cstdint>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky::script {

    class IScriptBackend;
    class IScriptRuntime;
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
        struct ComponentSlot {
            ScriptComponent *component        = nullptr;
            bool             alive            = true;
            uint64_t         cachedGeneration = 0;
            IScriptBackend  *cachedBackend    = nullptr;
            IScriptRuntime  *cachedRuntime    = nullptr;
        };

        static IScriptBackend *ResolveBackend(std::string_view languageId, std::string_view scriptPath);
        IScriptRuntime        *ResolveCachedRuntime(ComponentSlot &slot);
        void                   ReloadComponentModule(ComponentSlot &slot);
        void                   EnsureComponentStarted(const std::shared_ptr<ComponentSlot> &slot);
        void                   TeardownComponent(ScriptComponent &component);
        void                   TeardownAll(bool preserveEditorTickers);

        World                                                          *ownerWorld = nullptr;
        std::vector<std::shared_ptr<ComponentSlot>>                     slots;
        std::unordered_map<ScriptComponent *, std::shared_ptr<ComponentSlot>> slotIndex;
        bool                                                            simulating = false;
    };

} // namespace sky::script
