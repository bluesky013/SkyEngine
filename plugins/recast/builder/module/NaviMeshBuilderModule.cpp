//
// Created on 2026/10/30.
//

#include <builder/navigation/NaviMeshBuilder.h>
#include <navigation/NaviMeshSource.h>

#include <framework/asset/AssetBuilderManager.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>

namespace sky::builder {

    class NaviMeshBuilderModule : public IModule {
    public:
        NaviMeshBuilderModule()           = default;
        ~NaviMeshBuilderModule() override = default;

        bool Init(const StartArguments &args) override
        {
            // AssetBuilderManager takes ownership via unique_ptr; UnRegisterBuilder releases it on Shutdown.
            builder = new NaviMeshBuilder();
            AssetBuilderManager::Get()->RegisterBuilder(builder);
            return true;
        }

        void Shutdown() override
        {
            if (builder != nullptr) {
                AssetBuilderManager::Get()->UnRegisterBuilder(builder);
                builder = nullptr;
            }
        }

        void Tick(float delta) override
        {
        }

    private:
        NaviMeshBuilder *builder = nullptr;
    };

} // namespace sky::builder
REGISTER_MODULE_TAGGED(sky::builder::NaviMeshBuilderModule)
