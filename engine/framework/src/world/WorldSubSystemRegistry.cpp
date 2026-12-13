//
// Created on 2026/10/07.
//

#include <framework/world/WorldSubSystemRegistry.h>

#include <core/logger/Logger.h>

#include <algorithm>

static const char *TAG = "WorldSubSystemRegistry";

namespace sky {

    namespace {
        bool ValidDefault(const WorldSubSystemRegistration &registration)
        {
            if (registration.configType && !registration.makeDefaultConfig)
                return false;
            const Any value = registration.makeDefaultConfig ? registration.makeDefaultConfig() : Any{};
            if (registration.configType ? value.Info() != registration.configType : bool(value))
                return false;
            std::string error;
            if (registration.validate && !registration.validate(value, error))
                return false;
            std::vector<AssetProductReference> references;
            return !registration.collectAssetReferences || registration.collectAssetReferences(value, references, error);
        }
        bool Compatible(const WorldSubSystemRegistration &runtime, const WorldSubSystemRegistration &schema)
        {
            return runtime.configType == schema.configType && bool(runtime.makeDefaultConfig) == bool(schema.makeDefaultConfig) &&
                   ValidDefault(runtime) && ValidDefault(schema);
        }
    } // namespace

    bool WorldSubSystemRegistry::Register(const Name &name, WorldSubSystemRegistration registration)
    {
        if (registration.factory == nullptr) {
            return false;
        }
        const auto it = registrations.find(name);
        if (it != registrations.end()) {
            LOG_E(TAG, "world subsystem '%.*s' already has an owner", static_cast<int>(name.GetStr().size()), name.GetStr().data());
            return false;
        }
        const auto schema = persistentSchemas.find(name);
        if (schema != persistentSchemas.end() && !Compatible(registration, schema->second)) {
            LOG_E(TAG, "world subsystem '%.*s' conflicts with its persistent schema", static_cast<int>(name.GetStr().size()), name.GetStr().data());
            return false;
        }
        registrations.emplace(name, std::move(registration));
        return true;
    }

    bool WorldSubSystemRegistry::RegisterPersistentSchema(const Name &name, WorldSubSystemRegistration schema)
    {
        if (name.GetStr().empty() || schema.factory || persistentSchemas.contains(name) || !ValidDefault(schema)) {
            return false;
        }
        const auto runtime = registrations.find(name);
        if (runtime != registrations.end() && !Compatible(runtime->second, schema)) {
            return false;
        }
        persistentSchemas.emplace(name, std::move(schema));
        return true;
    }

    void WorldSubSystemRegistry::Unregister(const Name &name)
    {
        registrations.erase(name);
    }

    bool WorldSubSystemRegistry::IsRegistered(const Name &name) const
    {
        return registrations.find(name) != registrations.end();
    }

    const WorldSubSystemRegistration *WorldSubSystemRegistry::GetRegistration(const Name &name) const
    {
        const auto it = registrations.find(name);
        return it != registrations.end() ? &it->second : nullptr;
    }

    const WorldSubSystemRegistration *WorldSubSystemRegistry::GetPersistentSchema(const Name &name, bool allowRuntimeFallback) const
    {
        const auto it = persistentSchemas.find(name);
        return it != persistentSchemas.end() ? &it->second : allowRuntimeFallback ? GetRegistration(name) : nullptr;
    }

    std::unique_ptr<IWorldSubSystem> WorldSubSystemRegistry::Create(const Name &name, World &world, const Any &config) const
    {
        const auto it = registrations.find(name);
        if (it == registrations.end()) {
            return nullptr;
        }
        return it->second.factory(world, config);
    }

    std::vector<Name> WorldSubSystemRegistry::GetNames() const
    {
        std::vector<Name> names;
        names.reserve(registrations.size());
        for (const auto &[name, registration] : registrations) {
            names.push_back(name);
        }
        // Deterministic order for UI listings (registrations live in a hash map).
        std::sort(names.begin(), names.end(), [](const Name &a, const Name &b) { return a.GetStr() < b.GetStr(); });
        return names;
    }

    void WorldSubSystemRegistry::Clear()
    {
        registrations.clear();
    }

} // namespace sky
