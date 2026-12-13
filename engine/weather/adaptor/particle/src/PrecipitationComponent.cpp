//
// Created on 2026/11/11.
//
#include <weather/particle/PrecipitationComponent.h>

#include <framework/world/ComponentFactory.h>
#include <framework/world/World.h>

namespace sky::weather {
    bool PrecipitationRegistry::Attach(const Uuid &world, const Uuid &actor, const PrecipitationComponent &component)
    {
        return world && actor && bindings[world].emplace(actor, &component).second;
    }
    void PrecipitationRegistry::Detach(const Uuid &world, const Uuid &actor, const PrecipitationComponent &component)
    {
        const auto found = bindings.find(world);
        if (found == bindings.end())
            return;
        const auto entry = found->second.find(actor);
        if (entry != found->second.end() && entry->second == &component)
            found->second.erase(entry);
        if (found->second.empty())
            bindings.erase(found);
    }
    const PrecipitationSettings *PrecipitationRegistry::Find(const Uuid &world, const Uuid &actor) const
    {
        const auto found = bindings.find(world);
        if (found == bindings.end())
            return nullptr;
        const auto entry = found->second.find(actor);
        return entry == found->second.end() ? nullptr : &entry->second->GetSettings();
    }
    PrecipitationComponent::~PrecipitationComponent()
    {
        OnDetachFromWorld();
    }
    void PrecipitationComponent::Reflect(SerializationContext *context)
    {
        context->Register<PrecipitationComponent>("WeatherPrecipitationComponent")
            .Member<&PrecipitationComponent::SetSettings, &PrecipitationComponent::GetSettings>("precipitation");
        ComponentFactory::Get()->RegisterComponent<PrecipitationComponent>(
            "Weather", {Name("Weather"), Name("Particle")}, [](const void *value, std::string &error) {
                if (const auto invalid = ValidatePrecipitation(*static_cast<const PrecipitationSettings *>(value))) {
                    error = invalid->message;
                    return false;
                }
                return true;
            });
    }
    void PrecipitationComponent::LoadJson(JsonInputArchive &archive)
    {
        PrecipitationSettings loaded;
        archive.LoadValueObject(loaded);
        if (!archive.GetError().empty())
            return;
        if (const auto invalid = ValidatePrecipitation(loaded)) {
            archive.SetError(invalid->message);
            return;
        }
        data = loaded;
    }
    bool PrecipitationComponent::SetSettings(const PrecipitationSettings &value)
    {
        if (ValidatePrecipitation(value))
            return false;
        data = value;
        return true;
    }
    bool PrecipitationComponent::TryAttachToWorld(std::string &error)
    {
        if (const auto invalid = ValidatePrecipitation(data)) {
            error = invalid->message;
            return false;
        }
        const auto *actor = GetActor();
        const auto *world = actor ? actor->GetWorld() : nullptr;
        if (!world) {
            error = "Precipitation requires an attached World";
            return false;
        }
        if (attachedWorld == world->GetRuntimeId() && attachedActor == actor->GetUuid())
            return true;
        if (!PrecipitationRegistry::Get()->Attach(world->GetRuntimeId(), actor->GetUuid(), *this)) {
            error = "Duplicate precipitation binding for this actor";
            return false;
        }
        attachedWorld = world->GetRuntimeId();
        attachedActor = actor->GetUuid();
        return true;
    }
    void PrecipitationComponent::OnDetachFromWorld()
    {
        if (attachedWorld)
            PrecipitationRegistry::Get()->Detach(attachedWorld, attachedActor, *this);
        attachedWorld = {};
        attachedActor = {};
    }
} // namespace sky::weather
