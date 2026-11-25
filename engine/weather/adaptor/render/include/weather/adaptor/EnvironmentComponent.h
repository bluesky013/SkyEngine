//
// Created on 2026/11/10.
//
#pragma once

#include <core/environment/Singleton.h>
#include <framework/world/Component.h>
#include <unordered_map>
#include <weather/EnvironmentSettings.h>

namespace sky::weather {
    class EnvironmentComponent;
    // Main-thread World ownership; render packets contain copies, never these pointers.
    class EnvironmentRegistry final : public Singleton<EnvironmentRegistry> {
        friend class Singleton<EnvironmentRegistry>;

    public:
        bool                       Attach(const Uuid &, const EnvironmentComponent &);
        void                       Detach(const Uuid &, const EnvironmentComponent &);
        const EnvironmentSettings *Find(const Uuid &) const;
        Uuid                       GetAttachment(const Uuid &) const;

    private:
        struct Entry {
            const EnvironmentComponent *component;
            Uuid                        attachment;
        };
        std::unordered_map<Uuid, Entry> components;
    };
    class EnvironmentComponent final : public ComponentAdaptor<EnvironmentSettings> {
    public:
        COMPONENT_RUNTIME_INFO(EnvironmentComponent)
        ~EnvironmentComponent() override;
        static void                Reflect(SerializationContext *);
        void                       LoadJson(JsonInputArchive &) override;
        bool                       TryAttachToWorld(std::string &) override;
        void                       OnDetachFromWorld() override;
        bool                       SetSettings(const EnvironmentSettings &value);
        const EnvironmentSettings &GetSettings() const
        {
            return data;
        }

    private:
        Uuid attachedWorld;
    };
} // namespace sky::weather
