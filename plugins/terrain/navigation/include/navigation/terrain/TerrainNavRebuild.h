//
// Created on 2026/09/23.
//

#pragma once

#include <framework/world/World.h>

#include <navigation/NaviMesh.h>
#include <navigation/NaviMeshGenerator.h>
#include <navigation/NaviMeshTypes.h>

#include <terrain/TerrainRegion.h>
#include <terrain/TerrainTypes.h>

#include <cstdint>
#include <unordered_set>
#include <vector>

namespace sky::terrain {
    class ITerrainSystem;
} // namespace sky::terrain

namespace sky::ai {

    // Rebuilds overlapping nav tiles only when terrain LOD0 is resident.
    // Failed builds and changes arriving during a build remain queued with backoff on repeated failures.
    class TerrainNavRebuildCoordinator : public terrain::ITerrainChangeListener {
    public:
        TerrainNavRebuildCoordinator() = default;
        ~TerrainNavRebuildCoordinator() override;

        void Setup(terrain::ITerrainSystem *inTerrain, const NaviMeshBuildParams &inParams, const WorldPtr &inWorld);
        // Non-owning variant for world subsystems (e.g. TerrainSystem) to avoid World <-> Subsystem reference cycles.
        void SetupBorrowed(terrain::ITerrainSystem *inTerrain, const NaviMeshBuildParams &inParams, World *inWorld);
        void UpdateBuildParams(const NaviMeshBuildParams &inParams);
        void Shutdown();

        // ITerrainChangeListener: queue overlapping nav tiles for rebuild.
        void OnTerrainTilesChanged(const std::vector<terrain::TerrainTileCoord> &coords) override;

        // Rebuilds pending nav tiles whose region has resident terrain LOD0; returns the count rebuilt.
        uint32_t Update();

        uint32_t GetPendingCount() const
        {
            return static_cast<uint32_t>(pendingTiles.size());
        }
        const std::vector<NaviMeshTileCoord> &GetLastBuiltTiles() const
        {
            return lastBuiltTiles;
        }
        uint32_t GetConsecutiveFailures() const
        {
            return consecutiveFailures;
        }

    private:
        std::vector<NaviMeshTileCoord> MapTerrainTile(const terrain::TerrainTileCoord &coord) const;
        bool                           HasLod0Coverage(const NaviMeshTileCoord &tile) const;
        World                         *ResolveWorld() const;

        terrain::ITerrainSystem *terrain = nullptr;
        NaviMeshBuildParams      navParams;
        WorldPtr                 ownedWorld;
        World                   *borrowedWorld = nullptr;

        CounterPtr<NaviMeshGenerator>  inFlight;
        std::vector<NaviMeshTileCoord> inFlightTiles;
        std::unordered_set<uint64_t>   pendingTiles;
        std::vector<NaviMeshTileCoord> lastBuiltTiles;
        uint32_t                       consecutiveFailures   = 0;
        uint32_t                       retryBackoffRemaining = 0;
    };

} // namespace sky::ai
