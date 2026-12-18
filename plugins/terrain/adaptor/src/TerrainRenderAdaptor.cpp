//
// Created on 2026/12/15.
//

#include <terrain/adaptor/TerrainRenderAdaptor.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

namespace sky::terrain {
    namespace {
        Uuid TerrainChunkProductUuid(const TerrainTileCoord &coord)
        {
            const Uuid ns = Uuid::CreateFromString("3f8c2a10-4b22-4a91-9e1d-7d5c3a8b0101");
            return Uuid::CreateNameV5(ns, "terrain.chunk." + std::to_string(coord.x) + "." + std::to_string(coord.y));
        }

        void AppendSkirtStrip(std::vector<TerrainRenderVertex> &vertices,
                              std::vector<uint32_t>            &indices,
                              const std::vector<uint32_t>      &edgeIndices,
                              float                             skirtDepth,
                              bool                              flipWinding)
        {
            if (edgeIndices.size() < 2 || skirtDepth <= 0.f) {
                return;
            }
            const uint32_t baseSkirt = static_cast<uint32_t>(vertices.size());
            for (uint32_t idx : edgeIndices) {
                TerrainRenderVertex v = vertices[idx];
                v.position[1] -= skirtDepth;
                vertices.push_back(v);
            }
            for (size_t i = 0; i + 1 < edgeIndices.size(); ++i) {
                const uint32_t t0 = edgeIndices[i];
                const uint32_t t1 = edgeIndices[i + 1];
                const uint32_t b0 = baseSkirt + static_cast<uint32_t>(i);
                const uint32_t b1 = baseSkirt + static_cast<uint32_t>(i + 1);
                if (flipWinding) {
                    indices.push_back(t0);
                    indices.push_back(b0);
                    indices.push_back(t1);
                    indices.push_back(t1);
                    indices.push_back(b0);
                    indices.push_back(b1);
                } else {
                    indices.push_back(t0);
                    indices.push_back(t1);
                    indices.push_back(b0);
                    indices.push_back(t1);
                    indices.push_back(b1);
                    indices.push_back(b0);
                }
            }
        }
    } // namespace

    bool BuildTerrainTileMesh(const ITerrainField            &field,
                              const TerrainTileCoord         &coord,
                              uint32_t                        lod,
                              const TerrainRenderMeshOptions &options,
                              TerrainChunkMeshData           &outMesh)
    {
        const float *heights  = nullptr;
        uint32_t     vertSize = 0;
        if (!field.GetTileHeights(coord, heights, vertSize) || heights == nullptr || vertSize < 2u) {
            return false;
        }
        const TerrainMeta &meta     = field.GetMeta();
        const uint32_t     baseQuad = vertSize - 1u;
        const uint32_t     quads    = std::max(1u, baseQuad >> std::min(lod, 16u));
        const uint32_t     step     = std::max(1u, baseQuad / quads);
        const uint32_t     gridN    = (baseQuad / step) + 1u;
        if (gridN < 2u) {
            return false;
        }

        const float tileWorldSize = meta.GetTileWorldSize();
        const float originX       = meta.origin.x + static_cast<float>(coord.x) * tileWorldSize;
        const float originZ       = meta.origin.z + static_cast<float>(coord.y) * tileWorldSize;
        const float stepWorld     = meta.resolution * static_cast<float>(step);
        const float invBaseQuad   = 1.f / static_cast<float>(baseQuad);

        outMesh          = {};
        outMesh.coord    = coord;
        outMesh.lod      = lod;
        outMesh.vertices.reserve(static_cast<size_t>(gridN) * gridN + (options.generateSkirts ? gridN * 4u : 0u));
        outMesh.indices.reserve(static_cast<size_t>(gridN - 1u) * (gridN - 1u) * 6u + (options.generateSkirts ? (gridN - 1u) * 24u : 0u));

        const auto sampleH = [&](uint32_t gx, uint32_t gz) -> float {
            const uint32_t sx = std::min(gx * step, baseQuad);
            const uint32_t sz = std::min(gz * step, baseQuad);
            return heights[static_cast<size_t>(sz) * vertSize + sx];
        };

        float minY = std::numeric_limits<float>::max();
        float maxY = std::numeric_limits<float>::lowest();

        for (uint32_t gz = 0; gz < gridN; ++gz) {
            for (uint32_t gx = 0; gx < gridN; ++gx) {
                const uint32_t sx = std::min(gx * step, baseQuad);
                const uint32_t sz = std::min(gz * step, baseQuad);
                const float    h  = heights[static_cast<size_t>(sz) * vertSize + sx];
                const float    wx = originX + static_cast<float>(sx) * meta.resolution;
                const float    wz = originZ + static_cast<float>(sz) * meta.resolution;

                const float hL = sampleH(gx > 0 ? gx - 1u : 0u, gz);
                const float hR = sampleH(gx + 1u < gridN ? gx + 1u : gridN - 1u, gz);
                const float hD = sampleH(gx, gz > 0 ? gz - 1u : 0u);
                const float hU = sampleH(gx, gz + 1u < gridN ? gz + 1u : gridN - 1u);

                const float spanX = (gx > 0 && gx + 1u < gridN) ? (2.f * stepWorld) : stepWorld;
                const float spanZ = (gz > 0 && gz + 1u < gridN) ? (2.f * stepWorld) : stepWorld;
                Vector3     n(-(hR - hL) / std::max(spanX, 1e-4f), 1.f, -(hU - hD) / std::max(spanZ, 1e-4f));
                n.Normalize();

                TerrainRenderVertex v;
                v.position[0] = wx;
                v.position[1] = h;
                v.position[2] = wz;
                v.normal[0]   = n.x;
                v.normal[1]   = n.y;
                v.normal[2]   = n.z;
                v.uv[0]       = static_cast<float>(sx) * invBaseQuad;
                v.uv[1]       = static_cast<float>(sz) * invBaseQuad;
                outMesh.vertices.push_back(v);

                minY = std::min(minY, h);
                maxY = std::max(maxY, h);
            }
        }

        for (uint32_t gz = 0; gz + 1u < gridN; ++gz) {
            for (uint32_t gx = 0; gx + 1u < gridN; ++gx) {
                const uint32_t i00 = gz * gridN + gx;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = (gz + 1u) * gridN + gx;
                const uint32_t i11 = i01 + 1u;
                // Counter-clockwise when viewed from +Y.
                outMesh.indices.push_back(i00);
                outMesh.indices.push_back(i01);
                outMesh.indices.push_back(i10);
                outMesh.indices.push_back(i10);
                outMesh.indices.push_back(i01);
                outMesh.indices.push_back(i11);
            }
        }

        const float skirt = options.generateSkirts ? std::max(0.f, options.skirtDepth) : 0.f;
        if (skirt > 0.f) {
            std::vector<uint32_t> north(gridN), south(gridN), west(gridN), east(gridN);
            for (uint32_t i = 0; i < gridN; ++i) {
                north[i] = i;                                // z = 0, x = 0..N-1
                south[i] = (gridN - 1u) * gridN + i;         // z = N-1, x = 0..N-1
                west[i]  = i * gridN;                        // x = 0, z = 0..N-1
                east[i]  = i * gridN + (gridN - 1u);         // x = N-1, z = 0..N-1
            }
            AppendSkirtStrip(outMesh.vertices, outMesh.indices, north, skirt, false);
            AppendSkirtStrip(outMesh.vertices, outMesh.indices, south, skirt, true);
            AppendSkirtStrip(outMesh.vertices, outMesh.indices, west, skirt, true);
            AppendSkirtStrip(outMesh.vertices, outMesh.indices, east, skirt, false);
            minY -= skirt;
        }

        outMesh.bounds = AABB(Vector3(originX, minY, originZ), Vector3(originX + tileWorldSize, maxY, originZ + tileWorldSize));
        return true;
    }

    bool PackTerrainChunkRenderPayload(const TerrainChunkMeshData      &chunk,
                                       const aurora::RenderResourceKey &key,
                                       aurora::RenderResourcePayload   &outPayload)
    {
        if (chunk.vertices.empty() || chunk.indices.empty() || !key.product || key.revision == 0) {
            return false;
        }
        const uint64_t vertexBytes = static_cast<uint64_t>(chunk.vertices.size()) * sizeof(TerrainRenderVertex);
        const uint64_t indexBytes  = static_cast<uint64_t>(chunk.indices.size()) * sizeof(uint32_t);
        const uint64_t indexOffset = (vertexBytes + 3u) & ~uint64_t{3u};

        outPayload          = {};
        outPayload.resource = key;
        outPayload.format   = Name("aurora.mesh");
        outPayload.bytes.resize(static_cast<size_t>(indexOffset + indexBytes), 0u);
        std::memcpy(outPayload.bytes.data(), chunk.vertices.data(), static_cast<size_t>(vertexBytes));
        std::memcpy(outPayload.bytes.data() + indexOffset, chunk.indices.data(), static_cast<size_t>(indexBytes));
        outPayload.metadata.bounds = chunk.bounds;

        aurora::RenderMeshData meshData;
        meshData.streams.push_back(aurora::RenderMeshStream{
            .offset = 0,
            .size   = vertexBytes,
            .stride = sizeof(TerrainRenderVertex),
            .rate   = aurora::VertexInputRate::PER_VERTEX,
        });
        meshData.attributes = {
            aurora::RasterVertexAttribute{0, 0, 0, aurora::Format::F_RGB32, "POSITION", 0},
            aurora::RasterVertexAttribute{1, 0, 12, aurora::Format::F_RGB32, "NORMAL", 0},
            aurora::RasterVertexAttribute{2, 0, 24, aurora::Format::F_RG32, "TEXCOORD", 0},
        };
        aurora::RenderMeshLod lodData;
        lodData.offset  = indexOffset;
        lodData.size    = indexBytes;
        lodData.type    = aurora::IndexType::U32;
        lodData.command = aurora::CmdDrawIndexed{
            .indexCount    = static_cast<uint32_t>(chunk.indices.size()),
            .instanceCount = 1,
            .firstIndex    = 0,
            .vertexOffset  = 0,
            .firstInstance = 0,
        };
        meshData.lods.push_back(std::move(lodData));
        outPayload.mesh = std::move(meshData);
        return true;
    }

    void AuroraTerrainRenderAdaptor::OnTerrainTilesChanged(const std::vector<TerrainTileCoord> &coords)
    {
        for (const auto &coord : coords) {
            dirtyTiles.insert(coord);
        }
    }

    uint32_t AuroraTerrainRenderAdaptor::Sync(ITerrainSystem                      &system,
                                              aurora::FramePacket                 &packet,
                                              aurora::SceneId                      scene,
                                              const aurora::RenderResourceBinding &material,
                                              uint64_t                             deviceEpoch)
    {
        std::vector<TerrainTileLodRef> added, removed;
        system.ConsumeResidencyDelta(added, removed);

        // Collapse multiple residency events per tile coordinate: pick the finest (smallest) LOD added.
        std::map<TerrainTileCoord, uint32_t> toUpload;
        for (const auto &ref : added) {
            auto it = toUpload.find(ref.coord);
            if (it == toUpload.end() || ref.lod < it->second) {
                toUpload[ref.coord] = ref.lod;
            }
        }
        std::set<TerrainTileCoord> toRemove;
        for (const auto &ref : removed) {
            if (!toUpload.contains(ref.coord)) {
                toRemove.insert(ref.coord);
            }
        }
        for (const auto &dirty : dirtyTiles) {
            if (const auto it = chunks.find(dirty); it != chunks.end() && !toRemove.contains(dirty) && !toUpload.contains(dirty)) {
                toUpload[dirty] = it->second.lod;
            }
        }
        dirtyTiles.clear();

        uint32_t ops = 0;
        for (const auto &coord : toRemove) {
            const auto it = chunks.find(coord);
            if (it == chunks.end()) {
                continue;
            }
            packet.commands.push_back(aurora::DestroyRenderEntity{.id = it->second.entity});
            chunks.erase(it);
            ++ops;
        }

        const ITerrainField &field = system.GetField();
        for (const auto &[coord, lod] : toUpload) {
            TerrainChunkMeshData mesh;
            if (!BuildTerrainTileMesh(field, coord, lod, options, mesh)) {
                continue;
            }
            auto it = chunks.find(coord);
            if (it == chunks.end()) {
                ActiveChunk chunk;
                chunk.entity         = aurora::RenderEntityRef{scene, aurora::RenderEntityId{nextEntityIndex++, 1}};
                chunk.meshProduct    = TerrainChunkProductUuid(coord);
                chunk.lod            = lod;
                chunk.meshRevision   = 1;
                chunk.entityRevision = 0;

                const aurora::RenderResourceKey meshKey{chunk.meshProduct, chunk.meshRevision, 1, deviceEpoch};
                aurora::RenderResourcePayload   payload;
                if (!PackTerrainChunkRenderPayload(mesh, meshKey, payload)) {
                    continue;
                }
                packet.commands.push_back(aurora::ResourceCpuReady{.payload = std::move(payload)});

                aurora::CreateRenderEntity create;
                create.id   = chunk.entity;
                create.mesh = aurora::RenderMeshDesc{
                    .mesh          = aurora::RenderResourceBinding{meshKey, chunk.meshRevision},
                    .material      = material,
                    .subMesh       = 0,
                    .castShadow    = true,
                    .receiveShadow = true,
                };
                packet.commands.push_back(std::move(create));
                chunks.emplace(coord, chunk);
                ++ops;
            } else {
                auto &chunk = it->second;
                chunk.lod   = lod;
                ++chunk.meshRevision;
                ++chunk.entityRevision;

                const aurora::RenderResourceKey meshKey{chunk.meshProduct, chunk.meshRevision, 1, deviceEpoch};
                aurora::RenderResourcePayload   payload;
                if (!PackTerrainChunkRenderPayload(mesh, meshKey, payload)) {
                    continue;
                }
                packet.commands.push_back(aurora::ResourceCpuReady{.payload = std::move(payload)});
                packet.commands.push_back(aurora::SetRenderMesh{
                    .id = chunk.entity,
                    .mesh =
                        aurora::RenderMeshDesc{
                            .mesh          = aurora::RenderResourceBinding{meshKey, chunk.meshRevision},
                            .material      = material,
                            .subMesh       = 0,
                            .castShadow    = true,
                            .receiveShadow = true,
                        },
                    .revision = chunk.entityRevision,
                });
                ++ops;
            }
        }
        return ops;
    }

    void AuroraTerrainRenderAdaptor::Clear(aurora::FramePacket &packet, aurora::SceneId scene)
    {
        for (const auto &[coord, chunk] : chunks) {
            if (chunk.entity.scene == scene) {
                packet.commands.push_back(aurora::DestroyRenderEntity{.id = chunk.entity});
            }
        }
        chunks.clear();
        dirtyTiles.clear();
    }

    bool AuroraTerrainRenderAdaptor::HasChunk(const TerrainTileCoord &coord) const
    {
        return chunks.contains(coord);
    }

    uint32_t AuroraTerrainRenderAdaptor::GetActiveLod(const TerrainTileCoord &coord) const
    {
        const auto it = chunks.find(coord);
        return it == chunks.end() ? UINT32_MAX : it->second.lod;
    }

} // namespace sky::terrain
