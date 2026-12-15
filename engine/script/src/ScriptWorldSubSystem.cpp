//
// Created on 2026/12/15.
//

#include <script/ScriptWorldSubSystem.h>

#include <core/logger/Logger.h>
#include <core/name/Name.h>
#include <framework/serialization/Any.h>
#include <framework/world/Actor.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <rapidjson/document.h>
#include <script/IScriptBackend.h>
#include <script/ScriptBackendRegistry.h>
#include <script/ScriptComponent.h>
#include <script/ScriptWorldContext.h>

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

    bool DecodeJsonScalarOverride(std::string_view jsonText, Any &outValue)
    {
        if (jsonText.empty()) {
            return false;
        }
        rapidjson::Document doc;
        doc.Parse(jsonText.data(), jsonText.size());
        if (doc.HasParseError()) {
            // Treat bare non-JSON strings gracefully as string overrides.
            outValue = Any(std::string(jsonText));
            return true;
        }
        if (doc.IsBool()) {
            outValue = Any(doc.GetBool());
            return true;
        }
        if (doc.IsInt64()) {
            outValue = Any(doc.GetInt64());
            return true;
        }
        if (doc.IsUint64()) {
            outValue = Any(doc.GetUint64());
            return true;
        }
        if (doc.IsDouble()) {
            outValue = Any(doc.GetDouble());
            return true;
        }
        if (doc.IsString()) {
            outValue = Any(std::string(doc.GetString(), doc.GetStringLength()));
            return true;
        }
        return false;
    }

    void ApplyPropertyOverrides(IScriptInstance &instance, const std::vector<ScriptPropertyOverride> &overrides)
    {
        for (const auto &ov : overrides) {
            if (ov.name.empty()) {
                continue;
            }
            Any value;
            if (!DecodeJsonScalarOverride(ov.valueJson, value)) {
                LOG_W(TAG, "skipping unsupported script property override '%s'", ov.name.c_str());
                continue;
            }
            const auto diag = instance.SetProperty(ov.name, value);
            if (!diag) {
                LOG_W(TAG, "failed to apply script property override '%s': %s", ov.name.c_str(), diag.message.c_str());
            }
        }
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
        ScriptWorldRegistry::Get()->RegisterWorld(ownerWorld);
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
        for (const auto &slot : slots) {
            if (slot != nullptr) {
                slot->alive = false;
            }
        }
        slots.clear();
        slotIndex.clear();
        if (ownerWorld != nullptr) {
            ScriptWorldRegistry::Get()->UnregisterWorld(ownerWorld);
            ownerWorld = nullptr;
        }
        simulating = false;
    }

    void ScriptWorldSubSystem::OnWorldReset(World &)
    {
        TeardownAll(false);
        for (const auto &slot : slots) {
            if (slot != nullptr) {
                slot->alive = false;
            }
        }
        slots.clear();
        slotIndex.clear();
    }

    void ScriptWorldSubSystem::StartSimulation()
    {
        simulating          = true;
        const auto snapshot = slots;
        for (const auto &slot : snapshot) {
            if (slot != nullptr && slot->alive) {
                EnsureComponentStarted(slot);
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
        const auto                           snapshot = slots;

        for (const auto &slot : snapshot) {
            if (slot == nullptr || !slot->alive || slot->component == nullptr) {
                continue;
            }
            auto *comp = slot->component;

            if (comp->IsReloadPending()) {
                ReloadComponentModule(*slot);
                TeardownComponent(*comp);
                comp->ClearReloadPending();
                slot->cachedGeneration = 0;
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
                EnsureComponentStarted(slot);
            }
            if (!slot->alive) {
                continue;
            }

            if (auto *instance = comp->GetInstance(); instance != nullptr && comp->IsStarted()) {
                const std::string classNameCopy = data.className;
                auto             *runtime       = ResolveCachedRuntime(*slot);
                const auto        diag          = instance->OnTick(time);
                if (!diag) {
                    if (slot->alive) {
                        comp->SetLastDiagnostic(diag);
                    }
                    LOG_E(TAG, "script tick failed (%s): %s", classNameCopy.c_str(), diag.message.c_str());
                }
                if (runtime != nullptr) {
                    activeRuntimes.insert(runtime);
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
        if (slotIndex.find(component) != slotIndex.end()) {
            return;
        }
        auto slot       = std::make_shared<ComponentSlot>();
        slot->component = component;
        slot->alive     = true;
        slots.push_back(slot);
        slotIndex.emplace(component, slot);

        if (simulating || component->GetData().tickInEditor) {
            EnsureComponentStarted(slot);
        }
    }

    void ScriptWorldSubSystem::UnregisterComponent(ScriptComponent *component)
    {
        if (component == nullptr) {
            return;
        }
        const auto it = slotIndex.find(component);
        if (it == slotIndex.end()) {
            return;
        }
        auto slot = it->second;
        slot->alive = false;
        slotIndex.erase(it);
        slots.erase(std::remove(slots.begin(), slots.end(), slot), slots.end());
        TeardownComponent(*component);
    }

    bool ScriptWorldSubSystem::IsSimulating() const
    {
        return simulating;
    }

    size_t ScriptWorldSubSystem::GetComponentCount() const
    {
        return slots.size();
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

    IScriptRuntime *ScriptWorldSubSystem::ResolveCachedRuntime(ComponentSlot &slot)
    {
        if (slot.component == nullptr) {
            return nullptr;
        }
        const uint64_t currentGen = ScriptBackendRegistry::Get().GetGeneration();
        if (slot.cachedGeneration != currentGen || slot.cachedBackend == nullptr) {
            const auto &data      = slot.component->GetData();
            slot.cachedBackend    = ResolveBackend(data.languageId, data.scriptPath);
            slot.cachedRuntime    = slot.cachedBackend != nullptr ? slot.cachedBackend->GetDefaultRuntime() : nullptr;
            slot.cachedGeneration = currentGen;
        }
        return slot.cachedRuntime;
    }

    void ScriptWorldSubSystem::ReloadComponentModule(ComponentSlot &slot)
    {
        if (slot.component == nullptr) {
            return;
        }
        auto *runtime = ResolveCachedRuntime(slot);
        if (runtime == nullptr || !runtime->IsInitialized()) {
            return;
        }
        const auto      &data      = slot.component->GetData();
        const std::string moduleId = !data.moduleName.empty() ? data.moduleName : data.scriptPath;
        if (moduleId.empty()) {
            return;
        }
        const auto diag = runtime->ReloadModule(moduleId);
        if (!diag && diag.code != ScriptErrorCode::UNSUPPORTED) {
            LOG_W(TAG, "ReloadModule('%s') failed: %s", moduleId.c_str(), diag.message.c_str());
        }
    }

    void ScriptWorldSubSystem::EnsureComponentStarted(const std::shared_ptr<ComponentSlot> &slot)
    {
        if (slot == nullptr || !slot->alive || slot->component == nullptr) {
            return;
        }
        auto       &component = *slot->component;
        const auto &data      = component.GetData();
        if (!data.enabled || data.className.empty()) {
            return;
        }
        if (component.IsStarted() && component.GetInstance() != nullptr) {
            return;
        }
        component.ClearReloadPending();
        component.SetStartupAttempted(true);

        auto *runtime = ResolveCachedRuntime(*slot);
        if (slot->cachedBackend == nullptr) {
            component.SetLastDiagnostic(ScriptDiagnostic::Error(ScriptErrorCode::BACKEND_NOT_FOUND,
                                                                "script backend not registered"));
            return;
        }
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
        desc.languageId = data.languageId.empty() ? slot->cachedBackend->GetDesc().languageId : data.languageId;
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
        if (!diag || !slot->alive) {
            created->OnDestroy();
            if (slot->alive && !diag) {
                component.SetLastDiagnostic(diag);
            }
            return;
        }

        if (!data.propertyOverrides.empty()) {
            ApplyPropertyOverrides(*created, data.propertyOverrides);
        }

        diag = created->OnStart();
        if (!diag || !slot->alive || (!simulating && !component.GetData().tickInEditor)) {
            created->OnDestroy();
            if (slot->alive && !diag) {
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
        const auto snapshot = slots;
        for (const auto &slot : snapshot) {
            if (slot == nullptr || !slot->alive || slot->component == nullptr) {
                continue;
            }
            if (preserveEditorTickers && slot->component->GetData().tickInEditor) {
                continue;
            }
            TeardownComponent(*slot->component);
        }
    }

} // namespace sky::script
