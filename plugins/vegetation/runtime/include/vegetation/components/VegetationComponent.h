//
// Created on 2026/09/22.
//

#pragma once

#include <framework/world/AsyncAssetSlot.h>
#include <framework/world/Component.h>

#include <vegetation/VegetationAsset.h>
#include <vegetation/VegetationTypes.h>

#include <core/util/Uuid.h>

namespace sky {
    class SerializationContext;
} // namespace sky

namespace sky::vegetation {

    class VegetationSystem;

    // Logic-only vegetation component data: asset/source references, seed, density/LOD and streaming
    // parameters. No render types.
    struct VegetationComponentData {
        Uuid     vegetationAsset;
        Uuid     source;
        uint32_t seed                 = 0;
        float    pointsPerSquareMeter = 1.f;
        float    loadRadius           = 64.f;
        float    unloadRadius         = 96.f;
        uint32_t loadBudget           = 8;

        static void Reflect(SerializationContext *context);
    };

    class VegetationComponent : public ComponentAdaptor<VegetationComponentData> {
    public:
        VegetationComponent()           = default;
        ~VegetationComponent() override = default;

        static void Reflect(SerializationContext *context);
        COMPONENT_RUNTIME_INFO(VegetationComponent)

        ComponentPreparation PrepareForWorld(World &world, std::string &error) override;
        ComponentPreparation PollWorldPreparation(std::string &error) override;
        void                 CancelPreparation() override;
        void                 OnDataChanged(std::string_view fieldName) override;

    private:
        void OnAttachToWorld() override;
        void OnDetachFromWorld() override;
        ComponentTickFlags GetTickFlags() const override
        {
            return ComponentTickFlags::Tick;
        }
        void Tick(float time) override;

        VegetationSystem               *GetSystem() const;
        void                            PollVegetationAsset();
        AsyncAssetSlot<VegetationAsset> assetSlot;
    };

} // namespace sky::vegetation
