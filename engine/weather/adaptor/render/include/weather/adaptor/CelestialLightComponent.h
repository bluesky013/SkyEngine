//
// Created on 2026/11/11.
//
#pragma once
#include <aurora/adaptor/renderer/ISceneLightInputProvider.h>
#include <core/environment/Singleton.h>
#include <framework/world/Component.h>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
namespace sky::weather {
    class EnvironmentFrameEvaluator;
    struct CelestialLightSettings {
        bool moon = false;
    };
    class CelestialLightComponent;
    class CelestialLightRegistry final : public Singleton<CelestialLightRegistry> {
        friend class Singleton<CelestialLightRegistry>;

    public:
        bool Attach(const Uuid &, const Uuid &, const CelestialLightComponent &);
        void Detach(const Uuid &, const Uuid &, const CelestialLightComponent &);
        bool CanChangeRole(const Uuid &, const Uuid &, const CelestialLightComponent &, bool moon) const;
        std::variant<std::string, const CelestialLightSettings *> Find(const Uuid &, const Uuid &) const;

    private:
        std::map<std::pair<Uuid, Uuid>, const CelestialLightComponent *> bindings;
    };
    class CelestialLightComponent final : public ComponentAdaptor<CelestialLightSettings> {
    public:
        COMPONENT_RUNTIME_INFO(CelestialLightComponent)
        ~CelestialLightComponent() override;
        static void Reflect(SerializationContext *);
        bool        TryAttachToWorld(std::string &) override;
        bool        CanRemoveSibling(const Uuid &, std::string &) const override;
        void        OnDetachFromWorld() override;
        void        LoadJson(JsonInputArchive &) override;
        bool        ValidatePersistentData(const void *candidate, std::string &error) const override;
        bool        SetMoon(bool value);
        bool        IsMoon() const
        {
            return data.moon;
        }

    private:
        Uuid attachedWorld, attachedActor;
    };
    class WeatherLightInputs final : public aurora::ISceneLightInputProvider {
    public:
        explicit WeatherLightInputs(std::shared_ptr<EnvironmentFrameEvaluator> evaluator = {});
        std::variant<aurora::RendererError, std::unique_ptr<aurora::ISceneLightInputExtraction>> BeginExtraction(double timeSeconds) override;
        std::variant<aurora::RendererError, std::optional<aurora::RenderLightDesc>>
        Evaluate(const Uuid &, const Uuid &, const aurora::RenderLightDesc &) override;

    private:
        std::shared_ptr<EnvironmentFrameEvaluator> evaluator;
    };
} // namespace sky::weather
