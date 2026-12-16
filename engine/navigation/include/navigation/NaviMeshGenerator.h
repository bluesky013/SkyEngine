//
// Created by blues on 2024/10/11.
//

#pragma once

#include <core/async/Task.h>
#include <framework/world/World.h>
#include <navigation/NaviMesh.h>
#include <navigation/NaviMeshTypes.h>

#include <string_view>
#include <vector>

namespace sky::ai {

    class NaviMeshGenerator : public Task {
    public:
        NaviMeshGenerator()           = default;
        ~NaviMeshGenerator() override = default;

        virtual void             Setup(const WorldPtr &world) = 0;
        // Non-owning entry for world subsystems (e.g. TerrainSystem) so callers never synthesize a RefObject owner from a raw World*.
        virtual void             SetupBorrowed(World *world)
        {
            (void)world;
        }
        virtual bool             HasSucceeded() const         = 0;
        virtual std::string_view GetError() const             = 0;

        // Build params and per-tile payloads are emitted so offline tooling can persist a nav mesh asset
        // without touching backend types.
        virtual NaviMeshBuildParams GetBuildParams() const                = 0;
        virtual void                CollectTiles(NaviMeshData &out) const = 0;

        void SetExportMode(NaviMeshExportMode mode)
        {
            exportMode = mode;
        }
        NaviMeshExportMode GetExportMode() const
        {
            return exportMode;
        }

        // Restricts the build to a subset of tiles (incremental rebuild); empty means "all tiles".
        void SetRebuildTiles(const std::vector<NaviMeshTileCoord> &tiles)
        {
            rebuildTiles = tiles;
        }
        const std::vector<NaviMeshTileCoord> &GetRebuildTiles() const
        {
            return rebuildTiles;
        }

    protected:
        NaviMeshExportMode             exportMode = NaviMeshExportMode::Tiled;
        std::vector<NaviMeshTileCoord> rebuildTiles;
    };

} // namespace sky::ai
