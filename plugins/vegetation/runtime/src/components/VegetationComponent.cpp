//
// Created on 2026/09/22.
//

#include <vegetation/components/VegetationComponent.h>

#include <vegetation/VegetationAsset.h>
#include <vegetation/VegetationSystem.h>

#include <framework/asset/AssetManager.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>

namespace sky::vegetation {

    void VegetationComponentData::Reflect(SerializationContext *context)
    {
        context->Register<VegetationComponentData>("VegetationComponentData")
            .Member<&VegetationComponentData::vegetationAsset>("vegetationAsset")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<VegetationAsset>::ASSET_TYPE))
            .Member<&VegetationComponentData::source>("source")
            .Member<&VegetationComponentData::seed>("seed")
            .Member<&VegetationComponentData::pointsPerSquareMeter>("pointsPerSquareMeter")
            .Member<&VegetationComponentData::loadRadius>("loadRadius")
            .Member<&VegetationComponentData::unloadRadius>("unloadRadius")
            .Member<&VegetationComponentData::loadBudget>("loadBudget");
    }

    void VegetationComponent::Reflect(SerializationContext *context)
    {
        VegetationComponentData::Reflect(context);
        context->Register<VegetationComponent>("VegetationComponent");
        ComponentFactory::Get()->RegisterComponent<VegetationComponent>("Vegetation");
    }

    VegetationSystem *VegetationComponent::GetSystem() const
    {
        auto *world = actor != nullptr ? actor->GetWorld() : nullptr;
        if (world == nullptr) {
            return nullptr;
        }
        return static_cast<VegetationSystem *>(world->GetSubSystem(Name(VegetationSystem::NAME.data())));
    }

    ComponentPreparation VegetationComponent::PrepareForWorld(World &, std::string &error)
    {
        return assetSlot.Prepare(data.vegetationAsset, error);
    }

    ComponentPreparation VegetationComponent::PollWorldPreparation(std::string &error)
    {
        return assetSlot.Poll(data.vegetationAsset, error);
    }

    void VegetationComponent::CancelPreparation()
    {
        assetSlot.Reset();
    }

    void VegetationComponent::PollVegetationAsset()
    {
        auto *system = GetSystem();
        if (system == nullptr) {
            return;
        }
        assetSlot.ConsumeIfReady([system](const VegetationAssetPtr &loaded) {
            system->SetPalette(loaded->Data().palette);
            system->SetPlacementConfig(loaded->Data().config);
            system->SetInstances(loaded->Data().instances);
        });
    }

    void VegetationComponent::OnDataChanged(std::string_view)
    {
        assetSlot.InvalidateApplied();
        if (GetSystem() != nullptr) {
            OnAttachToWorld();
        }
    }

    void VegetationComponent::OnAttachToWorld()
    {
        auto *system = GetSystem();
        if (system == nullptr) {
            return;
        }

        assetSlot.InvalidateApplied();
        if (data.vegetationAsset) {
            assetSlot.Request(data.vegetationAsset);
            PollVegetationAsset();
        } else {
            assetSlot.Reset();
        }

        system->SetStreamingRadii(data.loadRadius, data.unloadRadius);
        system->SetLoadBudget(data.loadBudget);
        system->SetStreamingEnabled(true);

        Tick(0.f);
    }

    void VegetationComponent::OnDetachFromWorld()
    {
        assetSlot.Reset();
        if (auto *system = GetSystem()) {
            system->SetStreamingEnabled(false);
        }
    }

    void VegetationComponent::Tick(float time)
    {
        PollVegetationAsset();
        auto *system = GetSystem();
        if (system == nullptr || actor == nullptr) {
            return;
        }

        auto *transform = actor->GetComponent<TransformComponent>();
        if (transform != nullptr) {
            system->SetStreamingFocus(transform->GetWorldTransform().translation);
        }
    }

} // namespace sky::vegetation
