//
// Created on 2026/12/15.
//

#pragma once

#include <aurora/renderer/RenderCommands.h>
#include <core/shapes/AABB.h>
#include <core/util/Uuid.h>
#include <terrain/TerrainSystemInterface.h>

#include <cstdint>
#include <map>
#include <set>
#include <vector>

namespace sky::terrain {

    struct TerrainRenderVertex {
        float position[3] = {0.f, 0.f, 0.f};
        float normal[3]   = {0.f, 1.f, 0.f};
        float uv[2]       = {0.f, 0.f};
    };
    static_assert(sizeof(TerrainRenderVertex) == 32);

    struct TerrainChunkMeshData {
        TerrainTileCoord                 coord;
        uint32_t                         lod = 0;
        AABB                             bounds;
        std::vector<TerrainRenderVertex> vertices;
        std::vector<uint32_t>            indices;
    };

    struct TerrainRenderMeshOptions {
        float skirtDepth     = 4.f;
        bool  generateSkirts = true;
    };

    // Builds a world-space terrain chunk mesh (plus optional 4-side edge skirts to hide LOD T-junctions).
    bool BuildTerrainTileMesh(const ITerrainField            &field,
                              const TerrainTileCoord         &coord,
                              uint32_t                        lod,
                              const TerrainRenderMeshOptions &options,
                              TerrainChunkMeshData           &outMesh);

    // Packs a TerrainChunkMeshData into an Aurora RenderResourcePayload ready for ResourceCpuReady.
    bool PackTerrainChunkRenderPayload(const TerrainChunkMeshData     &chunk,
                                       const aurora::RenderResourceKey &key,
                                       aurora::RenderResourcePayload  &outPayload);

    // Incrementally bridges ITerrainSystem residency/dirty deltas into Aurora FramePacket commands.
    class AuroraTerrainRenderAdaptor : public ITerrainChangeListener {
    public:
        AuroraTerrainRenderAdaptor()           = default;
        ~AuroraTerrainRenderAdaptor() override = default;

        void SetMeshOptions(const TerrainRenderMeshOptions &inOptions)
        {
            options = inOptions;
        }
        const TerrainRenderMeshOptions &GetMeshOptions() const
        {
            return options;
        }

        // Records externally edited tiles (e.g. FlattenBox / FlattenPolyline) for GPU mesh refresh.
        void OnTerrainTilesChanged(const std::vector<TerrainTileCoord> &coords) override;

        // Consumes residency & dirty deltas and appends ResourceCpuReady + entity commands into packet.
        // Returns the number of chunks uploaded/updated or removed in this sync.
        uint32_t Sync(ITerrainSystem                      &system,
                      aurora::FramePacket                 &packet,
                      aurora::SceneId                      scene,
                      const aurora::RenderResourceBinding &material,
                      uint64_t                             deviceEpoch = 1);

        // Destroys all active render entities in packet and clears tracked chunks.
        void Clear(aurora::FramePacket &packet, aurora::SceneId scene);

        uint32_t GetActiveChunkCount() const
        {
            return static_cast<uint32_t>(chunks.size());
        }
        bool     HasChunk(const TerrainTileCoord &coord) const;
        uint32_t GetActiveLod(const TerrainTileCoord &coord) const;

    private:
        struct ActiveChunk {
            aurora::RenderEntityRef entity;
            Uuid                    meshProduct;
            uint32_t                lod            = 0;
            uint64_t                meshRevision   = 0;
            uint64_t                entityRevision = 0;
        };

        TerrainRenderMeshOptions               options;
        std::map<TerrainTileCoord, ActiveChunk> chunks;
        std::set<TerrainTileCoord>             dirtyTiles;
        uint32_t                               nextEntityIndex = 1;
    };

} // namespace sky::terrain
