//
// Created on 2026/10/07.
//

#pragma once

#include <core/environment/Singleton.h>
#include <framework/asset/AssetProduct.h>
#include <framework/world/World.h>
#include <framework/world/WorldDesc.h>

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky {

    // Creates a subsystem for a world from an optional reflected config.
    using WorldSubSystemFactory = std::function<std::unique_ptr<IWorldSubSystem>(World &world, const Any &config)>;

    // Runtime factories and persistent metadata share this contract; strict transient admission requires explicit reference collection.
    struct WorldSubSystemRegistration {
        WorldSubSystemFactory                                                                 factory;
        const TypeInfoRT                                                                     *configType = nullptr;
        std::function<Any()>                                                                  makeDefaultConfig;
        std::function<bool(const Any &config, std::string &error)>                            validate;
        std::function<bool(const Any &, std::vector<AssetProductReference> &, std::string &)> collectAssetReferences;
    };

    // Process-wide registration owner is shared across module DLLs through Environment.
    class WorldSubSystemRegistry : public Singleton<WorldSubSystemRegistry> {
    public:
        static WorldSubSystemRegistry &Get()
        {
            return *Singleton<WorldSubSystemRegistry>::Get();
        }

        // Duplicate names are rejected; only a successful registrant may unregister.
        bool Register(const Name &name, WorldSubSystemRegistration registration);
        // Metadata owners register once; schemas never provide a runtime subsystem factory.
        bool RegisterPersistentSchema(const Name &name, WorldSubSystemRegistration schema);
        void Unregister(const Name &name);
        bool IsRegistered(const Name &name) const;

        const WorldSubSystemRegistration *GetRegistration(const Name &name) const;
        const WorldSubSystemRegistration *GetPersistentSchema(const Name &name, bool allowRuntimeFallback = true) const;

        // Returns nullptr when the name is not registered.
        std::unique_ptr<IWorldSubSystem> Create(const Name &name, World &world, const Any &config) const;

        std::vector<Name> GetNames() const;

        // Test-only: drops runtime registrations; process-owned schemas remain registered.
        void Clear();

    private:
        friend class Singleton<WorldSubSystemRegistry>;
        WorldSubSystemRegistry() = default;

        std::unordered_map<Name, WorldSubSystemRegistration> registrations;
        std::unordered_map<Name, WorldSubSystemRegistration> persistentSchemas;
    };

} // namespace sky
