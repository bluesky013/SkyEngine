//
// Created on 2026/12/15.
//

#pragma once

#include <aurora/renderer/RenderCommands.h>
#include <vegetation/VegetationRenderAdaptor.h>
#include <vegetation/VegetationTypes.h>

#include <cstdint>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sky::vegetation {

    struct VegetationSpeciesRenderBinding {
        aurora::RenderResourceBinding mesh;
        aurora::RenderResourceBinding material;
        uint32_t                      subMesh         = 0;
        float                         minDrawDistance = 0.f;
        float                         maxDrawDistance = 0.f;
        bool                          castShadow      = true;
        bool                          receiveShadow   = true;
    };

    // Bridges VegetationSystem cell events into per-(cell, species) GPU-instanced Aurora entities.
    class AuroraVegetationRenderAdaptor : public IVegetationRenderAdaptor {
    public:
        AuroraVegetationRenderAdaptor()           = default;
        ~AuroraVegetationRenderAdaptor() override = default;

        void RegisterSpeciesBinding(uint32_t speciesIndex, const VegetationSpeciesRenderBinding &binding);
        void ClearSpeciesBindings();

        void OnCellLoaded(const VegetationRenderCell &cell) override;
        void OnCellUnloaded(int32_t cellX, int32_t cellY) override;

        // Emits CreateRenderEntity / SetRenderInstances / DestroyRenderEntity commands into packet.
        // Returns the number of entity operations emitted.
        uint32_t Flush(aurora::FramePacket &packet, aurora::SceneId scene);

        // Destroys all live vegetation render entities in packet and resets internal state.
        void Clear(aurora::FramePacket &packet, aurora::SceneId scene);

        uint32_t GetActiveBatchCount() const
        {
            return static_cast<uint32_t>(activeBatches.size());
        }
        uint32_t GetActiveInstanceCount() const;

    private:
        using CellCoord = std::pair<int32_t, int32_t>;
        struct BatchKey {
            int32_t  cellX        = 0;
            int32_t  cellY        = 0;
            uint32_t speciesIndex = 0;
            bool     operator<(const BatchKey &rhs) const
            {
                if (cellX != rhs.cellX)
                    return cellX < rhs.cellX;
                if (cellY != rhs.cellY)
                    return cellY < rhs.cellY;
                return speciesIndex < rhs.speciesIndex;
            }
        };
        struct ActiveBatch {
            aurora::RenderEntityRef entity;
            uint64_t                entityRevision   = 0;
            uint64_t                instanceRevision = 0;
            uint32_t                instanceCount    = 0;
        };

        struct PendingSpeciesBatch {
            uint32_t                 speciesIndex = 0;
            std::vector<Matrix4>     transforms;
            AABB                     bounds;
        };

        std::unordered_map<uint32_t, VegetationSpeciesRenderBinding> speciesBindings;
        std::map<CellCoord, std::vector<PendingSpeciesBatch>>        pendingLoads;
        std::vector<CellCoord>                                       pendingUnloads;
        std::map<BatchKey, ActiveBatch>                              activeBatches;
        uint32_t                                                     nextEntityIndex = 1;
    };

    // Factory implementation that binds AuroraVegetationRenderAdaptor into VegetationRenderFactory.
    class AuroraVegetationRenderFactory : public VegetationRenderFactory::Impl {
    public:
        AuroraVegetationRenderFactory()           = default;
        ~AuroraVegetationRenderFactory() override = default;

        void RegisterSpeciesBinding(uint32_t speciesIndex, const VegetationSpeciesRenderBinding &binding);

        IVegetationRenderAdaptor *CreateAdaptor() override;

        AuroraVegetationRenderAdaptor *GetLastCreated() const
        {
            return lastCreated;
        }

    private:
        std::unordered_map<uint32_t, VegetationSpeciesRenderBinding> defaultBindings;
        AuroraVegetationRenderAdaptor                               *lastCreated = nullptr;
    };

} // namespace sky::vegetation
