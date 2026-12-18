//
// Created on 2026/12/15.
//

#include <vegetation/adaptor/VegetationAuroraAdaptor.h>

#include <algorithm>
#include <cmath>
#include <core/math/Transform.h>
#include <set>

namespace sky::vegetation {
    namespace {
        Matrix4 InstanceToMatrix(const VegetationInstance &inst)
        {
            Transform tr;
            tr.translation = inst.position;
            tr.scale       = Vector3(inst.scale, inst.scale, inst.scale);
            const float hr = inst.rotation * 0.017453292519943295f * 0.5f;
            tr.rotation    = Quaternion(std::cos(hr), 0.f, std::sin(hr), 0.f);
            return tr.ToMatrix();
        }
    } // namespace

    void AuroraVegetationRenderAdaptor::RegisterSpeciesBinding(uint32_t speciesIndex, const VegetationSpeciesRenderBinding &binding)
    {
        speciesBindings[speciesIndex] = binding;
    }

    void AuroraVegetationRenderAdaptor::ClearSpeciesBindings()
    {
        speciesBindings.clear();
    }

    void AuroraVegetationRenderAdaptor::OnCellLoaded(const VegetationRenderCell &cell)
    {
        const CellCoord coord{cell.cellX, cell.cellY};
        std::erase(pendingUnloads, coord);

        std::vector<PendingSpeciesBatch> batches;
        std::unordered_map<uint32_t, size_t> speciesToIdx;
        for (const auto &inst : cell.instances) {
            size_t idx = 0;
            if (const auto it = speciesToIdx.find(inst.speciesIndex); it != speciesToIdx.end()) {
                idx = it->second;
            } else {
                idx = batches.size();
                speciesToIdx.emplace(inst.speciesIndex, idx);
                PendingSpeciesBatch b;
                b.speciesIndex = inst.speciesIndex;
                b.bounds       = AABB(inst.position, inst.position);
                batches.push_back(std::move(b));
            }
            auto &b = batches[idx];
            b.transforms.push_back(InstanceToMatrix(inst));
            b.bounds.Merge(AABB(inst.position, inst.position));
        }
        pendingLoads[coord] = std::move(batches);
    }

    void AuroraVegetationRenderAdaptor::OnCellUnloaded(int32_t cellX, int32_t cellY)
    {
        const CellCoord coord{cellX, cellY};
        pendingLoads.erase(coord);
        if (std::ranges::find(pendingUnloads, coord) == pendingUnloads.end()) {
            pendingUnloads.push_back(coord);
        }
    }

    uint32_t AuroraVegetationRenderAdaptor::Flush(aurora::FramePacket &packet, aurora::SceneId scene)
    {
        uint32_t ops = 0;

        for (const auto &coord : pendingUnloads) {
            for (auto it = activeBatches.begin(); it != activeBatches.end();) {
                if (it->first.cellX == coord.first && it->first.cellY == coord.second) {
                    packet.commands.push_back(aurora::DestroyRenderEntity{.id = it->second.entity});
                    it = activeBatches.erase(it);
                    ++ops;
                } else {
                    ++it;
                }
            }
        }
        pendingUnloads.clear();

        for (auto &[coord, batches] : pendingLoads) {
            std::set<uint32_t> liveSpecies;
            for (auto &batch : batches) {
                if (batch.transforms.empty()) {
                    continue;
                }
                const auto bindingIt = speciesBindings.find(batch.speciesIndex);
                if (bindingIt == speciesBindings.end()) {
                    continue;
                }
                const auto    &binding = bindingIt->second;
                const BatchKey key{coord.first, coord.second, batch.speciesIndex};
                liveSpecies.insert(batch.speciesIndex);

                auto it = activeBatches.find(key);
                if (it == activeBatches.end()) {
                    ActiveBatch active;
                    active.entity           = aurora::RenderEntityRef{scene, aurora::RenderEntityId{nextEntityIndex++, 1}};
                    active.entityRevision   = 0;
                    active.instanceRevision = 1;
                    active.instanceCount    = static_cast<uint32_t>(batch.transforms.size());

                    auto instanceData         = std::make_shared<aurora::RenderInstanceData>();
                    instanceData->revision    = active.instanceRevision;
                    instanceData->transforms  = std::move(batch.transforms);
                    instanceData->localBounds = batch.bounds;

                    aurora::CreateRenderEntity create;
                    create.id                         = active.entity;
                    create.visibility.minDrawDistance = binding.minDrawDistance;
                    create.visibility.maxDrawDistance = binding.maxDrawDistance;
                    create.mesh                       = aurora::RenderMeshDesc{
                                              .mesh          = binding.mesh,
                                              .material      = binding.material,
                                              .subMesh       = binding.subMesh,
                                              .castShadow    = binding.castShadow,
                                              .receiveShadow = binding.receiveShadow,
                    };
                    create.instances = std::move(instanceData);
                    packet.commands.push_back(std::move(create));
                    activeBatches.emplace(key, active);
                    ++ops;
                } else {
                    auto &active = it->second;
                    ++active.entityRevision;
                    ++active.instanceRevision;
                    active.instanceCount = static_cast<uint32_t>(batch.transforms.size());

                    auto instanceData         = std::make_shared<aurora::RenderInstanceData>();
                    instanceData->revision    = active.instanceRevision;
                    instanceData->transforms  = std::move(batch.transforms);
                    instanceData->localBounds = batch.bounds;

                    packet.commands.push_back(aurora::SetRenderInstances{
                        .id        = active.entity,
                        .instances = std::move(instanceData),
                        .revision  = active.entityRevision,
                    });
                    ++ops;
                }
            }

            // Destroy stale species batches that disappeared from this cell on reload.
            for (auto it = activeBatches.begin(); it != activeBatches.end();) {
                if (it->first.cellX == coord.first && it->first.cellY == coord.second && !liveSpecies.contains(it->first.speciesIndex)) {
                    packet.commands.push_back(aurora::DestroyRenderEntity{.id = it->second.entity});
                    it = activeBatches.erase(it);
                    ++ops;
                } else {
                    ++it;
                }
            }
        }
        pendingLoads.clear();
        return ops;
    }

    void AuroraVegetationRenderAdaptor::Clear(aurora::FramePacket &packet, aurora::SceneId scene)
    {
        for (const auto &[key, active] : activeBatches) {
            if (active.entity.scene == scene) {
                packet.commands.push_back(aurora::DestroyRenderEntity{.id = active.entity});
            }
        }
        activeBatches.clear();
        pendingLoads.clear();
        pendingUnloads.clear();
    }

    uint32_t AuroraVegetationRenderAdaptor::GetActiveInstanceCount() const
    {
        uint32_t total = 0;
        for (const auto &[key, active] : activeBatches) {
            total += active.instanceCount;
        }
        return total;
    }

    void AuroraVegetationRenderFactory::RegisterSpeciesBinding(uint32_t speciesIndex, const VegetationSpeciesRenderBinding &binding)
    {
        defaultBindings[speciesIndex] = binding;
    }

    IVegetationRenderAdaptor *AuroraVegetationRenderFactory::CreateAdaptor()
    {
        auto *adaptor = new AuroraVegetationRenderAdaptor();
        for (const auto &[speciesIndex, binding] : defaultBindings) {
            adaptor->RegisterSpeciesBinding(speciesIndex, binding);
        }
        lastCreated = adaptor;
        return adaptor;
    }

} // namespace sky::vegetation
