//
// Created on 2026/10/26.
//

#include "JoltMeshConversion.h"
#include <physics/PhysicsMesh.h>

#include <aurora/adaptor/assets/MeshAsset.h>
#include <core/logger/Logger.h>
#include <framework/asset/AssetManager.h>
#include <framework/interface/IModule.h>

namespace sky::phy {

    class JoltPhysicsRenderModule : public IModule {
    public:
        JoltPhysicsRenderModule()           = default;
        ~JoltPhysicsRenderModule() override = default;

        void Start() override
        {
            SetPhysicsMeshProvider(
                [](const Uuid &assetUuid) -> CounterPtr<TriangleMesh> {
                    auto asset = AssetManager::Get()->LoadAsset<aurora::Mesh>(assetUuid);
                    if (asset == nullptr) {
                        return nullptr;
                    }
                    asset->BlockUntilLoaded();
                    if (!asset->IsLoaded()) {
                        return nullptr;
                    }
                    std::string error;
                    auto        mesh = ConvertAuroraCollisionMesh(*asset, error);
                    if (!mesh)
                        LOG_E("JoltMesh", "%s", error.c_str());
                    return mesh;
                },
                std::string(AssetTraits<aurora::Mesh>::ASSET_TYPE));
        }

        void Shutdown() override
        {
            SetPhysicsMeshProvider(nullptr);
        }
    };

} // namespace sky::phy
REGISTER_MODULE_TAGGED(sky::phy::JoltPhysicsRenderModule)
