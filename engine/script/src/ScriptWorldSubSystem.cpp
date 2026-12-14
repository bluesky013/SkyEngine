//
// Created on 2026/12/15.
//

#include <script/ScriptWorldSubSystem.h>

#include <core/logger/Logger.h>
#include <core/name/Name.h>
#include <framework/world/Actor.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <script/IScriptBackend.h>
#include <script/ScriptBackendRegistry.h>
#include <script/ScriptComponent.h>

#include <algorithm>
#include <unordered_set>

static const char *TAG = "ScriptWorldSubSystem";

namespace sky::script {
namespace {

    std::string_view ExtractExtension(std::string_view path)
    {
        const size_t dot = path.rfind('.');
        if (dot == std::string_view::npos) {
            return {};
        }
        const size_t slash = path.find_last_of("/\\");
        if (slash != std::string_view::npos && dot < slash) {
            return {};
        }
        return path.substr(dot);
    }

} // namespace

    void ScriptWorldSubSystem::RegisterWorldSubSystem()
    {
        WorldSubSystemRegistration reg;
        reg.factory = [](World &, const Any &) -> std::unique_ptr<IWorldSubSystem> {
            return std::make_unique<ScriptWorldSubSystem>();
        };
        WorldSubSystemRegistry::Get().Register(Name(SUBSYSTEM_NAME), std::move(reg));
    }

    void ScriptWorldSubSystem::UnregisterWorldSubSystem()
    {
        WorldSubSystemRegistry::Get().Unregister(Name(SUBSYSTEM_NAME));
    }

    void ScriptWorldSubSystem::OnAttachToWorld(World &world)
    {
        ownerWorld = &world;
        simulating = world.IsSimulating();
        for (const auto &actorPtr : world.GetActors()) {
            if (actorPtr == nullptr) {
                continue;
            }
            if (auto *comp = actorPtr->GetComponent<ScriptComponent>(); comp != nullptr) {
                RegisterComponent(comp);
            }
        }
    }

    void ScriptWorldSubSystem::OnDetachFromWorld(World &)
    {
        TeardownAll(false);
        components.clear();
        ownerWorld = nullptr;
        simulating = false;
    }

    void ScriptWorldSubSystem::OnWorldReset(World &)
    {
        TeardownAll(false);
        components.clear();
    }

    void ScriptWorldSubSystem::StartSimulation()
    {
        simulating = true;
        const auto snapshot = components;
        for (auto *comp : snapshot) {
            if (comp != nullptr && std::find(components.begin(), components.end(), comp) != components.end()) {
                EnsureComponentStarted(*comp);
            }
        }
    }

    void ScriptWorldSubSystem::StopSimulation()
    {
        simulating = false;
        TeardownAll(true);
    }

    void ScriptWorldSubSystem::Tick(float time)
    {
        std::unordered_set<IScriptRuntime *> activeRuntimes;
        const auto                           snapshot = components;

        for (auto *comp : snapshot) {
            if (comp == nullptr || std::find(components.begin(), components.end(), comp) == components.end()) {
                continue;
            }

            if (comp->IsReloadPending()) {
                TeardownComponent(*comp);
                comp->ClearReloadPending();
            }

            const auto &data = comp->GetData();
            if (!data.enabled) {
                if (comp->GetInstance() != nullptr) {
                    TeardownComponent(*comp);
                }
                continue;
            }

            if (!simulating && !data.tickInEditor) {
                continue;
            }

            if (!comp->IsStarted() && !comp->IsStartupAttempted()) {
                EnsureComponentStarted(*comp);
            }

            if (auto *instance = comp->GetInstance(); instance != nullptr && comp->IsStarted()) {
                const std::string classNameCopy  = data.className;
                const std::string languageIdCopy = data.languageId;
                const std::string scriptPathCopy = data.scriptPath;
                const auto        diag           = instance->OnTick(time);
                const bool        stillAlive =
                    std::find(components.begin(), components.end(), comp) != components.end();
                if (!diag) {
                    if (stillAlive) {
                        comp->SetLastDiagnostic(diag);
                    }
                    LOG_E(TAG, "script tick failed (%s): %s", classNameCopy.c_str(), diag.message.c_str());
                }
                if (auto *backend = ResolveBackend(languageIdCopy, scriptPathCopy); backend != nullptr) {
                    if (auto *runtime = backend->GetDefaultRuntime(); runtime != nullptr) {
                        activeRuntimes.insert(runtime);
                    }
                }
            }
        }

        for (auto *runtime : activeRuntimes) {
            runtime->Tick(time);
        }
    }

    void ScriptWorldSubSystem::RegisterComponent(ScriptComponent *component)
    {
        if (component == nullptr) {
            return;
        }
        if (std::find(components.begin(), components.end(), component) != components.end()) {
            return;
        }
        components.push_back(component);
        if (simulating || component->GetData().tickInEditor) {
            EnsureComponentStarted(*component);
        }
    }

    void ScriptWorldSubSystem::UnregisterComponent(ScriptComponent *component)
    {
        if (component == nullptr) {
            return;
        }
        TeardownComponent(*component);
        components.erase(std::remove(components.begin(), components.end(), component), components.end());
    }

    bool ScriptWorldSubSystem::IsSimulating() const
    {
        return simulating;
    }

    size_t ScriptWorldSubSystem::GetComponentCount() const
    {
        return components.size();
    }

    IScriptBackend *ScriptWorldSubSystem::ResolveBackend(std::string_view languageId, std::string_view scriptPath)
    {
        auto &registry = ScriptBackendRegistry::Get();
        if (!languageId.empty()) {
            return registry.Find(languageId);
        }
        const auto ext = ExtractExtension(scriptPath);
        return !ext.empty() ? registry.FindByExtension(ext) : nullptr;
    }

    void ScriptWorldSubSystem::EnsureComponentStarted(ScriptComponent &component)
    {
        const auto &data = component.GetData();
        if (!data.enabled || data.className.empty()) {
            return;
        }
        if (component.IsStarted() && component.GetInstance() != nullptr) {
            return;
        }
        component.ClearReloadPending();
        component.SetStartupAttempted(true);

        auto *backend = ResolveBackend(data.languageId, data.scriptPath);
        if (backend == nullptr) {
            component.SetLastDiagnostic(ScriptDiagnostic::Error(ScriptErrorCode::BACKEND_NOT_FOUND,
                                                                "script backend not registered"));
            return;
        }

        auto *runtime = backend->GetDefaultRuntime();
        if (runtime == nullptr) {
            component.SetLastDiagnostic(ScriptDiagnostic::Error(ScriptErrorCode::NOT_INITIALIZED,
                                                                "script backend has no active runtime"));
            return;
        }

        if (!runtime->IsInitialized()) {
            const auto initDiag = runtime->Init(ScriptRuntimeConfig{});
            if (!initDiag) {
                component.SetLastDiagnostic(initDiag);
                return;
            }
        }

        ScriptInstanceDesc desc;
        desc.languageId = data.languageId.empty() ? backend->GetDesc().languageId : data.languageId;
        desc.scriptPath = data.scriptPath;
        desc.moduleName = data.moduleName;
        desc.className  = data.className;

        std::unique_ptr<IScriptInstance> created;
        auto                             diag = runtime->CreateInstance(desc, created);
        if (!diag || created == nullptr) {
            component.SetLastDiagnostic(diag.Ok()
                                            ? ScriptDiagnostic::Error(ScriptErrorCode::INTERNAL_ERROR, "null script instance")
                                            : diag);
            return;
        }

        diag = created->OnCreate(ownerWorld, component.GetActor());
        const bool aliveAfterCreate = std::find(components.begin(), components.end(), &component) != components.end();
        if (!diag || !aliveAfterCreate) {
            created->OnDestroy();
            if (aliveAfterCreate && !diag) {
                component.SetLastDiagnostic(diag);
            }
            return;
        }

        diag = created->OnStart();
        const bool aliveAfterStart = std::find(components.begin(), components.end(), &component) != components.end();
        if (!diag || !aliveAfterStart || (!simulating && !component.GetData().tickInEditor)) {
            created->OnDestroy();
            if (aliveAfterStart && !diag) {
                component.SetLastDiagnostic(diag);
            }
            return;
        }

        component.BindInstance(std::move(created));
        component.SetStarted(true);
        component.SetLastDiagnostic(ScriptDiagnostic::Success());
    }

    void ScriptWorldSubSystem::TeardownComponent(ScriptComponent &component)
    {
        component.UnbindInstance();
    }

    void ScriptWorldSubSystem::TeardownAll(bool preserveEditorTickers)
    {
        const auto snapshot = components;
        for (auto *comp : snapshot) {
            if (comp == nullptr || std::find(components.begin(), components.end(), comp) == components.end()) {
                continue;
            }
            if (preserveEditorTickers && comp->GetData().tickInEditor) {
                continue;
            }
            TeardownComponent(*comp);
        }
    }

} // namespace sky::script
