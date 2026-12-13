//
// Created on 2026/11/11.
//
#include <weather/adaptor/CelestialLightComponent.h>

#include <aurora/adaptor/components/DirectLightComponent.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/World.h>
#include <weather/adaptor/EnvironmentFrameEvaluator.h>
namespace sky::weather {
    bool CelestialLightRegistry::Attach(const Uuid &world, const Uuid &actor, const CelestialLightComponent &component)
    {
        for (const auto &[key, binding] : bindings)
            if (key.first == world && binding->IsMoon() == component.IsMoon())
                return false;
        return world && actor && bindings.emplace(std::pair{world, actor}, &component).second;
    }
    void CelestialLightRegistry::Detach(const Uuid &world, const Uuid &actor, const CelestialLightComponent &component)
    {
        const auto found = bindings.find({world, actor});
        if (found != bindings.end() && found->second == &component)
            bindings.erase(found);
    }
    bool CelestialLightRegistry::CanChangeRole(const Uuid &world, const Uuid &actor, const CelestialLightComponent &component, bool moon) const
    {
        const auto found = bindings.find({world, actor});
        if (found == bindings.end() || found->second != &component)
            return false;
        for (const auto &[key, binding] : bindings)
            if (key.first == world && binding != &component && binding->IsMoon() == moon)
                return false;
        return true;
    }
    std::variant<std::string, const CelestialLightSettings *> CelestialLightRegistry::Find(const Uuid &world, const Uuid &actor) const
    {
        const auto found = bindings.find({world, actor});
        if (found == bindings.end())
            return static_cast<const CelestialLightSettings *>(nullptr);
        for (const auto &[key, binding] : bindings)
            if (key.first == world && binding != found->second && binding->IsMoon() == found->second->IsMoon())
                return std::string("Duplicate celestial light role in World");
        return &found->second->GetData();
    }
    CelestialLightComponent::~CelestialLightComponent()
    {
        OnDetachFromWorld();
    }
    void CelestialLightComponent::Reflect(SerializationContext *context)
    {
        context->Register<CelestialLightSettings>("CelestialLightSettings").Member<&CelestialLightSettings::moon>("moon");
        context->Register<CelestialLightComponent>("WeatherCelestialLightComponent");
        ComponentFactory::Get()->RegisterComponent<CelestialLightComponent>("Weather");
    }
    bool CelestialLightComponent::ValidatePersistentData(const void *candidate, std::string &error) const
    {
        if (!candidate) {
            error = "Celestial light data is null";
            return false;
        }
        const auto &next = *static_cast<const CelestialLightSettings *>(candidate);
        if (attachedWorld && !CelestialLightRegistry::Get()->CanChangeRole(attachedWorld, attachedActor, *this, next.moon)) {
            error = "World permits one explicitly bound sun and one moon";
            return false;
        }
        return true;
    }
    void CelestialLightComponent::LoadJson(JsonInputArchive &archive)
    {
        CelestialLightSettings loaded;
        archive.LoadValueObject(loaded);
        if (archive.GetError().empty() && !SetMoon(loaded.moon))
            archive.SetError("World permits one explicitly bound sun and one moon");
    }
    bool CelestialLightComponent::SetMoon(bool value)
    {
        if (attachedWorld && !CelestialLightRegistry::Get()->CanChangeRole(attachedWorld, attachedActor, *this, value))
            return false;
        data.moon = value;
        return true;
    }
    bool CelestialLightComponent::TryAttachToWorld(std::string &error)
    {
        auto *actor = GetActor();
        auto *world = actor ? actor->GetWorld() : nullptr;
        if (!world || !actor->GetComponent<aurora::DirectLightComponent>()) {
            error = "Celestial binding requires a directional light on the same actor";
            return false;
        }
        if (attachedWorld == world->GetRuntimeId() && attachedActor == actor->GetUuid())
            return true;
        if (!CelestialLightRegistry::Get()->Attach(world->GetRuntimeId(), actor->GetUuid(), *this)) {
            error = "World permits one explicitly bound sun and one moon";
            return false;
        }
        attachedWorld = world->GetRuntimeId();
        attachedActor = actor->GetUuid();
        return true;
    }
    bool CelestialLightComponent::CanRemoveSibling(const Uuid &type, std::string &error) const
    {
        if (type == TypeInfoObj<aurora::DirectLightComponent>::Get()->RtInfo()->registeredId) {
            error = "Remove the celestial binding before removing its directional light";
            return false;
        }
        return true;
    }
    void CelestialLightComponent::OnDetachFromWorld()
    {
        if (attachedWorld)
            CelestialLightRegistry::Get()->Detach(attachedWorld, attachedActor, *this);
        attachedWorld = {};
        attachedActor = {};
    }
    WeatherLightInputs::WeatherLightInputs(std::shared_ptr<EnvironmentFrameEvaluator> value)
        : evaluator(value ? std::move(value) : std::make_shared<EnvironmentFrameEvaluator>())
    {
    }

    std::variant<aurora::RendererError, std::unique_ptr<aurora::ISceneLightInputExtraction>> WeatherLightInputs::BeginExtraction(double timeSeconds)
    {
        if (const auto error = evaluator->BeginExtraction(timeSeconds))
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_ARGUMENT, error->message};
        class Extraction final : public aurora::ISceneLightInputExtraction {
        public:
            explicit Extraction(std::shared_ptr<EnvironmentFrameEvaluator> value) : evaluator(std::move(value))
            {
            }
            ~Extraction() override
            {
                evaluator->EndExtraction();
            }

        private:
            std::shared_ptr<EnvironmentFrameEvaluator> evaluator;
        };
        return std::unique_ptr<aurora::ISceneLightInputExtraction>(std::make_unique<Extraction>(evaluator));
    }

    std::variant<aurora::RendererError, std::optional<aurora::RenderLightDesc>>
    WeatherLightInputs::Evaluate(const Uuid &world, const Uuid &actor, const aurora::RenderLightDesc &authored)
    {
        const auto fail    = [](const std::string &s) { return aurora::RendererError{aurora::RendererErrorCode::INVALID_ARGUMENT, s}; };
        auto       binding = CelestialLightRegistry::Get()->Find(world, actor);
        if (auto *error = std::get_if<std::string>(&binding))
            return fail(*error);
        const auto *role = std::get<const CelestialLightSettings *>(binding);
        if (!role)
            return std::optional<aurora::RenderLightDesc>{};
        const auto evaluated = evaluator->Evaluate(world, 0.0);
        if (!evaluated.attachment)
            return fail("Celestial binding requires a World environment");
        if (!evaluated.celestialEnabled)
            return std::optional<aurora::RenderLightDesc>{};
        if (evaluated.error)
            return fail(evaluated.error->message);
        const auto &frame   = evaluated.frame->celestial;
        auto        light   = authored;
        light.direction     = -(role->moon ? frame.moonDirection : frame.sunDirection);
        const bool physical = frame.unit == CelestialLightUnit::LUX;
        // Legacy lights encode Lambert response; photometric lights preserve beam illuminance.
        light.color     = (role->moon ? frame.moonRadiance : frame.sunRadiance) * (physical ? 1.f : 0.318309886f);
        light.intensity = 1.f;
        light.unit      = physical ? aurora::RenderLightUnit::PHOTOMETRIC : aurora::RenderLightUnit::LEGACY_RELATIVE;
        if (physical) {
            light.intensity = light.color.x * 0.2126f + light.color.y * 0.7152f + light.color.z * 0.0722f;
            if (light.intensity > 0)
                light.color *= 1.f / light.intensity;
        }
        return std::optional<aurora::RenderLightDesc>{light};
    }
} // namespace sky::weather
