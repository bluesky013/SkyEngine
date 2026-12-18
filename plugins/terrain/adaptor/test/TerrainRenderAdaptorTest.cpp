//
// Created on 2026/12/15.
//

#include <core/async/Task.h>
#include <terrain/TerrainField.h>
#include <terrain/TerrainGenerator.h>
#include <terrain/TerrainSystem.h>
#include <terrain/adaptor/TerrainRenderAdaptor.h>

#include <cstring>
#include <gtest/gtest.h>

using namespace sky;
using namespace sky::terrain;

namespace {
    TerrainAssetData MakeFlatTerrainAsset(uint32_t tileSize, float resolution, uint32_t tilesX, uint32_t tilesY, float heightValue)
    {
        TerrainAssetData data;
        data.meta.tileSize     = tileSize;
        data.meta.resolution   = resolution;
        data.meta.heightFormat = TerrainHeightFormat::R32_SFLOAT;
        data.meta.heightScale  = 1.f;
        data.meta.heightOffset = 0.f;
        data.meta.tileCountX   = tilesX;
        data.meta.tileCountY   = tilesY;
        data.meta.lodCount     = 3;

        const uint32_t vertSize  = tileSize + 1u;
        const uint32_t vertCount = vertSize * vertSize;
        for (uint32_t ty = 0; ty < tilesY; ++ty) {
            for (uint32_t tx = 0; tx < tilesX; ++tx) {
                TerrainTilePayload tile;
                tile.coord = {static_cast<int32_t>(tx), static_cast<int32_t>(ty)};
                TerrainLodPayload lod0;
                lod0.height.resize(static_cast<size_t>(vertCount) * sizeof(float));
                for (uint32_t i = 0; i < vertCount; ++i) {
                    const float h = heightValue + static_cast<float>(i % vertSize) * 0.25f;
                    std::memcpy(lod0.height.data() + static_cast<size_t>(i) * sizeof(float), &h, sizeof(float));
                }
                tile.lods.push_back(std::move(lod0));
                data.tiles.push_back(std::move(tile));

                TerrainTileInfo info{};
                info.coord    = {static_cast<int32_t>(tx), static_cast<int32_t>(ty)};
                info.lodCount = 1;
                data.manifest.push_back(info);
            }
        }
        return data;
    }
} // namespace

TEST(TerrainRenderAdaptorTest, BuildsLodMeshesWithSkirtsAndValidAuroraPayloads)
{
    TerrainAssetData asset = MakeFlatTerrainAsset(8, 2.f, 1, 1, 10.f);
    TerrainField     field;
    field.SetMeta(asset.meta);
    ASSERT_TRUE(field.AddTile({0, 0}, asset.tiles[0].lods[0]));

    TerrainChunkMeshData lod0, lod1;
    TerrainRenderMeshOptions opts{.skirtDepth = 4.f, .generateSkirts = true};
    ASSERT_TRUE(BuildTerrainTileMesh(field, {0, 0}, 0, opts, lod0));
    ASSERT_TRUE(BuildTerrainTileMesh(field, {0, 0}, 1, opts, lod1));

    // LOD0 has 9x9 grid (81) + 4*9 skirt verts (36) = 117 verts.
    EXPECT_EQ(lod0.vertices.size(), 117u);
    // LOD1 has 5x5 grid (25) + 4*5 skirt verts (20) = 45 verts.
    EXPECT_EQ(lod1.vertices.size(), 45u);
    EXPECT_LT(lod1.indices.size(), lod0.indices.size());
    EXPECT_FLOAT_EQ(lod0.bounds.min.y, 10.f - 4.f);

    aurora::RenderResourceKey     key{Uuid::Create(), 1, 1, 1};
    aurora::RenderResourcePayload payload;
    ASSERT_TRUE(PackTerrainChunkRenderPayload(lod0, key, payload));
    ASSERT_TRUE(payload.mesh.has_value());
    EXPECT_EQ(payload.mesh->lods.size(), 1u);
    EXPECT_EQ(payload.mesh->lods[0].command.indexCount, lod0.indices.size());
    EXPECT_TRUE(payload.metadata.bounds.has_value());
}

TEST(TerrainRenderAdaptorTest, SyncsResidencyAndDirtyTileEditsIntoFramePacket)
{
    TerrainAssetData asset = MakeFlatTerrainAsset(8, 2.f, 2, 1, 5.f);
    TerrainSystem    system;
    ASSERT_TRUE(system.Setup(asset));
    system.SetStreamingEnabled(true);
    system.SetStreamingFocus(Vector3(16.f, 0.f, 8.f));
    system.SetStreamingRadii(128.f, 192.f);
    system.SetLoadBudget(16);
    for (int i = 0; i < 16; ++i) {
        system.Tick(0.f);
        TaskExecutor::Get()->WaitForAll();
        system.Tick(0.f);
        if (system.GetPendingLoadCount() == 0 && system.GetLoadedTileCount() >= 2u) {
            break;
        }
    }
    ASSERT_EQ(system.GetLoadedTileCount(), 2u);

    AuroraTerrainRenderAdaptor adaptor;
    system.AddChangeListener(&adaptor);

    aurora::FramePacket          packet;
    const aurora::SceneId        scene{1, 1};
    aurora::RenderResourceBinding material{{Uuid::Create(), 1, 1, 1}, 1};

    const uint32_t firstSync = adaptor.Sync(system, packet, scene, material, 1);
    EXPECT_EQ(firstSync, 2u);
    EXPECT_EQ(adaptor.GetActiveChunkCount(), 2u);
    EXPECT_TRUE(adaptor.HasChunk({0, 0}));
    EXPECT_TRUE(adaptor.HasChunk({1, 0}));

    // Verify ResourceCpuReady + CreateRenderEntity were emitted.
    uint32_t readyCount = 0, createCount = 0, updateCount = 0, destroyCount = 0;
    for (const auto &cmd : packet.commands) {
        if (std::holds_alternative<aurora::ResourceCpuReady>(cmd))
            ++readyCount;
        else if (std::holds_alternative<aurora::CreateRenderEntity>(cmd))
            ++createCount;
    }
    EXPECT_EQ(readyCount, 2u);
    EXPECT_EQ(createCount, 2u);

    // In-place dirty notification (e.g. after live TerrainField::FlattenBox/FlattenPolyline) emits SetRenderMesh.
    packet.commands.clear();
    adaptor.OnTerrainTilesChanged({{0, 0}});
    const uint32_t dirtySync = adaptor.Sync(system, packet, scene, material, 1);
    EXPECT_EQ(dirtySync, 1u);
    for (const auto &cmd : packet.commands) {
        if (std::holds_alternative<aurora::SetRenderMesh>(cmd))
            ++updateCount;
    }
    EXPECT_EQ(updateCount, 1u);

    // Full invalidation + re-stream via TerrainSystem::NotifyTilesChanged also updates cleanly in-place.
    packet.commands.clear();
    system.NotifyTilesChanged({{1, 0}});
    for (int i = 0; i < 16; ++i) {
        system.Tick(0.f);
        TaskExecutor::Get()->WaitForAll();
        system.Tick(0.f);
        if (system.GetPendingLoadCount() == 0 && system.GetLoadedTileCount() >= 2u) {
            break;
        }
    }
    const uint32_t restreamSync = adaptor.Sync(system, packet, scene, material, 1);
    EXPECT_EQ(restreamSync, 1u);
    EXPECT_EQ(adaptor.GetActiveChunkCount(), 2u);

    packet.commands.clear();
    adaptor.Clear(packet, scene);
    EXPECT_EQ(adaptor.GetActiveChunkCount(), 0u);
    for (const auto &cmd : packet.commands) {
        if (std::holds_alternative<aurora::DestroyRenderEntity>(cmd))
            ++destroyCount;
    }
    EXPECT_EQ(destroyCount, 2u);
    system.RemoveChangeListener(&adaptor);
}
