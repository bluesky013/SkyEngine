//
// Created on 2026/09/22.
//

#include <terrain/components/TerrainComponent.h>

#include <terrain/TerrainAsset.h>
#include <terrain/TerrainGenerator.h>
#include <terrain/TerrainSystem.h>

#include <framework/asset/AssetManager.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>

namespace sky::terrain {

    TerrainMeta TerrainComponentData::ToMeta() const
    {
        TerrainMeta meta;
        meta.tileSize     = tileSize;
        meta.resolution   = resolution;
        meta.heightFormat = static_cast<TerrainHeightFormat>(heightFormat);
        meta.heightScale  = heightScale;
        meta.heightOffset = heightOffset;
        meta.tileCountX   = tileCountX;
        meta.tileCountY   = tileCountY;
        meta.layerCount   = layerCount;
        meta.lodCount     = lodCount > 0 ? lodCount : 1u;
        meta.origin       = Vector3(originX, originY, originZ);
        return meta;
    }

    void TerrainComponentData::Reflect(SerializationContext *context)
    {
        context->Register<TerrainComponentData>("TerrainComponentData")
            .Member<&TerrainComponentData::tileSize>("tileSize")
            .Member<&TerrainComponentData::resolution>("resolution")
            .Member<&TerrainComponentData::heightFormat>("heightFormat")
            .Member<&TerrainComponentData::heightScale>("heightScale")
            .Member<&TerrainComponentData::heightOffset>("heightOffset")
            .Member<&TerrainComponentData::tileCountX>("tileCountX")
            .Member<&TerrainComponentData::tileCountY>("tileCountY")
            .Member<&TerrainComponentData::layerCount>("layerCount")
            .Member<&TerrainComponentData::lodCount>("lodCount")
            .Member<&TerrainComponentData::originX>("originX")
            .Member<&TerrainComponentData::originY>("originY")
            .Member<&TerrainComponentData::originZ>("originZ")
            .Member<&TerrainComponentData::terrainAsset>("terrainAsset")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(AssetTraits<TerrainAsset>::ASSET_TYPE))
            .Member<&TerrainComponentData::source>("source")
            .Member<&TerrainComponentData::material>("material")
            .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(std::string("AuroraMaterial")))
            .Member<&TerrainComponentData::loadRadius>("loadRadius")
            .Member<&TerrainComponentData::unloadRadius>("unloadRadius")
            .Member<&TerrainComponentData::loadBudget>("loadBudget")
            .Member<&TerrainComponentData::generateSeed>("generateSeed")
            .Member<&TerrainComponentData::generationEnabled>("generationEnabled");
    }

    void TerrainComponent::Reflect(SerializationContext *context)
    {
        TerrainComponentData::Reflect(context);
        context->Register<TerrainComponent>("TerrainComponent");
        ComponentFactory::Get()->RegisterComponent<TerrainComponent>("Terrain");
    }

    TerrainSystem *TerrainComponent::GetSystem() const
    {
        auto *world = actor != nullptr ? actor->GetWorld() : nullptr;
        if (world == nullptr) {
            return nullptr;
        }
        return static_cast<TerrainSystem *>(world->GetSubSystem(Name(TerrainSystem::NAME.data())));
    }

    ComponentPreparation TerrainComponent::PrepareForWorld(World &, std::string &error)
    {
        return assetSlot.Prepare(data.terrainAsset, error);
    }

    ComponentPreparation TerrainComponent::PollWorldPreparation(std::string &error)
    {
        return assetSlot.Poll(data.terrainAsset, error);
    }

    void TerrainComponent::CancelPreparation()
    {
        assetSlot.Reset();
    }

    void TerrainComponent::ApplyToSystem(const TerrainAssetData &assetData)
    {
        auto *system = GetSystem();
        if (system == nullptr) {
            return;
        }
        system->Setup(assetData);
        system->SetStreamingRadii(data.loadRadius, data.unloadRadius);
        system->SetLoadBudget(data.loadBudget);
        system->SetStreamingEnabled(true);

        if (data.generationEnabled != 0) {
            TerrainGenerateConfig config;
            config.seed         = data.generateSeed;
            config.lodCount     = data.lodCount;
            config.heightScale  = data.heightScale;
            config.heightOffset = data.heightOffset;
            config.layerCount   = data.layerCount;
            system->SetGenerateConfig(config);
            system->SetGenerationEnabled(true);
        } else {
            system->SetGenerationEnabled(false);
        }
    }

    void TerrainComponent::PollTerrainAsset()
    {
        assetSlot.ConsumeIfReady([this](const TerrainAssetPtr &loaded) { ApplyToSystem(loaded->Data()); });
    }

    void TerrainComponent::OnDataChanged(std::string_view)
    {
        assetSlot.InvalidateApplied();
        if (GetSystem() != nullptr) {
            OnAttachToWorld();
        }
    }

    void TerrainComponent::OnAttachToWorld()
    {
        auto *system = GetSystem();
        if (system == nullptr) {
            return;
        }

        assetSlot.InvalidateApplied();
        if (data.terrainAsset) {
            assetSlot.Request(data.terrainAsset);
            PollTerrainAsset();
        } else if (data.generationEnabled != 0) {
            assetSlot.Reset();
            TerrainAssetData assetData;
            assetData.meta = data.ToMeta();
            ApplyToSystem(assetData);
        } else {
            assetSlot.Reset();
            return;
        }

        Tick(0.f);
    }

    void TerrainComponent::OnDetachFromWorld()
    {
        assetSlot.Reset();
        if (auto *system = GetSystem()) {
            system->SetStreamingEnabled(false);
            system->OnTerrainChanged();
        }
    }

    void TerrainComponent::Tick(float time)
    {
        PollTerrainAsset();
        auto *system = GetSystem();
        if (system == nullptr || actor == nullptr) {
            return;
        }

        auto *transform = actor->GetComponent<TransformComponent>();
        if (transform != nullptr) {
            system->SetStreamingFocus(transform->GetWorldTransform().translation);
        }
    }

} // namespace sky::terrain
