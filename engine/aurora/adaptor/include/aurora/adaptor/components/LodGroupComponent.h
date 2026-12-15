//
// Lod group component: framework component-layer view over an aurora lod group
// asset (mirrors the legacy LodGroup reference on StaticMeshComponent).
//

#pragma once

#include <aurora/adaptor/assets/LodGroupAsset.h>
#include <aurora/adaptor/components/AuroraComponentData.h>
#include <framework/asset/AssetManager.h>
#include <framework/world/Component.h>

namespace sky::aurora {

    class LodGroupComponent : public ComponentAdaptor<LodGroupComponentData> {
    public:
        LodGroupComponent()           = default;
        ~LodGroupComponent() override = default;

        COMPONENT_RUNTIME_INFO(LodGroupComponent)

        static void Reflect(SerializationContext *context);

        void SetLodGroupUuid(const Uuid &uuid)
        {
            data.lodGroup = uuid;
            const auto current = lodGroupAsset ? lodGroupAsset->GetUuid() : Uuid::GetEmpty();
            if (current == uuid) {
                return;
            }
            lodGroupAsset = uuid ? AssetManager::Get()->LoadAsset<sky::aurora::LodGroup>(uuid) : std::shared_ptr<Asset<sky::aurora::LodGroup>>{};
        }
        const Uuid &GetLodGroupUuid() const
        {
            return data.lodGroup;
        }

        void SetCastShadow(bool value)
        {
            data.castShadow = value;
        }
        bool GetCastShadow() const
        {
            return data.castShadow;
        }

        void SetReceiveShadow(bool value)
        {
            data.receiveShadow = value;
        }
        bool GetReceiveShadow() const
        {
            return data.receiveShadow;
        }

        // Loaded asset payload (null until the async load completes).
        Asset<sky::aurora::LodGroup> *GetLodGroupAsset() const
        {
            return lodGroupAsset.get();
        }
        bool IsLodGroupLoaded() const
        {
            return lodGroupAsset && lodGroupAsset->IsLoaded();
        }

    private:
        std::shared_ptr<Asset<sky::aurora::LodGroup>> lodGroupAsset;
    };

} // namespace sky::aurora
