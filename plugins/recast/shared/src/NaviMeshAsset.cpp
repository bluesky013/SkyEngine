//
// Created on 2026/09/21.
//

#include <navigation/NaviMeshAsset.h>

#include <navigation/NaviMeshFactory.h>

#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/SerializationContext.h>

#include <cmath>
#include <set>
#include <tuple>
#include <utility>

namespace sky::ai {

    namespace {
        constexpr uint32_t MAX_ASSET_TILES         = 65536;
        constexpr uint32_t MAX_OFFMESH_LINKS       = 65536;
        constexpr uint64_t MAX_ASSET_PAYLOAD_BYTES = 256ULL * 1024 * 1024;
        constexpr uint64_t MIN_TILE_BYTES          = sizeof(int32_t) * 2 + sizeof(uint32_t) * 2;
        constexpr uint64_t OFFMESH_LINK_BYTES =
            sizeof(float) * 7 + sizeof(uint8_t) * 2 + sizeof(uint16_t) + sizeof(uint32_t);

        using TileIdentity = std::tuple<int32_t, int32_t, uint32_t>;

        bool ValidModeRaw(uint32_t raw)
        {
            return raw < static_cast<uint32_t>(NaviMeshExportMode::END);
        }

        bool ValidVersion(uint32_t version)
        {
            return version == NaviMeshBuildParams::VERSION_V1 || version == NaviMeshBuildParams::CURRENT_VERSION;
        }

        bool ValidOffMeshLink(const NaviOffMeshLink &link)
        {
            return std::isfinite(link.start.x) && std::isfinite(link.start.y) && std::isfinite(link.start.z) &&
                   std::isfinite(link.end.x) && std::isfinite(link.end.y) && std::isfinite(link.end.z) &&
                   std::isfinite(link.radius) && link.radius > 0.f && IsValidNaviArea(link.area);
        }

        bool CanSave(const NaviMeshData &data)
        {
            if (!ValidModeRaw(static_cast<uint32_t>(data.mode)) || !ValidVersion(data.params.version) ||
                data.tiles.size() > MAX_ASSET_TILES || data.fullData.size() > MAX_ASSET_PAYLOAD_BYTES ||
                data.offMeshLinks.size() > MAX_OFFMESH_LINKS) {
                return false;
            }
            if (data.params.version == NaviMeshBuildParams::CURRENT_VERSION &&
                (data.params.maxTiles == 0 || data.params.maxTiles > (1U << 20) || data.params.tileVoxels < 0 || data.params.tileVoxels > 255)) {
                return false;
            }
            for (const auto &link : data.offMeshLinks) {
                if (!ValidOffMeshLink(link)) {
                    return false;
                }
            }
            uint64_t               bytes = data.fullData.size();
            std::set<TileIdentity> seen;
            for (const auto &tile : data.tiles) {
                if (tile.data.size() > MAX_ASSET_PAYLOAD_BYTES - bytes || !seen.emplace(tile.tx, tile.ty, tile.layer).second)
                    return false;
                bytes += tile.data.size();
            }
            return true;
        }

        void SaveVector3(BinaryOutputArchive &archive, const Vector3 &v)
        {
            archive.SaveValue(v.x);
            archive.SaveValue(v.y);
            archive.SaveValue(v.z);
        }

        void LoadVector3(BinaryInputArchive &archive, Vector3 &v)
        {
            archive.LoadValue(v.x);
            archive.LoadValue(v.y);
            archive.LoadValue(v.z);
        }

        void SaveRaw(BinaryOutputArchive &archive, const std::vector<uint8_t> &data)
        {
            const auto size = static_cast<uint32_t>(data.size());
            archive.SaveValue(size);
            if (size > 0) {
                archive.SaveValue(reinterpret_cast<const char *>(data.data()), size);
            }
        }

        bool LoadRaw(BinaryInputArchive &archive, std::vector<uint8_t> &data, uint64_t reservedBytes, uint64_t &payloadBytes)
        {
            uint32_t size = 0;
            archive.LoadValue(size);
            const uint64_t remaining = archive.GetRemainingBytes();
            if (!archive.IsValid() || size > MAX_ASSET_PAYLOAD_BYTES - payloadBytes || reservedBytes > remaining ||
                size > remaining - reservedBytes)
                return false;
            data.resize(size);
            if (size > 0) {
                archive.LoadValue(reinterpret_cast<char *>(data.data()), size);
            }
            payloadBytes += size;
            return archive.IsValid();
        }
    } // namespace

    void NaviMeshData::Save(BinaryOutputArchive &archive) const
    {
        if (!CanSave(*this)) {
            archive.Invalidate();
            return;
        }
        archive.SaveValue(static_cast<uint32_t>(mode));
        archive.SaveValue(params.version);

        archive.SaveValue(params.agent.height);
        archive.SaveValue(params.agent.radius);
        archive.SaveValue(params.agent.maxSlope);
        archive.SaveValue(params.agent.maxClimb);

        archive.SaveValue(params.resolution.cellSize);
        archive.SaveValue(params.resolution.cellHeight);
        archive.SaveValue(params.resolution.tileSize);

        archive.SaveValue(params.maxSimplificationError);
        archive.SaveValue(params.borderSize);

        SaveVector3(archive, params.bounds.min);
        SaveVector3(archive, params.bounds.max);

        if (params.version == NaviMeshBuildParams::CURRENT_VERSION) {
            archive.SaveValue(params.tileVoxels);
            archive.SaveValue(params.maxTiles);
        }

        archive.SaveValue(static_cast<uint32_t>(tiles.size()));
        for (const auto &tile : tiles) {
            archive.SaveValue(tile.tx);
            archive.SaveValue(tile.ty);
            archive.SaveValue(tile.layer);
            SaveRaw(archive, tile.data);
        }

        SaveRaw(archive, fullData);

        if (params.version == NaviMeshBuildParams::CURRENT_VERSION) {
            archive.SaveValue(static_cast<uint32_t>(offMeshLinks.size()));
            for (const auto &link : offMeshLinks) {
                SaveVector3(archive, link.start);
                SaveVector3(archive, link.end);
                archive.SaveValue(link.radius);
                archive.SaveValue(static_cast<uint8_t>(link.bidirectional ? 1u : 0u));
                archive.SaveValue(static_cast<uint8_t>(link.area));
                archive.SaveValue(link.flags);
                archive.SaveValue(link.userId);
            }
        }
    }

    void NaviMeshData::Load(BinaryInputArchive &archive)
    {
        NaviMeshData loaded;
        // Invalidate archive on failure without modifying caller's existing valid data.
        const auto fail = [&] { archive.Invalidate(); };

        uint32_t rawMode = 0;
        archive.LoadValue(rawMode);
        archive.LoadValue(loaded.params.version);
        if (!archive.IsValid() || !ValidModeRaw(rawMode) || !ValidVersion(loaded.params.version)) {
            fail();
            return;
        }
        loaded.mode = static_cast<NaviMeshExportMode>(rawMode);

        archive.LoadValue(loaded.params.agent.height);
        archive.LoadValue(loaded.params.agent.radius);
        archive.LoadValue(loaded.params.agent.maxSlope);
        archive.LoadValue(loaded.params.agent.maxClimb);

        archive.LoadValue(loaded.params.resolution.cellSize);
        archive.LoadValue(loaded.params.resolution.cellHeight);
        archive.LoadValue(loaded.params.resolution.tileSize);

        archive.LoadValue(loaded.params.maxSimplificationError);
        archive.LoadValue(loaded.params.borderSize);

        LoadVector3(archive, loaded.params.bounds.min);
        LoadVector3(archive, loaded.params.bounds.max);

        const bool isV2 = loaded.params.version == NaviMeshBuildParams::CURRENT_VERSION;
        if (isV2) {
            archive.LoadValue(loaded.params.tileVoxels);
            archive.LoadValue(loaded.params.maxTiles);
            if (!archive.IsValid() || loaded.params.tileVoxels < 0 || loaded.params.tileVoxels > 255 || loaded.params.maxTiles == 0 ||
                loaded.params.maxTiles > (1U << 20)) {
                fail();
                return;
            }
        } else {
            loaded.params.tileVoxels = ComputeTileVoxels(loaded.params.resolution.tileSize, loaded.params.resolution.cellSize);
            loaded.params.maxTiles   = NaviDefaults::MAX_TILES;
        }

        const uint64_t trailingHeaderBytes = isV2 ? sizeof(uint32_t) * 2 : sizeof(uint32_t);
        uint32_t       tileCount           = 0;
        archive.LoadValue(tileCount);
        const uint64_t remaining = archive.GetRemainingBytes();
        if (!archive.IsValid() || tileCount > MAX_ASSET_TILES || remaining < trailingHeaderBytes ||
            tileCount > (remaining - trailingHeaderBytes) / MIN_TILE_BYTES) {
            fail();
            return;
        }
        loaded.tiles.resize(tileCount);
        uint64_t               payloadBytes = 0;
        std::set<TileIdentity> seen;
        for (uint32_t i = 0; i < tileCount; ++i) {
            auto &tile = loaded.tiles[i];
            archive.LoadValue(tile.tx);
            archive.LoadValue(tile.ty);
            archive.LoadValue(tile.layer);
            const uint64_t reservedBytes = (tileCount - i - 1) * MIN_TILE_BYTES + trailingHeaderBytes;
            if (!archive.IsValid() || !seen.emplace(tile.tx, tile.ty, tile.layer).second ||
                !LoadRaw(archive, tile.data, reservedBytes, payloadBytes)) {
                fail();
                return;
            }
        }

        const uint64_t fullReserved = isV2 ? sizeof(uint32_t) : 0;
        if (!LoadRaw(archive, loaded.fullData, fullReserved, payloadBytes)) {
            fail();
            return;
        }

        if (isV2) {
            uint32_t linkCount = 0;
            archive.LoadValue(linkCount);
            const uint64_t linkRemaining = archive.GetRemainingBytes();
            if (!archive.IsValid() || linkCount > MAX_OFFMESH_LINKS ||
                linkCount > linkRemaining / OFFMESH_LINK_BYTES) {
                fail();
                return;
            }
            loaded.offMeshLinks.resize(linkCount);
            for (uint32_t i = 0; i < linkCount; ++i) {
                auto   &link       = loaded.offMeshLinks[i];
                uint8_t rawBidir   = 0;
                uint8_t rawArea    = 0;
                LoadVector3(archive, link.start);
                LoadVector3(archive, link.end);
                archive.LoadValue(link.radius);
                archive.LoadValue(rawBidir);
                archive.LoadValue(rawArea);
                archive.LoadValue(link.flags);
                archive.LoadValue(link.userId);
                if (!archive.IsValid() || rawBidir > 1 || rawArea >= static_cast<uint8_t>(NaviAreaType::END)) {
                    fail();
                    return;
                }
                link.bidirectional = rawBidir != 0;
                link.area          = static_cast<NaviAreaType>(rawArea);
                if (!ValidOffMeshLink(link)) {
                    fail();
                    return;
                }
            }
        }

        *this = std::move(loaded);
    }

    void NaviMeshData::Reflect(SerializationContext *context)
    {
        context->Register<NaviMeshData>("NaviMeshData").BinLoad<&NaviMeshData::Load>().BinSave<&NaviMeshData::Save>();
    }

    CounterPtr<NaviMesh> CreateNaviMeshFromAsset(const NaviMeshAssetPtr &asset)
    {
        if (asset == nullptr) {
            return {};
        }

        return asset->GetOrCreateResource([](Asset<NaviMesh> &inAsset) -> CounterPtr<NaviMesh> {
            auto mesh = NaviMeshFactory::Get()->CreateNaviMesh();
            if (mesh == nullptr) {
                return {};
            }

            if (!mesh->LoadData(inAsset.Data())) {
                return {};
            }

            return mesh;
        });
    }

} // namespace sky::ai
