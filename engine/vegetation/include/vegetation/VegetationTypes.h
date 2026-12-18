//
// Created on 2026/09/22.
//

#pragma once

#include <core/math/Transform.h>
#include <core/math/Vector3.h>
#include <core/shapes/AABB.h>
#include <core/util/Uuid.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace sky::vegetation {

    struct VegetationSpecies {
        Uuid  mesh;                  // mesh or billboard asset
        float density        = 1.f;  // relative weight within the biome
        float scaleMin       = 0.8f;
        float scaleMax       = 1.2f;
        float rotationJitter = 360.f; // yaw range in degrees
        float windResponse   = 1.f;
    };

    // A vegetation zone: placement rules + species palette + density. Driven by surface properties.
    struct VegetationBiome {
        uint32_t id = 0;

        float    minSlopeDeg = 0.f;
        float    maxSlopeDeg = 45.f;
        float    minHeight   = -1.0e30f;
        float    maxHeight   = 1.0e30f;

        int32_t  layerIndex    = -1;   // < 0 = no surface-layer gate
        float    minLayerWeight = 0.5f;

        float    density = 1.f;        // base instance density multiplier
        std::vector<VegetationSpecies> species;
    };

    struct VegetationPalette {
        std::vector<VegetationBiome> biomes;
    };

    struct VegetationExclusionBox {
        Vector3 min;
        Vector3 max;
    };

    struct VegetationExclusionCorridor {
        std::vector<Vector3> points;
        float                halfWidth = 4.f;
    };

    // Carves roads, building footprints, plazas, and water out of procedural vegetation scatter.
    struct VegetationExclusionMask {
        std::vector<VegetationExclusionBox>      boxes;
        std::vector<VegetationExclusionCorridor> corridors;

        bool IsExcluded(const Vector3 &worldPos) const
        {
            for (const auto &box : boxes) {
                if (worldPos.x >= box.min.x && worldPos.x <= box.max.x && worldPos.z >= box.min.z && worldPos.z <= box.max.z) {
                    return true;
                }
            }
            for (const auto &corridor : corridors) {
                if (corridor.points.size() < 2 || corridor.halfWidth <= 0.f) {
                    continue;
                }
                const float hwSq = corridor.halfWidth * corridor.halfWidth;
                for (size_t i = 0; i + 1 < corridor.points.size(); ++i) {
                    const auto &a  = corridor.points[i];
                    const auto &b  = corridor.points[i + 1];
                    const float dx = b.x - a.x;
                    const float dz = b.z - a.z;
                    const float dd = dx * dx + dz * dz;
                    const float t  = dd > 1e-8f ? std::clamp(((worldPos.x - a.x) * dx + (worldPos.z - a.z) * dz) / dd, 0.f, 1.f) : 0.f;
                    const float ex = worldPos.x - (a.x + dx * t);
                    const float ez = worldPos.z - (a.z + dz * t);
                    if (ex * ex + ez * ez <= hwSq) {
                        return true;
                    }
                }
            }
            return false;
        }
    };

    struct VegetationPlacementConfig {
        uint32_t                seed = 0;
        float                   pointsPerSquareMeter = 1.f; // candidate sample density
        VegetationExclusionMask exclusion;
    };

    struct VegetationInstance {
        Vector3  position;
        float    rotation = 0.f;   // yaw degrees
        float    scale    = 1.f;
        uint32_t biomeId  = 0;
        uint32_t speciesIndex = 0;
    };

    // Per-species GPU instancing batch ready for Aurora InstancedStaticMeshComponent submission.
    struct VegetationInstanceBatch {
        Uuid                   mesh;
        std::vector<Transform> transforms;
        AABB                   bounds;
    };

    inline std::vector<VegetationInstanceBatch> BuildVegetationInstanceBatches(const VegetationPalette               &palette,
                                                                               const std::vector<VegetationInstance> &instances)
    {
        std::vector<VegetationInstanceBatch> batches;
        std::unordered_map<uint64_t, size_t> keyToBatch;
        for (const auto &inst : instances) {
            const VegetationBiome *biome = nullptr;
            for (const auto &b : palette.biomes) {
                if (b.id == inst.biomeId) {
                    biome = &b;
                    break;
                }
            }
            if (biome == nullptr || inst.speciesIndex >= biome->species.size()) {
                continue;
            }
            const Uuid     meshId = biome->species[inst.speciesIndex].mesh;
            const uint64_t key    = (static_cast<uint64_t>(inst.biomeId) << 32) | inst.speciesIndex;
            size_t         idx    = 0;
            if (const auto it = keyToBatch.find(key); it != keyToBatch.end()) {
                idx = it->second;
            } else {
                idx = batches.size();
                keyToBatch.emplace(key, idx);
                VegetationInstanceBatch batch;
                batch.mesh   = meshId;
                batch.bounds = AABB(inst.position, inst.position);
                batches.push_back(std::move(batch));
            }
            auto &batch = batches[idx];
            Transform tr;
            tr.translation = inst.position;
            tr.scale       = Vector3(inst.scale, inst.scale, inst.scale);
            const float rad = inst.rotation * 0.017453292519943295f * 0.5f;
            tr.rotation     = Quaternion(std::cos(rad), 0.f, std::sin(rad), 0.f);
            batch.transforms.push_back(tr);
            batch.bounds.Merge(AABB(inst.position, inst.position));
        }
        return batches;
    }

} // namespace sky::vegetation
