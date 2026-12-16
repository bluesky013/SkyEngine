//
// Created by blues on 2024/9/1.
//

#include <recast/RecastNaviMesh.h>
#include <core/environment/Singleton.h>

#include <recast/RecastConstants.h>
#include <recast/RecastDebugDraw.h>
#include <recast/RecastLz4Compressor.h>
#include <recast/RecastQueryFilter.h>
#include <recast/RecastTileCacheMeshProcessor.h>

#include <navigation/NaviMeshTypes.h>
#include <navigation/NaviPath.h>

#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <DetourTileCache.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <random>

namespace sky::ai {

    namespace {
        constexpr size_t MAX_POOLED_QUERIES = 16;

        bool IsFiniteVec3(const Vector3 &v)
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool IsValidExtents(const Vector3 &ext)
        {
            return IsFiniteVec3(ext) && ext.x > 0.f && ext.y > 0.f && ext.z > 0.f;
        }

        bool BuildDetourFilter(const NaviQueryFilter &filter, dtQueryFilter &out)
        {
            out.setIncludeFlags(filter.GetIncludeFlags());
            out.setExcludeFlags(filter.GetExcludeFlags());
            for (AreaId i = 0; i < DT_MAX_AREAS; ++i) {
                const float cost = filter.GetAreaCost(i);
                if (!std::isfinite(cost) || cost < 1.f) {
                    return false;
                }
                out.setAreaCost(i, cost);
            }
            return true;
        }

        float ThreadRandomUnit()
        {
            thread_local std::mt19937                          rng(0x5EED1234u);
            thread_local std::uniform_real_distribution<float> dist(0.f, 1.f);
            return dist(rng);
        }

        struct NavMeshSetHeader {
            int32_t         version;
            int32_t         tileCount;
            dtNavMeshParams params;
        };

        struct NavMeshTileHeader {
            dtTileRef tileRef;
            int32_t   dataSize;
        };

        constexpr int32_t NAVMESH_SET_VERSION = 1;
    } // namespace

    void RecastNaviMesh::QueryDeleter::operator()(dtNavMeshQuery *q) const
    {
        if (q != nullptr) {
            dtFreeNavMeshQuery(q);
        }
    }

    RecastNaviMesh::ScopedQuery::ScopedQuery(const RecastNaviMesh &inOwner) : owner(inOwner), query(inOwner.AcquireQueryUnlocked())
    {
    }

    RecastNaviMesh::ScopedQuery::~ScopedQuery()
    {
        if (query) {
            owner.ReleaseQueryUnlocked(std::move(query));
        }
    }

    RecastNavData::~RecastNavData()
    {
        if (data != nullptr) {
            dtFree(data);
        }
    }

    RecastNaviMesh::RecastNaviMesh() = default;

    RecastNaviMesh::~RecastNaviMesh()
    {
        ResetNavMesh();
    }

    const void *RecastNaviMesh::BackendOwnerTag()
    {
        struct OwnerToken final : public Singleton<OwnerToken> {};
        return OwnerToken::Get();
    }

    RecastNaviMesh::PooledQueryPtr RecastNaviMesh::AcquireQueryUnlocked() const
    {
        if (navMesh == nullptr) {
            return {};
        }
        {
            std::lock_guard<std::mutex> lock(queryPoolMutex);
            if (!queryPool.empty()) {
                auto q = std::move(queryPool.back());
                queryPool.pop_back();
                return q;
            }
        }
        PooledQueryPtr created(dtAllocNavMeshQuery());
        if (!created || dtStatusFailed(created->init(navMesh, RECAST_MAX_QUERY_NODES))) {
            return {};
        }
        return created;
    }

    void RecastNaviMesh::ReleaseQueryUnlocked(PooledQueryPtr query) const
    {
        if (!query) {
            return;
        }
        std::lock_guard<std::mutex> lock(queryPoolMutex);
        if (queryPool.size() < MAX_POOLED_QUERIES) {
            queryPool.push_back(std::move(query));
        }
    }

    bool RecastNaviMesh::BuildNavMesh(const RecastNaviMapConfig &config)
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        ResetNavMesh();
        if (!BuildNavMeshUnlocked(config)) {
            return false;
        }
        BumpRevision();
        return true;
    }

    bool RecastNaviMesh::BuildNavMeshUnlocked(const RecastNaviMapConfig &config)
    {
        navMesh = dtAllocNavMesh();
        if (navMesh == nullptr) {
            return false;
        }

        dtNavMeshParams params = {};
        std::copy(buildBounds.min.v, buildBounds.min.v + 3, params.orig);
        params.tileWidth  = resolution.tileSize;
        params.tileHeight = resolution.tileSize;
        params.maxTiles   = static_cast<int>(config.maxTiles);
        params.maxPolys   = static_cast<int>(config.maxPolys);
#ifndef DT_POLYREF64
        if (config.maxTiles == 0 || config.maxTiles > (1U << 20)) {
            ResetNavMesh();
            return false;
        }
        uint32_t tileBits = 0;
        for (uint32_t capacity = 1; capacity < config.maxTiles; capacity <<= 1) {
            ++tileBits;
        }
        // Detour reserves at least ten salt bits in a 32-bit polygon reference.
        params.maxPolys = static_cast<int>(std::min(config.maxPolys, 1U << (22U - tileBits)));
#endif

        auto status = navMesh->init(&params);
        if (dtStatusFailed(status)) {
            dtFreeNavMesh(navMesh);
            navMesh = nullptr;
            return false;
        }

        return true;
    }

    bool RecastNaviMesh::BuildNavQuery()
    {
        std::shared_lock<std::shared_mutex> lock(queryMutex);
        return BuildNavQueryUnlocked();
    }

    bool RecastNaviMesh::BuildNavQueryUnlocked()
    {
        if (navMesh == nullptr) {
            return false;
        }
        ScopedQuery scoped(*this);
        return scoped.Get() != nullptr;
    }

    void RecastNaviMesh::BuildDebugGeometry(NaviDebugGeometry &out) const
    {
        std::shared_lock<std::shared_mutex> lock(queryMutex);
        if (navMesh == nullptr) {
            out.vertices.clear();
            return;
        }

        RecastBuildNavMeshGeometry(*navMesh, out);
    }

    void RecastNaviMesh::BuildCategorizedDebugGeometry(NaviCategorizedDebugGeometry &out, const NaviDebugDrawOptions &options) const
    {
        out = {};
        std::shared_lock<std::shared_mutex> lock(queryMutex);
        if (options.showNavMesh && navMesh != nullptr) {
            RecastBuildNavMeshGeometry(*navMesh, out.navMesh);
        }
        if (options.showObstacles && !activeObstacles.empty()) {
            std::vector<RecastDebugObstacle> snapshot;
            snapshot.reserve(activeObstacles.size());
            for (const auto &[id, obs] : activeObstacles) {
                snapshot.push_back(obs);
            }
            RecastAppendObstaclesGeometry(snapshot, out.obstacles);
        }
        if (options.showOffMeshLinks && !offMeshLinks.empty()) {
            RecastAppendOffMeshLinksGeometry(offMeshLinks, out.offMeshLinks);
        }
    }

    NaviMeshStats RecastNaviMesh::GetStats() const
    {
        std::shared_lock<std::shared_mutex> lock(queryMutex);
        NaviMeshStats                       stats;
        stats.obstacleCount    = static_cast<uint32_t>(activeObstacles.size());
        stats.offMeshLinkCount = static_cast<uint32_t>(offMeshLinks.size());
        stats.revision         = GetRevision();
        if (navMesh != nullptr) {
            const dtNavMesh *mesh = navMesh;
            for (int i = 0; i < mesh->getMaxTiles(); ++i) {
                const dtMeshTile *tile = mesh->getTile(i);
                if (tile != nullptr && tile->header != nullptr) {
                    ++stats.tileCount;
                    stats.polyCount += static_cast<uint32_t>(tile->header->polyCount);
                }
            }
        }
        return stats;
    }

    bool RecastNaviMesh::Serialize(std::vector<uint8_t> &out) const
    {
        std::shared_lock<std::shared_mutex> lock(queryMutex);
        return SerializeUnlocked(out);
    }

    bool RecastNaviMesh::SerializeUnlocked(std::vector<uint8_t> &out) const
    {
        if (navMesh == nullptr) {
            return false;
        }

        const dtNavMeshParams *params = navMesh->getParams();
        if (params == nullptr) {
            return false;
        }

        const dtNavMesh *mesh = navMesh;

        NavMeshSetHeader header = {};
        header.version          = NAVMESH_SET_VERSION;
        header.tileCount        = 0;
        header.params           = *params;

        for (int i = 0; i < mesh->getMaxTiles(); ++i) {
            const dtMeshTile *tile = mesh->getTile(i);
            if (tile != nullptr && tile->header != nullptr) {
                header.tileCount++;
            }
        }

        out.clear();
        const auto append = [&out](const void *data, size_t size) {
            const auto *bytes = static_cast<const uint8_t *>(data);
            out.insert(out.end(), bytes, bytes + size);
        };

        append(&header, sizeof(header));

        for (int i = 0; i < mesh->getMaxTiles(); ++i) {
            const dtMeshTile *tile = mesh->getTile(i);
            if (tile == nullptr || tile->header == nullptr) {
                continue;
            }

            NavMeshTileHeader tileHeader = {};
            tileHeader.tileRef           = mesh->getTileRef(tile);
            tileHeader.dataSize          = static_cast<int32_t>(tile->dataSize);
            append(&tileHeader, sizeof(tileHeader));
            append(tile->data, tile->dataSize);
        }

        return true;
    }

    bool RecastNaviMesh::Deserialize(const std::vector<uint8_t> &in)
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        if (!DeserializeUnlocked(in)) {
            return false;
        }
        BumpRevision();
        return true;
    }

    bool RecastNaviMesh::DeserializeUnlocked(const std::vector<uint8_t> &in)
    {
        ResetNavMesh();

        if (in.size() < sizeof(NavMeshSetHeader)) {
            return false;
        }

        size_t           offset = 0;
        NavMeshSetHeader header;
        std::memcpy(&header, in.data(), sizeof(header));
        offset += sizeof(header);

        if (header.version != NAVMESH_SET_VERSION || header.tileCount < 0 || header.params.maxTiles <= 0 || header.params.maxTiles > (1 << 20) ||
            header.params.maxPolys <= 0 || header.params.maxPolys > (1 << 22) || header.tileCount > header.params.maxTiles ||
            static_cast<size_t>(header.tileCount) > (in.size() - offset) / (sizeof(NavMeshTileHeader) + sizeof(dtMeshHeader)) ||
            !std::isfinite(header.params.tileWidth) || header.params.tileWidth <= 0.f || !std::isfinite(header.params.tileHeight) ||
            header.params.tileHeight <= 0.f) {
            return false;
        }

        for (int i = 0; i < 3; ++i) {
            if (!std::isfinite(header.params.orig[i])) {
                return false;
            }
        }
#ifndef DT_POLYREF64
        uint32_t tileBits = 0, polyBits = 0;
        for (uint32_t capacity = 1; capacity < static_cast<uint32_t>(header.params.maxTiles); capacity <<= 1)
            ++tileBits;
        for (uint32_t capacity = 1; capacity < static_cast<uint32_t>(header.params.maxPolys); capacity <<= 1)
            ++polyBits;
        if (tileBits + polyBits > 22) {
            return false;
        }
#endif
        navMesh = dtAllocNavMesh();
        if (navMesh == nullptr) {
            return false;
        }

        if (dtStatusFailed(navMesh->init(&header.params))) {
            ResetNavMesh();
            return false;
        }

        for (int32_t i = 0; i < header.tileCount; ++i) {
            if (offset + sizeof(NavMeshTileHeader) > in.size()) {
                ResetNavMesh();
                return false;
            }

            NavMeshTileHeader tileHeader;
            std::memcpy(&tileHeader, in.data() + offset, sizeof(tileHeader));
            offset += sizeof(tileHeader);

            if (tileHeader.dataSize < static_cast<int32_t>(sizeof(dtMeshHeader)) || static_cast<size_t>(tileHeader.dataSize) > in.size() - offset) {
                ResetNavMesh();
                return false;
            }

            dtMeshHeader tile = {};
            std::memcpy(&tile, in.data() + offset, sizeof(tile));
            size_t     required = (sizeof(tile) + 3u) & ~size_t(3);
            const auto addBlock = [&](int count, size_t stride) {
                if (count < 0 || static_cast<size_t>(count) > static_cast<size_t>(tileHeader.dataSize) / stride) {
                    return false;
                }
                const size_t size = (static_cast<size_t>(count) * stride + 3u) & ~size_t(3);
                if (required > static_cast<size_t>(tileHeader.dataSize) || size > static_cast<size_t>(tileHeader.dataSize) - required) {
                    return false;
                }
                required += size;
                return true;
            };
            if (tile.magic != DT_NAVMESH_MAGIC || tile.version != DT_NAVMESH_VERSION || tile.polyCount <= 0 ||
                tile.polyCount > header.params.maxPolys || tile.vertCount <= 0 || tile.vertCount > 65535 || tile.detailMeshCount < 0 ||
                tile.detailMeshCount > tile.polyCount || tile.offMeshBase < 0 || tile.offMeshBase > tile.polyCount ||
                !addBlock(tile.vertCount, sizeof(float) * 3) || !addBlock(tile.polyCount, sizeof(dtPoly)) ||
                !addBlock(tile.maxLinkCount, sizeof(dtLink)) || !addBlock(tile.detailMeshCount, sizeof(dtPolyDetail)) ||
                !addBlock(tile.detailVertCount, sizeof(float) * 3) || !addBlock(tile.detailTriCount, 4) ||
                !addBlock(tile.bvNodeCount, sizeof(dtBVNode)) || !addBlock(tile.offMeshConCount, sizeof(dtOffMeshConnection))) {
                ResetNavMesh();
                return false;
            }

            auto *data = static_cast<uint8_t *>(dtAlloc(tileHeader.dataSize, DT_ALLOC_PERM));
            if (data == nullptr) {
                ResetNavMesh();
                return false;
            }
            std::memcpy(data, in.data() + offset, tileHeader.dataSize);
            offset += tileHeader.dataSize;

            if (dtStatusFailed(navMesh->addTile(data, tileHeader.dataSize, DT_TILE_FREE_DATA, tileHeader.tileRef, 0))) {
                dtFree(data);
                ResetNavMesh();
                return false;
            }
        }

        if (!BuildNavQueryUnlocked()) {
            ResetNavMesh();
            return false;
        }
        return true;
    }

    void RecastNaviMesh::Clear()
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        ResetNavMesh();
        BumpRevision();
    }

    void RecastNaviMesh::ResetNavMesh()
    {
        const bool hadMesh = navMesh != nullptr || tileCache != nullptr || !activeObstacles.empty();
        {
            std::lock_guard<std::mutex> poolLock(queryPoolMutex);
            queryPool.clear();
        }
        activeObstacles.clear();
        obstaclesPending = false;
        ++meshGeneration;

        if (tileCache != nullptr) {
            dtFreeTileCache(tileCache);
            tileCache = nullptr;
        }

        if (navMesh != nullptr) {
            dtFreeNavMesh(navMesh);
            navMesh = nullptr;
        }
        if (hadMesh) {
            BumpRevision();
        }
    }

    bool RecastNaviMesh::InitTileCache(const NaviMeshBuildParams &params)
    {
        tileCache = dtAllocTileCache();
        if (tileCache == nullptr) {
            return false;
        }

        const int tileWidth = params.tileVoxels > 0 ? params.tileVoxels : ComputeTileVoxels(resolution.tileSize, resolution.cellSize);
        if (tileWidth <= 0 || tileWidth > 255) {
            dtFreeTileCache(tileCache);
            tileCache = nullptr;
            return false;
        }

        dtTileCacheParams tcParams = {};
        std::copy(buildBounds.min.v, buildBounds.min.v + 3, tcParams.orig);
        tcParams.cs                     = resolution.cellSize;
        tcParams.ch                     = resolution.cellHeight;
        tcParams.width                  = tileWidth;
        tcParams.height                 = tileWidth;
        tcParams.maxSimplificationError = params.maxSimplificationError;
        tcParams.walkableHeight         = agentCfg.height;
        tcParams.walkableRadius         = agentCfg.radius;
        tcParams.walkableClimb          = agentCfg.maxClimb;
        tcParams.maxTiles               = static_cast<int>(GetMaxTiles());
        tcParams.maxObstacles           = RECAST_MAX_OBSTACLES;

        meshProcessor.SetOffMeshLinks(offMeshLinks);

        if (dtStatusFailed(tileCache->init(&tcParams, &tileCacheAlloc, &compressor, &meshProcessor))) {
            dtFreeTileCache(tileCache);
            tileCache = nullptr;
            return false;
        }

        return true;
    }

    bool RecastNaviMesh::PrepareStreaming(const NaviMeshBuildParams &params)
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        if (!PrepareStreamingUnlocked(params)) {
            return false;
        }
        BumpRevision();
        return true;
    }

    bool RecastNaviMesh::PrepareStreamingUnlocked(const NaviMeshBuildParams &params)
    {
        ResetNavMesh();

        const auto   &res        = params.resolution;
        const auto   &agent      = params.agent;
        const int32_t tileVoxels = params.tileVoxels > 0 ? params.tileVoxels : ComputeTileVoxels(res.tileSize, res.cellSize);
        if ((params.version != NaviMeshBuildParams::VERSION_V1 && params.version != NaviMeshBuildParams::CURRENT_VERSION) ||
            !std::isfinite(res.cellSize) || res.cellSize <= 0.f || !std::isfinite(res.cellHeight) || res.cellHeight <= 0.f ||
            !std::isfinite(res.tileSize) || tileVoxels <= 0 || tileVoxels > 255 || !std::isfinite(agent.height) || agent.height <= 0.f ||
            !std::isfinite(agent.radius) || agent.radius < 0.f || !std::isfinite(agent.maxClimb) || agent.maxClimb < 0.f ||
            !std::isfinite(agent.maxSlope) || agent.maxSlope < 0.f || agent.maxSlope >= 90.f || !std::isfinite(params.maxSimplificationError) ||
            params.maxSimplificationError < 0.f) {
            return false;
        }
        for (int i = 0; i < 3; ++i) {
            if (!std::isfinite(params.bounds.min.v[i]) || !std::isfinite(params.bounds.max.v[i]) ||
                params.bounds.min.v[i] >= params.bounds.max.v[i]) {
                return false;
            }
        }

        agentCfg            = params.agent;
        resolution          = params.resolution;
        resolution.tileSize = static_cast<float>(tileVoxels) * res.cellSize;
        buildBounds         = params.bounds;
        SetMaxSimplificationError(params.maxSimplificationError);
        if (params.version == NaviMeshBuildParams::CURRENT_VERSION && params.maxTiles > 0 && params.maxTiles <= (1U << 20)) {
            SetMaxTiles(params.maxTiles);
        }

        RecastNaviMapConfig navConfig = {};
        navConfig.maxTiles            = GetMaxTiles();
        if (!BuildNavMeshUnlocked(navConfig)) {
            return false;
        }

        NaviMeshBuildParams normalized = params;
        normalized.resolution          = resolution;
        normalized.tileVoxels          = tileVoxels;
        if (!InitTileCache(normalized)) {
            ResetNavMesh();
            return false;
        }

        if (!BuildNavQueryUnlocked()) {
            ResetNavMesh();
            return false;
        }
        return true;
    }

    bool RecastNaviMesh::AddTile(const NaviMeshTilePayload &tile)
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        if (!AddTileUnlocked(tile)) {
            return false;
        }
        BumpRevision();
        return true;
    }

    bool RecastNaviMesh::AddTileUnlocked(const NaviMeshTilePayload &tile)
    {
        if (navMesh == nullptr || tileCache == nullptr || tile.data.size() < sizeof(dtTileCacheLayerHeader) ||
            tile.data.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
            return false;
        }

        dtTileCacheLayerHeader header = {};
        std::memcpy(&header, tile.data.data(), sizeof(header));
        if (header.magic != DT_TILECACHE_MAGIC || header.version != DT_TILECACHE_VERSION || header.tx != tile.tx || header.ty != tile.ty ||
            header.tlayer != static_cast<int>(tile.layer) || header.width == 0 || header.height == 0 ||
            header.width > tileCache->getParams()->width || header.height > tileCache->getParams()->height || header.minx > header.maxx ||
            header.miny > header.maxy || header.maxx >= header.width || header.maxy >= header.height ||
            tileCache->getTileAt(tile.tx, tile.ty, header.tlayer) != nullptr) {
            return false;
        }

        auto *buffer = static_cast<uint8_t *>(dtAlloc(tile.data.size(), DT_ALLOC_PERM));
        if (buffer == nullptr) {
            return false;
        }
        std::memcpy(buffer, tile.data.data(), tile.data.size());

        dtCompressedTileRef tileRef = 0;
        if (dtStatusFailed(tileCache->addTile(buffer, static_cast<int>(tile.data.size()), DT_COMPRESSEDTILE_FREE_DATA, &tileRef))) {
            dtFree(buffer);
            return false;
        }

        if (dtStatusFailed(tileCache->buildNavMeshTile(tileRef, navMesh))) {
            tileCache->removeTile(tileRef, nullptr, nullptr);
            return false;
        }
        return true;
    }

    bool RecastNaviMesh::LoadData(const NaviMeshData &data)
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        if (data.mode == NaviMeshExportMode::Full) {
            if (!DeserializeUnlocked(data.fullData)) {
                return false;
            }
            agentCfg     = data.params.agent;
            resolution   = data.params.resolution;
            buildBounds  = data.params.bounds;
            offMeshLinks = data.offMeshLinks;
            meshProcessor.SetOffMeshLinks(offMeshLinks);
            SetMaxSimplificationError(data.params.maxSimplificationError);
            if (data.params.version == NaviMeshBuildParams::CURRENT_VERSION && data.params.maxTiles > 0) {
                SetMaxTiles(data.params.maxTiles);
            }
            BumpRevision();
            return true;
        }

        if (data.mode != NaviMeshExportMode::Tiled) {
            return false;
        }

        const auto priorLinks = offMeshLinks;
        offMeshLinks          = data.offMeshLinks;
        if (!PrepareStreamingUnlocked(data.params)) {
            offMeshLinks = priorLinks;
            meshProcessor.SetOffMeshLinks(offMeshLinks);
            return false;
        }

        for (const auto &tile : data.tiles) {
            if (!AddTileUnlocked(tile)) {
                offMeshLinks = priorLinks;
                meshProcessor.SetOffMeshLinks(offMeshLinks);
                ResetNavMesh();
                return false;
            }
        }

        BumpRevision();
        return true;
    }

    bool RecastNaviMesh::RemoveTile(const NaviMeshTileCoord &coord)
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        if (!RemoveTileUnlocked(coord)) {
            return false;
        }
        BumpRevision();
        return true;
    }

    bool RecastNaviMesh::RemoveTileUnlocked(const NaviMeshTileCoord &coord)
    {
        if (navMesh == nullptr) {
            return false;
        }

        if (tileCache != nullptr) {
            for (int i = 0; i < tileCache->getTileCount(); ++i) {
                const auto *tile = tileCache->getTile(i);
                if (tile->header != nullptr && tile->header->tx == coord.x && tile->header->ty == coord.y) {
                    if (dtStatusFailed(tileCache->removeTile(tileCache->getTileRef(tile), nullptr, nullptr))) {
                        return false;
                    }
                }
            }
        }

        if (navMesh != nullptr) {
            for (int i = 0; i < navMesh->getMaxTiles(); ++i) {
                const auto *tile = static_cast<const dtNavMesh *>(navMesh)->getTile(i);
                if (tile->header != nullptr && tile->header->x == coord.x && tile->header->y == coord.y) {
                    if (dtStatusFailed(navMesh->removeTile(navMesh->getTileRef(tile), nullptr, nullptr))) {
                        return false;
                    }
                }
            }
        }

        return true;
    }

    bool RecastNaviMesh::ApplyBuild(const NaviMeshData &data, const std::vector<NaviMeshTileCoord> &rebuiltTiles)
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        if (data.mode != NaviMeshExportMode::Tiled) {
            return false;
        }
        if (rebuiltTiles.empty()) {
            const auto priorLinks = offMeshLinks;
            offMeshLinks          = data.offMeshLinks;
            if (!PrepareStreamingUnlocked(data.params)) {
                offMeshLinks = priorLinks;
                meshProcessor.SetOffMeshLinks(offMeshLinks);
                return false;
            }
            for (const auto &tile : data.tiles) {
                if (!AddTileUnlocked(tile)) {
                    offMeshLinks = priorLinks;
                    meshProcessor.SetOffMeshLinks(offMeshLinks);
                    ResetNavMesh();
                    return false;
                }
            }
            BumpRevision();
            return true;
        }

        if (navMesh == nullptr || tileCache == nullptr) {
            return false;
        }
        const auto   *params     = tileCache->getParams();
        const int32_t dataVoxels = data.params.tileVoxels > 0 ? data.params.tileVoxels
                                                              : ComputeTileVoxels(data.params.resolution.tileSize, data.params.resolution.cellSize);
        if (params->cs != data.params.resolution.cellSize || params->ch != data.params.resolution.cellHeight || params->width != dataVoxels ||
            params->walkableHeight != data.params.agent.height || params->walkableRadius != data.params.agent.radius ||
            params->walkableClimb != data.params.agent.maxClimb || params->maxSimplificationError != data.params.maxSimplificationError) {
            return false;
        }
        for (int i = 0; i < 3; ++i) {
            if (params->orig[i] != data.params.bounds.min.v[i]) {
                return false;
            }
        }
        for (const auto &tile : data.tiles) {
            const bool inRebuilt = std::any_of(rebuiltTiles.begin(), rebuiltTiles.end(),
                                               [&](const NaviMeshTileCoord &c) { return c.x == tile.tx && c.y == tile.ty; });
            if (!inRebuilt) {
                return false;
            }
        }

        // Snapshot prior compressed tiles for rebuilt coordinates so a failed install rolls back cleanly.
        std::vector<NaviMeshTilePayload> backup;
        for (const auto &coord : rebuiltTiles) {
            for (int i = 0; i < tileCache->getTileCount(); ++i) {
                const auto *tile = tileCache->getTile(i);
                if (tile != nullptr && tile->header != nullptr && tile->data != nullptr && tile->dataSize > 0 && tile->header->tx == coord.x &&
                    tile->header->ty == coord.y) {
                    NaviMeshTilePayload saved;
                    saved.tx    = tile->header->tx;
                    saved.ty    = tile->header->ty;
                    saved.layer = static_cast<uint32_t>(tile->header->tlayer);
                    saved.data.assign(tile->data, tile->data + tile->dataSize);
                    backup.emplace_back(std::move(saved));
                }
            }
        }

        const auto priorLinks = offMeshLinks;
        offMeshLinks          = data.offMeshLinks;
        meshProcessor.SetOffMeshLinks(offMeshLinks);

        for (const auto &coord : rebuiltTiles) {
            RemoveTileUnlocked(coord);
        }

        bool ok = true;
        for (const auto &tile : data.tiles) {
            if (!AddTileUnlocked(tile)) {
                ok = false;
                break;
            }
        }

        if (!ok) {
            for (const auto &coord : rebuiltTiles) {
                RemoveTileUnlocked(coord);
            }
            offMeshLinks = priorLinks;
            meshProcessor.SetOffMeshLinks(offMeshLinks);
            for (const auto &saved : backup) {
                AddTileUnlocked(saved);
            }
            return false;
        }

        BumpRevision();
        return true;
    }

    NaviQueryResult RecastNaviMesh::QueryPath(
        const Vector3 &start, const Vector3 &end, const NaviQueryFilterPtr &filter, const NaviPathQueryParam &param, NaviPath &out) const
    {
        out.Reset();

        std::shared_lock<std::shared_mutex> lock(queryMutex);
        if (navMesh == nullptr || filter == nullptr || !IsFiniteVec3(start) || !IsFiniteVec3(end) || !IsValidExtents(param.searchExtents)) {
            return NaviQueryResult::FAILED;
        }

        ScopedQuery scoped(*this);
        auto       *query = scoped.Get();
        if (query == nullptr) {
            return NaviQueryResult::FAILED;
        }

        dtQueryFilter rcFilter;
        if (!BuildDetourFilter(*filter, rcFilter)) {
            return NaviQueryResult::FAILED;
        }

        dtPolyRef startPoly = 0;
        dtPolyRef endPoly   = 0;
        Vector3   rcStart   = {};
        Vector3   rcEnd     = {};

        if (dtStatusFailed(query->findNearestPoly(start.v, param.searchExtents.v, &rcFilter, &startPoly, rcStart.v)) || startPoly == 0) {
            return NaviQueryResult::FAILED;
        }

        if (dtStatusFailed(query->findNearestPoly(end.v, param.searchExtents.v, &rcFilter, &endPoly, rcEnd.v)) || endPoly == 0) {
            return NaviQueryResult::FAILED;
        }

        const int              maxPath = static_cast<int>(std::clamp<uint32_t>(param.maxPoints, 2u, 4096u));
        std::vector<dtPolyRef> queryPath(static_cast<size_t>(maxPath));
        int                    pathCount = 0;
        const auto             pathStatus =
            query->findPath(startPoly, endPoly, rcStart.v, rcEnd.v, &rcFilter, queryPath.data(), &pathCount, maxPath);
        if (dtStatusFailed(pathStatus) || pathCount == 0) {
            return NaviQueryResult::FAILED;
        }

        const bool isPartial = dtStatusDetail(pathStatus, DT_PARTIAL_RESULT) || queryPath[pathCount - 1] != endPoly;
        if (!param.allowPartialPath &&
            (isPartial || dtStatusDetail(pathStatus, DT_BUFFER_TOO_SMALL | DT_OUT_OF_NODES))) {
            return NaviQueryResult::FAILED;
        }

        Vector3 effectiveEnd = rcEnd;
        if (isPartial) {
            query->closestPointOnPoly(queryPath[pathCount - 1], rcEnd.v, effectiveEnd.v, nullptr);
        }
        queryPath.resize(static_cast<size_t>(pathCount));

        std::vector<Vector3>   straightPath(static_cast<size_t>(maxPath));
        std::vector<uint8_t>   straightPathFlags(static_cast<size_t>(maxPath));
        std::vector<dtPolyRef> straightPathPolys(static_cast<size_t>(maxPath));
        int                    straightCount  = 0;
        const auto             straightStatus = query->findStraightPath(rcStart.v, effectiveEnd.v, queryPath.data(), pathCount,
                                                                        straightPath.front().v, straightPathFlags.data(), straightPathPolys.data(),
                                                                        &straightCount, maxPath);
        if (dtStatusFailed(straightStatus) || (!param.allowPartialPath && dtStatusDetail(straightStatus, DT_BUFFER_TOO_SMALL)) ||
            straightCount == 0) {
            return NaviQueryResult::FAILED;
        }

        out.points.reserve(static_cast<size_t>(straightCount));
        out.flags.reserve(static_cast<size_t>(straightCount));
        for (int i = 0; i < straightCount; ++i) {
            out.points.push_back(straightPath[static_cast<size_t>(i)]);
            out.flags.push_back(straightPathFlags[static_cast<size_t>(i)]);
        }
        out.partial = isPartial;
        out.result  = NaviQueryResult::SUCCESS;
        return NaviQueryResult::SUCCESS;
    }

    NaviQueryResult RecastNaviMesh::FindNearestPoint(
        const Vector3 &point, const Vector3 &extents, const NaviQueryFilterPtr &filter, NaviPointHit &out) const
    {
        out = {};
        std::shared_lock<std::shared_mutex> lock(queryMutex);
        if (navMesh == nullptr || filter == nullptr || !IsFiniteVec3(point) || !IsValidExtents(extents)) {
            return NaviQueryResult::FAILED;
        }
        ScopedQuery scoped(*this);
        auto       *query = scoped.Get();
        if (query == nullptr) {
            return NaviQueryResult::FAILED;
        }
        dtQueryFilter rcFilter;
        if (!BuildDetourFilter(*filter, rcFilter)) {
            return NaviQueryResult::FAILED;
        }
        dtPolyRef poly = 0;
        Vector3   nearest;
        if (dtStatusFailed(query->findNearestPoly(point.v, extents.v, &rcFilter, &poly, nearest.v)) || poly == 0) {
            return NaviQueryResult::FAILED;
        }
        out.point   = nearest;
        out.polyRef = static_cast<uint64_t>(poly);
        out.valid   = true;
        return NaviQueryResult::SUCCESS;
    }

    NaviQueryResult RecastNaviMesh::Raycast(
        const Vector3 &start, const Vector3 &end, const Vector3 &extents, const NaviQueryFilterPtr &filter, NaviRaycastHit &out) const
    {
        out = {};
        std::shared_lock<std::shared_mutex> lock(queryMutex);
        if (navMesh == nullptr || filter == nullptr || !IsFiniteVec3(start) || !IsFiniteVec3(end) || !IsValidExtents(extents)) {
            return NaviQueryResult::FAILED;
        }
        ScopedQuery scoped(*this);
        auto       *query = scoped.Get();
        if (query == nullptr) {
            return NaviQueryResult::FAILED;
        }
        dtQueryFilter rcFilter;
        if (!BuildDetourFilter(*filter, rcFilter)) {
            return NaviQueryResult::FAILED;
        }
        dtPolyRef startPoly = 0;
        Vector3   rcStart;
        if (dtStatusFailed(query->findNearestPoly(start.v, extents.v, &rcFilter, &startPoly, rcStart.v)) || startPoly == 0) {
            return NaviQueryResult::FAILED;
        }
        float                  t = 0.f;
        Vector3                normal;
        std::vector<dtPolyRef> polys(RECAST_MAX_QUERY_PATH);
        int                    polyCount = 0;
        const auto             status =
            query->raycast(startPoly, rcStart.v, end.v, &rcFilter, &t, normal.v, polys.data(), &polyCount, RECAST_MAX_QUERY_PATH);
        if (dtStatusFailed(status)) {
            return NaviQueryResult::FAILED;
        }
        const float clampedT = std::clamp(t, 0.f, 1.f);
        out.t                = clampedT;
        out.hit              = t < 1.f;
        out.hitPoint         = rcStart + (end - rcStart) * clampedT;
        out.hitNormal        = out.hit ? normal : VEC3_ZERO;
        return NaviQueryResult::SUCCESS;
    }

    NaviQueryResult RecastNaviMesh::FindRandomPoint(const NaviQueryFilterPtr &filter, NaviPointHit &out) const
    {
        out = {};
        std::shared_lock<std::shared_mutex> lock(queryMutex);
        if (navMesh == nullptr || filter == nullptr) {
            return NaviQueryResult::FAILED;
        }
        ScopedQuery scoped(*this);
        auto       *query = scoped.Get();
        if (query == nullptr) {
            return NaviQueryResult::FAILED;
        }
        dtQueryFilter rcFilter;
        if (!BuildDetourFilter(*filter, rcFilter)) {
            return NaviQueryResult::FAILED;
        }
        dtPolyRef poly = 0;
        Vector3   pt;
        if (dtStatusFailed(query->findRandomPoint(&rcFilter, &ThreadRandomUnit, &poly, pt.v)) || poly == 0) {
            return NaviQueryResult::FAILED;
        }
        out.point   = pt;
        out.polyRef = static_cast<uint64_t>(poly);
        out.valid   = true;
        return NaviQueryResult::SUCCESS;
    }

    NaviQueryResult RecastNaviMesh::FindRandomPointAroundCircle(
        const Vector3 &center, float maxRadius, const Vector3 &extents, const NaviQueryFilterPtr &filter, NaviPointHit &out) const
    {
        out = {};
        std::shared_lock<std::shared_mutex> lock(queryMutex);
        if (navMesh == nullptr || filter == nullptr || !IsFiniteVec3(center) || !std::isfinite(maxRadius) || maxRadius <= 0.f ||
            !IsValidExtents(extents)) {
            return NaviQueryResult::FAILED;
        }
        ScopedQuery scoped(*this);
        auto       *query = scoped.Get();
        if (query == nullptr) {
            return NaviQueryResult::FAILED;
        }
        dtQueryFilter rcFilter;
        if (!BuildDetourFilter(*filter, rcFilter)) {
            return NaviQueryResult::FAILED;
        }
        dtPolyRef centerPoly = 0;
        Vector3   rcCenter;
        if (dtStatusFailed(query->findNearestPoly(center.v, extents.v, &rcFilter, &centerPoly, rcCenter.v)) || centerPoly == 0) {
            return NaviQueryResult::FAILED;
        }
        dtPolyRef poly = 0;
        Vector3   pt;
        if (dtStatusFailed(query->findRandomPointAroundCircle(centerPoly, rcCenter.v, maxRadius, &rcFilter, &ThreadRandomUnit, &poly, pt.v)) ||
            poly == 0) {
            return NaviQueryResult::FAILED;
        }
        out.point   = pt;
        out.polyRef = static_cast<uint64_t>(poly);
        out.valid   = true;
        return NaviQueryResult::SUCCESS;
    }

    NaviObstacleId RecastNaviMesh::AddCylinderObstacle(const Vector3 &position, float radius, float height)
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        if (tileCache == nullptr || navMesh == nullptr || !IsFiniteVec3(position) || !std::isfinite(radius) || radius <= 0.f ||
            !std::isfinite(height) || height <= 0.f) {
            return INVALID_NAVI_OBSTACLE;
        }
        dtObstacleRef ref = 0;
        if (dtStatusFailed(tileCache->addObstacle(position.v, radius, height, &ref)) || ref == 0) {
            return INVALID_NAVI_OBSTACLE;
        }
        const auto id = static_cast<NaviObstacleId>(ref);
        RecastDebugObstacle debug;
        debug.shape    = NaviObstacleShape::Cylinder;
        debug.position = position;
        debug.radius   = radius;
        debug.height   = height;
        activeObstacles.emplace(id, debug);
        obstaclesPending = true;
        BumpRevision();
        return id;
    }

    NaviObstacleId RecastNaviMesh::AddBoxObstacle(const Vector3 &center, const Vector3 &halfExtents, float yRadians)
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        if (tileCache == nullptr || navMesh == nullptr || !IsFiniteVec3(center) || !IsValidExtents(halfExtents) || !std::isfinite(yRadians)) {
            return INVALID_NAVI_OBSTACLE;
        }
        dtObstacleRef ref = 0;
        if (dtStatusFailed(tileCache->addBoxObstacle(center.v, halfExtents.v, yRadians, &ref)) || ref == 0) {
            return INVALID_NAVI_OBSTACLE;
        }
        const auto id = static_cast<NaviObstacleId>(ref);
        RecastDebugObstacle debug;
        debug.shape       = NaviObstacleShape::Box;
        debug.position    = center;
        debug.halfExtents = halfExtents;
        debug.yRadians    = yRadians;
        activeObstacles.emplace(id, debug);
        obstaclesPending = true;
        BumpRevision();
        return id;
    }

    bool RecastNaviMesh::RemoveObstacle(NaviObstacleId id)
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        if (tileCache == nullptr || id == INVALID_NAVI_OBSTACLE || !activeObstacles.contains(id)) {
            return false;
        }
        if (dtStatusFailed(tileCache->removeObstacle(static_cast<dtObstacleRef>(id)))) {
            return false;
        }
        activeObstacles.erase(id);
        obstaclesPending = true;
        BumpRevision();
        return true;
    }

    bool RecastNaviMesh::UpdateObstacles(uint32_t maxUpdates)
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        if (tileCache == nullptr || navMesh == nullptr) {
            return false;
        }
        const uint32_t limit      = std::max(1u, maxUpdates);
        const bool     hadPending = obstaclesPending;
        bool           upToDate   = false;
        bool           changed    = false;
        for (uint32_t i = 0; i < limit; ++i) {
            const dtStatus st = tileCache->update(0.f, navMesh, &upToDate);
            if (dtStatusFailed(st)) {
                return false;
            }
            if (!upToDate) {
                changed = true;
            } else {
                obstaclesPending = false;
                break;
            }
        }
        if (changed || hadPending) {
            BumpRevision();
        }
        return true;
    }

    uint32_t RecastNaviMesh::GetObstacleCount() const
    {
        std::shared_lock<std::shared_mutex> lock(queryMutex);
        return static_cast<uint32_t>(activeObstacles.size());
    }

    void RecastNaviMesh::SetOffMeshLinks(const std::vector<NaviOffMeshLink> &links)
    {
        std::unique_lock<std::shared_mutex> lock(queryMutex);
        offMeshLinks = links;
        meshProcessor.SetOffMeshLinks(offMeshLinks);
        BumpRevision();
    }

} // namespace sky::ai
