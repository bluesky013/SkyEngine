//
// Created on 2026/10/30.
//

#include <core/logger/Logger.h>
#include <framework/asset/AssetManager.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/Any.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <navigation/NaviMeshAsset.h>
#include <navigation/NaviMeshFactory.h>
#include <navigation/NaviMeshSource.h>
#include <navigation/NavigationComponentData.h>
#include <navigation/NavigationSystem.h>
#include <navigation/components/NavigationComponents.h>
#include <recast/RecastNavCrowd.h>
#include <recast/RecastNaviMesh.h>
#include <recast/RecastNaviMeshGenerator.h>
#include <recast/RecastQueryFilter.h>

namespace sky::ai {
    namespace {
        const NavigationSubSystemConfig *ReadConfig(const Any &value, NavigationSubSystemConfig &defaults)
        {
            return value ? value.GetAsConst<NavigationSubSystemConfig>() : &defaults;
        }

        bool ValidateNavigationConfig(const Any &value, std::string &error)
        {
            NavigationSubSystemConfig defaults;
            const auto               *config = ReadConfig(value, defaults);
            if (!config) {
                error = "Unexpected navigation config type";
                return false;
            }
            return config->Validate(error);
        }

        bool CollectNavigationAssetReferences(const Any &value, std::vector<AssetProductReference> &out, std::string &error)
        {
            NavigationSubSystemConfig defaults;
            const auto               *config = ReadConfig(value, defaults);
            if (!config) {
                error = "Unexpected navigation config type";
                return false;
            }
            if (!config->Validate(error)) {
                return false;
            }
            out.clear();
            if (config->navMeshAsset) {
                out.push_back(AssetProductReference{config->navMeshAsset, std::string(AssetTraits<NaviMesh>::ASSET_TYPE)});
            }
            return true;
        }

        class RecastNaviMapFactory final : public NaviMeshFactory::Impl {
        public:
            NaviMesh *CreateNaviMesh() override
            {
                return new RecastNaviMesh();
            }
            NaviMeshGenerator *CreateGenerator() override
            {
                return new RecastNaviMeshGenerator();
            }
            NaviQueryFilter *CreateQueryFilter() override
            {
                return new RecastQueryFilter();
            }
            INavCrowd *CreateCrowd() override
            {
                return new RecastNavCrowd();
            }
        };
    } // namespace

    class RecastModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            auto *context = SerializationContext::Get();
            NaviMeshData::Reflect(context);
            NaviMeshSourceData::Reflect(context);
            NavigationSubSystemConfig::Reflect(context);
            RegisterNavigationSharedMeta(context);
            RegisterNavigationComponents(context);

            WorldSubSystemRegistration schema;
            schema.configType             = TypeInfoObj<NavigationSubSystemConfig>::Get()->RtInfo();
            schema.makeDefaultConfig      = [] { return Any(std::in_place_type<NavigationSubSystemConfig>); };
            schema.validate               = &ValidateNavigationConfig;
            schema.collectAssetReferences = &CollectNavigationAssetReferences;
            const bool schemaRegistered =
                WorldSubSystemRegistry::Get().RegisterPersistentSchema(Name(INavigationSystem::NAME.data()), std::move(schema));
            if (!schemaRegistered) {
                LOG_E("Recast", "Navigation persistent schema registration failed");
            }

            AssetManager::Get()->RegisterAssetHandler<NaviMesh>();
        }

        void Start() override
        {
            factoryRegistered = NaviMeshFactory::Get()->Register(new RecastNaviMapFactory());
            if (!factoryRegistered) {
                LOG_E("Recast", "Navigation backend is already registered");
                return;
            }
            WorldSubSystemRegistration registration;
            registration.factory = [](World &, const Any &value) -> std::unique_ptr<IWorldSubSystem> {
                NavigationSubSystemConfig defaults;
                const auto               *config = ReadConfig(value, defaults);
                if (!config)
                    return nullptr;
                auto        system = std::make_unique<NavigationSystem>();
                std::string error;
                if (!system->Init(*config, error)) {
                    LOG_E("Recast", "%s", error.c_str());
                    return nullptr;
                }
                return system;
            };
            registration.configType             = TypeInfoObj<NavigationSubSystemConfig>::Get()->RtInfo();
            registration.makeDefaultConfig      = [] { return Any(std::in_place_type<NavigationSubSystemConfig>); };
            registration.validate               = &ValidateNavigationConfig;
            registration.collectAssetReferences = &CollectNavigationAssetReferences;
            worldRegistered = WorldSubSystemRegistry::Get().Register(Name(INavigationSystem::NAME.data()), std::move(registration));
            if (!worldRegistered) {
                LOG_E("Recast", "Navigation subsystem is already registered");
                NaviMeshFactory::Get()->UnRegister();
                factoryRegistered = false;
            }
        }

        void Shutdown() override
        {
            if (worldRegistered) {
                WorldSubSystemRegistry::Get().Unregister(Name(INavigationSystem::NAME.data()));
                worldRegistered = false;
            }
            if (factoryRegistered) {
                NaviMeshFactory::Get()->UnRegister();
                factoryRegistered = false;
            }
        }

    private:
        bool factoryRegistered = false;
        bool worldRegistered   = false;
    };
} // namespace sky::ai
REGISTER_MODULE_TAGGED(sky::ai::RecastModule)
