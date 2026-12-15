//
// Created on 2026/12/15.
//

#include <script/ScriptComponent.h>

#include <core/name/Name.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/World.h>
#include <script/ScriptWorldSubSystem.h>

namespace sky::script {

    void ScriptComponent::Reflect(SerializationContext *context)
    {
        if (context == nullptr) {
            return;
        }
        context->Register<ScriptPropertyOverride>("ScriptPropertyOverride")
            .Member<&ScriptPropertyOverride::name>("name")
            .Member<&ScriptPropertyOverride::valueJson>("valueJson");

        context->Register<ScriptComponentData>("ScriptComponentData")
            .Member<&ScriptComponentData::languageId>("languageId")
            .Property(CommonPropertyKey::CATEGORY, Any(std::string("Script")))
            .Property(CommonPropertyKey::LABEL, Any(std::string("Language")))
            .Property(CommonPropertyKey::ORDER, Any(0))
            .Member<&ScriptComponentData::scriptPath>("scriptPath")
            .Property(CommonPropertyKey::CATEGORY, Any(std::string("Script")))
            .Property(CommonPropertyKey::LABEL, Any(std::string("Script Path")))
            .Property(CommonPropertyKey::ORDER, Any(1))
            .Member<&ScriptComponentData::moduleName>("moduleName")
            .Property(CommonPropertyKey::CATEGORY, Any(std::string("Script")))
            .Property(CommonPropertyKey::LABEL, Any(std::string("Module")))
            .Property(CommonPropertyKey::ORDER, Any(2))
            .Member<&ScriptComponentData::className>("className")
            .Property(CommonPropertyKey::CATEGORY, Any(std::string("Script")))
            .Property(CommonPropertyKey::LABEL, Any(std::string("Class")))
            .Property(CommonPropertyKey::ORDER, Any(3))
            .Member<&ScriptComponentData::enabled>("enabled")
            .Property(CommonPropertyKey::CATEGORY, Any(std::string("Script")))
            .Property(CommonPropertyKey::LABEL, Any(std::string("Enabled")))
            .Property(CommonPropertyKey::ORDER, Any(4))
            .Member<&ScriptComponentData::tickInEditor>("tickInEditor")
            .Property(CommonPropertyKey::CATEGORY, Any(std::string("Script")))
            .Property(CommonPropertyKey::LABEL, Any(std::string("Tick In Editor")))
            .Property(CommonPropertyKey::ORDER, Any(5))
            .Member<&ScriptComponentData::propertyOverrides>("propertyOverrides")
            .Property(CommonPropertyKey::CATEGORY, Any(std::string("Script")))
            .Property(CommonPropertyKey::LABEL, Any(std::string("Property Overrides")))
            .Property(CommonPropertyKey::ORDER, Any(6));

        context->Register<ScriptComponent>("ScriptComponent");
        ComponentFactory::Get()->RegisterComponent<ScriptComponent>(
            *context, "Script", {Name(ScriptWorldSubSystem::SUBSYSTEM_NAME)});
        const bool registered = ComponentFactory::Get()->RegisterPersistentDataType(
            TypeInfo<ScriptComponent>::RegisteredId(), TypeInfoObj<ScriptComponentData>::Get()->RtInfo(),
            [](const void *, std::vector<ComponentAssetReference> &, std::string &) { return true; });
        SKY_ASSERT(registered)
    }

    void ScriptComponent::OnAttachToWorld()
    {
        if (actor == nullptr || actor->GetWorld() == nullptr) {
            return;
        }
        if (auto *sub = actor->GetWorld()->GetSubSystem(Name(ScriptWorldSubSystem::SUBSYSTEM_NAME)); sub != nullptr) {
            static_cast<ScriptWorldSubSystem *>(sub)->RegisterComponent(this);
        }
    }

    void ScriptComponent::OnDetachFromWorld()
    {
        if (actor != nullptr && actor->GetWorld() != nullptr) {
            if (auto *sub = actor->GetWorld()->GetSubSystem(Name(ScriptWorldSubSystem::SUBSYSTEM_NAME)); sub != nullptr) {
                static_cast<ScriptWorldSubSystem *>(sub)->UnregisterComponent(this);
            }
        }
        UnbindInstance();
    }

    void ScriptComponent::OnDataChanged(std::string_view)
    {
        if (instance != nullptr || started) {
            RequestReload();
        } else {
            startupAttempted = false;
        }
    }

    IScriptInstance *ScriptComponent::GetInstance() const
    {
        return instance.get();
    }

    const ScriptDiagnostic &ScriptComponent::GetLastDiagnostic() const
    {
        return lastDiagnostic;
    }

    bool ScriptComponent::IsStarted() const
    {
        return started;
    }

    bool ScriptComponent::IsStartupAttempted() const
    {
        return startupAttempted;
    }

    bool ScriptComponent::IsReloadPending() const
    {
        return reloadPending;
    }

    void ScriptComponent::RequestReload()
    {
        reloadPending = true;
    }

    void ScriptComponent::BindInstance(std::unique_ptr<IScriptInstance> inInstance)
    {
        UnbindInstance();
        instance = std::move(inInstance);
    }

    void ScriptComponent::UnbindInstance()
    {
        if (instance != nullptr) {
            instance->OnDestroy();
            instance.reset();
        }
        started          = false;
        startupAttempted = false;
    }

    void ScriptComponent::SetStarted(bool value)
    {
        started = value;
    }

    void ScriptComponent::SetStartupAttempted(bool value)
    {
        startupAttempted = value;
    }

    void ScriptComponent::SetLastDiagnostic(ScriptDiagnostic diag)
    {
        lastDiagnostic = std::move(diag);
    }

    void ScriptComponent::ClearReloadPending()
    {
        reloadPending = false;
    }

} // namespace sky::script
