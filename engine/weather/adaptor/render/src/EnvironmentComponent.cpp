//
// Created on 2026/11/10.
//
#include <weather/adaptor/EnvironmentComponent.h>

#include <framework/world/ComponentFactory.h>
#include <framework/world/World.h>

namespace sky::weather {
    bool EnvironmentRegistry::Attach(const Uuid &world, const EnvironmentComponent &component)
    {
        return world && components.emplace(world, Entry{&component, Uuid::Create()}).second;
    }
    void EnvironmentRegistry::Detach(const Uuid &world, const EnvironmentComponent &component)
    {
        const auto found = components.find(world);
        if (found != components.end() && found->second.component == &component)
            components.erase(found);
    }
    const EnvironmentSettings *EnvironmentRegistry::Find(const Uuid &world) const
    {
        const auto found = components.find(world);
        return found == components.end() ? nullptr : &found->second.component->GetData();
    }
    Uuid EnvironmentRegistry::GetAttachment(const Uuid &world) const
    {
        const auto found = components.find(world);
        return found == components.end() ? Uuid{} : found->second.attachment;
    }
    EnvironmentComponent::~EnvironmentComponent()
    {
        OnDetachFromWorld();
    }
    void EnvironmentComponent::Reflect(SerializationContext *context)
    {
        context->Register<EnvironmentComponent>("WeatherEnvironmentComponent")
            .Member<&EnvironmentComponent::SetSettings, &EnvironmentComponent::GetSettings>("environment");
        ComponentFactory::Get()->RegisterComponent<EnvironmentComponent>("Weather", {}, [](const void *value, std::string &error) {
            if (const auto invalid = ValidateEnvironment(*static_cast<const EnvironmentSettings *>(value))) {
                error = *invalid;
                return false;
            }
            return true;
        });
    }
    void EnvironmentComponent::LoadJson(JsonInputArchive &archive)
    {
        EnvironmentSettings loaded;
        archive.LoadValueObject(loaded);
        if (!archive.GetError().empty())
            return;
        if (const auto invalid = ValidateEnvironment(loaded)) {
            archive.SetError(*invalid);
            return;
        }
        data = loaded;
    }
    bool EnvironmentComponent::SetSettings(const EnvironmentSettings &value)
    {
        if (ValidateEnvironment(value))
            return false;
        data = value;
        return true;
    }
    bool EnvironmentComponent::TryAttachToWorld(std::string &error)
    {
        if (auto invalid = ValidateEnvironment(data)) {
            error = *invalid;
            return false;
        }
        const auto *world = GetActor() ? GetActor()->GetWorld() : nullptr;
        if (!world) {
            error = "Environment component requires an attached World";
            return false;
        }
        const auto id = world->GetRuntimeId();
        if (attachedWorld == id)
            return true;
        if (!EnvironmentRegistry::Get()->Attach(id, *this)) {
            error = "Only one environment component may be attached to a World";
            return false;
        }
        attachedWorld = id;
        return true;
    }
    void EnvironmentComponent::OnDetachFromWorld()
    {
        if (attachedWorld)
            EnvironmentRegistry::Get()->Detach(attachedWorld, *this);
        attachedWorld = {};
    }
} // namespace sky::weather
