//
// Created on 2026/09/22.
//

#include <terrain/TerrainAsset.h>

#include <framework/asset/AssetManager.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/SerializationContext.h>

namespace sky::terrain {

    namespace {
        constexpr uint32_t MAX_TERRAIN_MANIFEST      = 65536;
        constexpr uint32_t MAX_TERRAIN_TILES         = 65536;
        constexpr uint32_t MAX_TERRAIN_LODS          = 16;
        constexpr uint32_t MAX_TERRAIN_SPLATS        = 64;
        constexpr uint64_t MAX_TERRAIN_PAYLOAD_BYTES = 512ULL * 1024 * 1024;
        constexpr uint64_t MIN_MANIFEST_ENTRY_BYTES  = sizeof(int32_t) * 2 + sizeof(float) * 8 + sizeof(uint32_t);
        constexpr uint64_t MIN_TILE_ENTRY_BYTES      = sizeof(int32_t) * 2 + sizeof(uint32_t);
        constexpr uint64_t MIN_LOD_ENTRY_BYTES       = sizeof(uint32_t) * 2;

        bool RemainingBytes(BinaryInputArchive &archive, uint64_t &remaining)
        {
            auto &stream = archive.GetStream().GetStream();
            if (!archive.IsValid() || !stream) {
                return false;
            }
            const auto position = stream.tellg();
            if (position < 0) {
                return false;
            }
            stream.seekg(0, std::ios::end);
            const auto end = stream.tellg();
            stream.seekg(position);
            if (!stream || end < position) {
                return false;
            }
            remaining = static_cast<uint64_t>(end - position);
            return true;
        }

        void SaveRaw(BinaryOutputArchive &archive, const std::vector<uint8_t> &data)
        {
            const auto size = static_cast<uint32_t>(data.size());
            archive.SaveValue(size);
            if (size > 0) {
                archive.SaveValue(reinterpret_cast<const char *>(data.data()), size);
            }
        }

        bool LoadRaw(BinaryInputArchive &archive, std::vector<uint8_t> &data, uint64_t &payloadBytes)
        {
            uint32_t size = 0;
            archive.LoadValue(size);
            uint64_t remaining = 0;
            if (!archive.IsValid() || size > MAX_TERRAIN_PAYLOAD_BYTES - payloadBytes || !RemainingBytes(archive, remaining) || size > remaining) {
                return false;
            }
            data.resize(size);
            if (size > 0) {
                archive.LoadValue(reinterpret_cast<char *>(data.data()), size);
            }
            payloadBytes += size;
            return archive.IsValid();
        }

        void SaveVec3(BinaryOutputArchive &archive, const Vector3 &v)
        {
            archive.SaveValue(v.x);
            archive.SaveValue(v.y);
            archive.SaveValue(v.z);
        }

        void LoadVec3(BinaryInputArchive &archive, Vector3 &v)
        {
            archive.LoadValue(v.x);
            archive.LoadValue(v.y);
            archive.LoadValue(v.z);
        }
    } // namespace

    void TerrainAssetData::Save(BinaryOutputArchive &archive) const
    {
        if (version != 1 || meta.heightFormat >= TerrainHeightFormat::END || manifest.size() > MAX_TERRAIN_MANIFEST ||
            tiles.size() > MAX_TERRAIN_TILES) {
            archive.Invalidate();
            return;
        }
        archive.SaveValue(version);

        archive.SaveValue(meta.tileSize);
        archive.SaveValue(meta.resolution);
        archive.SaveValue(meta.heightFormat);
        archive.SaveValue(meta.heightScale);
        archive.SaveValue(meta.heightOffset);
        archive.SaveValue(meta.tileCountX);
        archive.SaveValue(meta.tileCountY);
        archive.SaveValue(meta.layerCount);
        archive.SaveValue(meta.lodCount);
        SaveVec3(archive, meta.origin);

        archive.SaveValue(static_cast<uint32_t>(manifest.size()));
        for (const auto &info : manifest) {
            archive.SaveValue(info.coord.x);
            archive.SaveValue(info.coord.y);
            SaveVec3(archive, info.bounds.min);
            SaveVec3(archive, info.bounds.max);
            archive.SaveValue(info.minHeight);
            archive.SaveValue(info.maxHeight);
            archive.SaveValue(info.lodCount);
        }

        archive.SaveValue(static_cast<uint32_t>(tiles.size()));
        for (const auto &tile : tiles) {
            archive.SaveValue(tile.coord.x);
            archive.SaveValue(tile.coord.y);
            archive.SaveValue(static_cast<uint32_t>(tile.lods.size()));
            for (const auto &lod : tile.lods) {
                SaveRaw(archive, lod.height);
                archive.SaveValue(static_cast<uint32_t>(lod.splat.size()));
                for (const auto &splat : lod.splat) {
                    SaveRaw(archive, splat);
                }
            }
        }
    }

    void TerrainAssetData::Load(BinaryInputArchive &archive)
    {
        TerrainAssetData candidate;
        archive.LoadValue(candidate.version);
        if (!archive.IsValid() || candidate.version != 1) {
            archive.Invalidate();
            return;
        }

        uint8_t heightFormatValue = 0;
        archive.LoadValue(candidate.meta.tileSize);
        archive.LoadValue(candidate.meta.resolution);
        archive.LoadValue(heightFormatValue);
        archive.LoadValue(candidate.meta.heightScale);
        archive.LoadValue(candidate.meta.heightOffset);
        archive.LoadValue(candidate.meta.tileCountX);
        archive.LoadValue(candidate.meta.tileCountY);
        archive.LoadValue(candidate.meta.layerCount);
        archive.LoadValue(candidate.meta.lodCount);
        LoadVec3(archive, candidate.meta.origin);
        if (!archive.IsValid() || heightFormatValue >= static_cast<uint8_t>(TerrainHeightFormat::END)) {
            archive.Invalidate();
            return;
        }
        candidate.meta.heightFormat = static_cast<TerrainHeightFormat>(heightFormatValue);

        uint32_t manifestCount = 0;
        archive.LoadValue(manifestCount);
        uint64_t remaining = 0;
        if (!archive.IsValid() || manifestCount > MAX_TERRAIN_MANIFEST || !RemainingBytes(archive, remaining) ||
            manifestCount > remaining / MIN_MANIFEST_ENTRY_BYTES) {
            archive.Invalidate();
            return;
        }
        candidate.manifest.resize(manifestCount);
        for (auto &info : candidate.manifest) {
            archive.LoadValue(info.coord.x);
            archive.LoadValue(info.coord.y);
            LoadVec3(archive, info.bounds.min);
            LoadVec3(archive, info.bounds.max);
            archive.LoadValue(info.minHeight);
            archive.LoadValue(info.maxHeight);
            archive.LoadValue(info.lodCount);
            if (!archive.IsValid()) {
                return;
            }
        }

        uint32_t tileCount = 0;
        archive.LoadValue(tileCount);
        if (!archive.IsValid() || tileCount > MAX_TERRAIN_TILES || !RemainingBytes(archive, remaining) ||
            tileCount > remaining / MIN_TILE_ENTRY_BYTES) {
            archive.Invalidate();
            return;
        }
        candidate.tiles.resize(tileCount);
        uint64_t payloadBytes = 0;
        for (auto &tile : candidate.tiles) {
            archive.LoadValue(tile.coord.x);
            archive.LoadValue(tile.coord.y);
            uint32_t lodCount = 0;
            archive.LoadValue(lodCount);
            if (!archive.IsValid() || lodCount > MAX_TERRAIN_LODS || !RemainingBytes(archive, remaining) ||
                lodCount > remaining / MIN_LOD_ENTRY_BYTES) {
                archive.Invalidate();
                return;
            }
            tile.lods.resize(lodCount);
            for (auto &lod : tile.lods) {
                if (!LoadRaw(archive, lod.height, payloadBytes)) {
                    archive.Invalidate();
                    return;
                }
                uint32_t splatCount = 0;
                archive.LoadValue(splatCount);
                if (!archive.IsValid() || splatCount > MAX_TERRAIN_SPLATS || !RemainingBytes(archive, remaining) ||
                    splatCount > remaining / sizeof(uint32_t)) {
                    archive.Invalidate();
                    return;
                }
                lod.splat.resize(splatCount);
                for (auto &splat : lod.splat) {
                    if (!LoadRaw(archive, splat, payloadBytes)) {
                        archive.Invalidate();
                        return;
                    }
                }
            }
        }
        if (!archive.IsValid()) {
            return;
        }
        *this = std::move(candidate);
    }

    void TerrainAssetData::Reflect(SerializationContext *context)
    {
        context->Register<TerrainAssetData>("TerrainAssetData")
            .BinLoad<&TerrainAssetData::Load>()
            .BinSave<&TerrainAssetData::Save>();
    }

    void RegisterTerrainAssetType()
    {
        TerrainAssetData::Reflect(SerializationContext::Get());
        AssetManager::Get()->RegisterAssetHandler<TerrainAsset>();
    }

} // namespace sky::terrain
