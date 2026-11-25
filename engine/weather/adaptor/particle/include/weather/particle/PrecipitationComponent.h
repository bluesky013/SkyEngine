//
// Created on 2026/11/11.
//
#pragma once

#include <core/environment/Singleton.h>
#include <framework/world/Component.h>
#include <unordered_map>
#include <weather/Precipitation.h>

namespace sky::weather {
    class PrecipitationComponent;
    // Main-thread bindings only; a batch copies values before resolving its Weather source.
    class PrecipitationRegistry final : public Singleton<PrecipitationRegistry> {
        friend class Singleton<PrecipitationRegistry>;

    public:
        bool                         Attach(const Uuid &world, const Uuid &actor, const PrecipitationComponent &);
        void                         Detach(const Uuid &world, const Uuid &actor, const PrecipitationComponent &);
        const PrecipitationSettings *Find(const Uuid &world, const Uuid &actor) const;

    private:
        std::unordered_map<Uuid, std::unordered_map<Uuid, const PrecipitationComponent *>> bindings;
    };
    class PrecipitationComponent final : public ComponentAdaptor<PrecipitationSettings> {
    public:
        COMPONENT_RUNTIME_INFO(PrecipitationComponent)
        ~PrecipitationComponent() override;
        static void                  Reflect(SerializationContext *);
        void                         LoadJson(JsonInputArchive &) override;
        bool                         TryAttachToWorld(std::string &error) override;
        void                         OnDetachFromWorld() override;
        bool                         SetSettings(const PrecipitationSettings &value);
        const PrecipitationSettings &GetSettings() const
        {
            return data;
        }

    private:
        Uuid attachedWorld;
        Uuid attachedActor;
    };
} // namespace sky::weather
