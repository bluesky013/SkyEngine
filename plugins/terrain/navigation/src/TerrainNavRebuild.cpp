//
// Created on 2026/09/23.
//

#include <navigation/terrain/TerrainNavRebuild.h>

#include <navigation/INavigationSystem.h>
#include <navigation/NaviMeshFactory.h>

#include <terrain/TerrainAddress.h>
#include <terrain/TerrainQuery.h>
#include <terrain/TerrainSystemInterface.h>

#include <algorithm>
#include <cmath>

namespace sky::ai {

    namespace {

        inline uint64_t MakeNavTileKey(int32_t x, int32_t y)
        {
            return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint64_t>(static_cast<uint32_t>(y));
        }

        // Coverage probe: the region sink is a no-op; only the returned bool matters.
        class NullRegionSink : public terrain::ITerrainRegionSink {
        public:
            void OnTerrainTileLod0(const terrain::TerrainTileCoord &, const terrain::TerrainMeta &, const float *, uint32_t) override
            {
            }
        };

    } // namespace

    TerrainNavRebuildCoordinator::~TerrainNavRebuildCoordinator()
    {
        Shutdown();
    }

    World *TerrainNavRebuildCoordinator::ResolveWorld() const
    {
        return ownedWorld ? ownedWorld.Get() : borrowedWorld;
    }

    void TerrainNavRebuildCoordinator::Setup(terrain::ITerrainSystem *inTerrain, const NaviMeshBuildParams &inParams, const WorldPtr &inWorld)
    {
        Shutdown();
        terrain       = inTerrain;
        navParams     = inParams;
        ownedWorld    = inWorld;
        borrowedWorld = nullptr;
        if (terrain != nullptr) {
            terrain->AddChangeListener(this);
        }
    }

    void TerrainNavRebuildCoordinator::SetupBorrowed(terrain::ITerrainSystem *inTerrain, const NaviMeshBuildParams &inParams, World *inWorld)
    {
        Shutdown();
        terrain       = inTerrain;
        navParams     = inParams;
        ownedWorld    = nullptr;
        borrowedWorld = inWorld;
        if (terrain != nullptr) {
            terrain->AddChangeListener(this);
        }
    }

    void TerrainNavRebuildCoordinator::UpdateBuildParams(const NaviMeshBuildParams &inParams)
    {
        navParams = inParams;
    }

    void TerrainNavRebuildCoordinator::Shutdown()
    {
        if (terrain != nullptr) {
            terrain->RemoveChangeListener(this);
            terrain = nullptr;
        }
        if (inFlight && inFlight->IsWorking()) {
            inFlight->Wait();
        }
        inFlight = nullptr;
        inFlightTiles.clear();
        pendingTiles.clear();
        lastBuiltTiles.clear();
        consecutiveFailures   = 0;
        retryBackoffRemaining = 0;
        ownedWorld            = nullptr;
        borrowedWorld         = nullptr;
    }

    std::vector<NaviMeshTileCoord> TerrainNavRebuildCoordinator::MapTerrainTile(const terrain::TerrainTileCoord &coord) const
    {
        std::vector<NaviMeshTileCoord> tiles;
        if (terrain == nullptr) {
            return tiles;
        }

        const terrain::TerrainMeta &meta    = terrain->GetMeta();
        const float                 navTile = navParams.resolution.tileSize;
        if (navTile <= 0.f) {
            return tiles;
        }

        const Vector3 origin = terrain::TileToWorld(meta, coord);
        const float   size   = meta.GetTileWorldSize();

        const float startX = std::max(origin.x, navParams.bounds.min.x);
        const float endX   = std::min(origin.x + size, navParams.bounds.max.x);
        const float startZ = std::max(origin.z, navParams.bounds.min.z);
        const float endZ   = std::min(origin.z + size, navParams.bounds.max.z);
        if (startX >= endX || startZ >= endZ)
            return tiles;
        const int32_t minX = static_cast<int32_t>(std::floor((startX - navParams.bounds.min.x) / navTile));
        const int32_t maxX = static_cast<int32_t>(std::ceil((endX - navParams.bounds.min.x) / navTile)) - 1;
        const int32_t minY = static_cast<int32_t>(std::floor((startZ - navParams.bounds.min.z) / navTile));
        const int32_t maxY = static_cast<int32_t>(std::ceil((endZ - navParams.bounds.min.z) / navTile)) - 1;

        for (int32_t y = minY; y <= maxY; ++y) {
            for (int32_t x = minX; x <= maxX; ++x) {
                tiles.push_back(NaviMeshTileCoord{x, y});
            }
        }
        return tiles;
    }

    bool TerrainNavRebuildCoordinator::HasLod0Coverage(const NaviMeshTileCoord &tile) const
    {
        if (terrain == nullptr) {
            return false;
        }

        const float navTile = navParams.resolution.tileSize;
        const float border  = navParams.borderSize > 0 && navParams.resolution.cellSize > 0.f
                                  ? static_cast<float>(navParams.borderSize) * navParams.resolution.cellSize
                                  : 0.f;
        const float x0      = navParams.bounds.min.x + static_cast<float>(tile.x) * navTile;
        const float z0      = navParams.bounds.min.z + static_cast<float>(tile.y) * navTile;

        // Include Recast's border margin so GatherGeometry never fails on missing neighbor terrain tiles.
        const AABB region(
            Vector3(std::max(navParams.bounds.min.x, x0 - border), navParams.bounds.min.y, std::max(navParams.bounds.min.z, z0 - border)),
            Vector3(std::min(navParams.bounds.max.x, x0 + navTile + border), navParams.bounds.max.y,
                    std::min(navParams.bounds.max.z, z0 + navTile + border)));

        NullRegionSink sink;
        return terrain->SampleRegionLod0(region, sink);
    }

    void TerrainNavRebuildCoordinator::OnTerrainTilesChanged(const std::vector<terrain::TerrainTileCoord> &coords)
    {
        for (const auto &coord : coords) {
            for (const auto &tile : MapTerrainTile(coord)) {
                pendingTiles.insert(MakeNavTileKey(tile.x, tile.y));
            }
        }
    }

    uint32_t TerrainNavRebuildCoordinator::Update()
    {
        lastBuiltTiles.clear();
        if (inFlight) {
            if (inFlight->IsWorking())
                return 0;
            if (inFlight->HasSucceeded()) {
                consecutiveFailures   = 0;
                retryBackoffRemaining = 0;
                if (auto *liveWorld = ResolveWorld()) {
                    if (auto *navSys = static_cast<INavigationSystem *>(liveWorld->GetSubSystem(Name(INavigationSystem::NAME.data())))) {
                        navSys->OnNavMeshTilesChanged();
                    }
                }
            } else {
                for (const auto &tile : inFlightTiles)
                    pendingTiles.insert(MakeNavTileKey(tile.x, tile.y));
                consecutiveFailures = std::min(consecutiveFailures + 1, 8u);
                // Retry immediately after a single transient failure; apply exponential backoff on repeated failures.
                retryBackoffRemaining = consecutiveFailures <= 1 ? 0u : (1u << std::min(consecutiveFailures - 2u, 6u));
            }
            inFlight = nullptr;
            inFlightTiles.clear();
        }
        if (pendingTiles.empty()) {
            return 0;
        }
        if (retryBackoffRemaining > 0) {
            --retryBackoffRemaining;
            return 0;
        }

        std::vector<NaviMeshTileCoord> ordered;
        ordered.reserve(pendingTiles.size());
        for (const uint64_t key : pendingTiles) {
            ordered.push_back(NaviMeshTileCoord{static_cast<int32_t>(key >> 32), static_cast<int32_t>(key & 0xffffffffu)});
        }
        std::sort(ordered.begin(), ordered.end(),
                  [](const NaviMeshTileCoord &a, const NaviMeshTileCoord &b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });

        // Only rebuild tiles whose terrain LOD0 is resident; others stay queued (deferred).
        std::vector<NaviMeshTileCoord> ready;
        for (const auto &tile : ordered) {
            if (HasLod0Coverage(tile)) {
                ready.push_back(tile);
            }
        }
        if (ready.empty()) {
            return 0;
        }

        auto generator = NaviMeshFactory::Get()->CreateGenerator();
        if (generator == nullptr) {
            return 0;
        }

        generator->SetExportMode(NaviMeshExportMode::Tiled);
        generator->SetRebuildTiles(ready);
        if (ownedWorld) {
            generator->Setup(ownedWorld);
        } else if (borrowedWorld != nullptr) {
            generator->SetupBorrowed(borrowedWorld);
        } else {
            generator->Setup(nullptr);
        }
        generator->StartAsync();

        for (const auto &tile : ready) {
            pendingTiles.erase(MakeNavTileKey(tile.x, tile.y));
        }
        inFlight       = generator;
        inFlightTiles  = ready;
        lastBuiltTiles = ready;
        return static_cast<uint32_t>(ready.size());
    }

} // namespace sky::ai
