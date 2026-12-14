//
// Created on 2026/09/22.
//

#include <vegetation/VegetationAsset.h>

#include <framework/asset/AssetManager.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/SerializationContext.h>

namespace sky::vegetation {

    namespace {
        constexpr uint32_t MAX_VEGETATION_BIOMES        = 1024;
        constexpr uint32_t MAX_VEGETATION_SPECIES       = 1024;
        constexpr uint32_t MAX_VEGETATION_DENSITY_MAPS  = 4096;
        constexpr uint32_t MAX_VEGETATION_INSTANCES     = 4U * 1024U * 1024U;
        constexpr uint32_t MAX_VEGETATION_UUID_STR      = 256;
        constexpr uint64_t MAX_VEGETATION_PAYLOAD_BYTES = 256ULL * 1024 * 1024;
        constexpr uint64_t MIN_BIOME_BYTES              = sizeof(uint32_t) * 3 + sizeof(float) * 6;
        constexpr uint64_t MIN_SPECIES_BYTES            = sizeof(uint32_t) + sizeof(float) * 5;
        constexpr uint64_t MIN_DENSITY_MAP_BYTES        = sizeof(float) * 4 + sizeof(uint32_t) * 3;
        constexpr uint64_t MIN_INSTANCE_BYTES           = sizeof(float) * 5 + sizeof(uint32_t) * 2;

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
            if (!archive.IsValid() || size > MAX_VEGETATION_PAYLOAD_BYTES - payloadBytes || !RemainingBytes(archive, remaining) || size > remaining) {
                return false;
            }
            data.resize(size);
            if (size > 0) {
                archive.LoadValue(reinterpret_cast<char *>(data.data()), size);
            }
            payloadBytes += size;
            return archive.IsValid();
        }

        bool LoadBoundedString(BinaryInputArchive &archive, std::string &out, uint32_t maxLen)
        {
            uint32_t len = 0;
            archive.LoadValue(len);
            uint64_t remaining = 0;
            if (!archive.IsValid() || len > maxLen || !RemainingBytes(archive, remaining) || len > remaining) {
                return false;
            }
            out.resize(len);
            if (len > 0) {
                archive.LoadValue(out.data(), len);
            }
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

    void VegetationAssetData::Save(BinaryOutputArchive &archive) const
    {
        if (version != 1 || palette.biomes.size() > MAX_VEGETATION_BIOMES || densityMaps.size() > MAX_VEGETATION_DENSITY_MAPS ||
            instances.size() > MAX_VEGETATION_INSTANCES) {
            archive.Invalidate();
            return;
        }
        archive.SaveValue(version);
        archive.SaveValue(config.seed);
        archive.SaveValue(config.pointsPerSquareMeter);

        archive.SaveValue(static_cast<uint32_t>(palette.biomes.size()));
        for (const auto &biome : palette.biomes) {
            archive.SaveValue(biome.id);
            archive.SaveValue(biome.minSlopeDeg);
            archive.SaveValue(biome.maxSlopeDeg);
            archive.SaveValue(biome.minHeight);
            archive.SaveValue(biome.maxHeight);
            archive.SaveValue(biome.layerIndex);
            archive.SaveValue(biome.minLayerWeight);
            archive.SaveValue(biome.density);

            archive.SaveValue(static_cast<uint32_t>(biome.species.size()));
            for (const auto &species : biome.species) {
                archive.SaveValue(species.mesh.ToString());
                archive.SaveValue(species.density);
                archive.SaveValue(species.scaleMin);
                archive.SaveValue(species.scaleMax);
                archive.SaveValue(species.rotationJitter);
                archive.SaveValue(species.windResponse);
            }
        }

        archive.SaveValue(static_cast<uint32_t>(densityMaps.size()));
        for (const auto &map : densityMaps) {
            SaveVec3(archive, map.origin);
            archive.SaveValue(map.resolution);
            archive.SaveValue(map.sizeX);
            archive.SaveValue(map.sizeY);
            SaveRaw(archive, map.data);
        }

        archive.SaveValue(static_cast<uint32_t>(instances.size()));
        for (const auto &instance : instances) {
            SaveVec3(archive, instance.position);
            archive.SaveValue(instance.rotation);
            archive.SaveValue(instance.scale);
            archive.SaveValue(instance.biomeId);
            archive.SaveValue(instance.speciesIndex);
        }
    }

    void VegetationAssetData::Load(BinaryInputArchive &archive)
    {
        VegetationAssetData candidate;
        archive.LoadValue(candidate.version);
        archive.LoadValue(candidate.config.seed);
        archive.LoadValue(candidate.config.pointsPerSquareMeter);
        if (!archive.IsValid() || candidate.version != 1) {
            archive.Invalidate();
            return;
        }

        uint32_t biomeCount = 0;
        archive.LoadValue(biomeCount);
        uint64_t remaining = 0;
        if (!archive.IsValid() || biomeCount > MAX_VEGETATION_BIOMES || !RemainingBytes(archive, remaining) ||
            biomeCount > remaining / MIN_BIOME_BYTES) {
            archive.Invalidate();
            return;
        }
        candidate.palette.biomes.resize(biomeCount);
        for (auto &biome : candidate.palette.biomes) {
            archive.LoadValue(biome.id);
            archive.LoadValue(biome.minSlopeDeg);
            archive.LoadValue(biome.maxSlopeDeg);
            archive.LoadValue(biome.minHeight);
            archive.LoadValue(biome.maxHeight);
            archive.LoadValue(biome.layerIndex);
            archive.LoadValue(biome.minLayerWeight);
            archive.LoadValue(biome.density);

            uint32_t speciesCount = 0;
            archive.LoadValue(speciesCount);
            if (!archive.IsValid() || speciesCount > MAX_VEGETATION_SPECIES || !RemainingBytes(archive, remaining) ||
                speciesCount > remaining / MIN_SPECIES_BYTES) {
                archive.Invalidate();
                return;
            }
            biome.species.resize(speciesCount);
            for (auto &species : biome.species) {
                std::string meshStr;
                if (!LoadBoundedString(archive, meshStr, MAX_VEGETATION_UUID_STR)) {
                    archive.Invalidate();
                    return;
                }
                species.mesh = Uuid::CreateFromString(meshStr);
                archive.LoadValue(species.density);
                archive.LoadValue(species.scaleMin);
                archive.LoadValue(species.scaleMax);
                archive.LoadValue(species.rotationJitter);
                archive.LoadValue(species.windResponse);
                if (!archive.IsValid()) {
                    return;
                }
            }
        }

        uint32_t mapCount = 0;
        archive.LoadValue(mapCount);
        if (!archive.IsValid() || mapCount > MAX_VEGETATION_DENSITY_MAPS || !RemainingBytes(archive, remaining) ||
            mapCount > remaining / MIN_DENSITY_MAP_BYTES) {
            archive.Invalidate();
            return;
        }
        candidate.densityMaps.resize(mapCount);
        uint64_t payloadBytes = 0;
        for (auto &map : candidate.densityMaps) {
            LoadVec3(archive, map.origin);
            archive.LoadValue(map.resolution);
            archive.LoadValue(map.sizeX);
            archive.LoadValue(map.sizeY);
            if (!LoadRaw(archive, map.data, payloadBytes)) {
                archive.Invalidate();
                return;
            }
        }

        uint32_t instanceCount = 0;
        archive.LoadValue(instanceCount);
        if (!archive.IsValid() || instanceCount > MAX_VEGETATION_INSTANCES || !RemainingBytes(archive, remaining) ||
            instanceCount > remaining / MIN_INSTANCE_BYTES) {
            archive.Invalidate();
            return;
        }
        candidate.instances.resize(instanceCount);
        for (auto &instance : candidate.instances) {
            LoadVec3(archive, instance.position);
            archive.LoadValue(instance.rotation);
            archive.LoadValue(instance.scale);
            archive.LoadValue(instance.biomeId);
            archive.LoadValue(instance.speciesIndex);
            if (!archive.IsValid()) {
                return;
            }
        }
        *this = std::move(candidate);
    }

    void VegetationAssetData::Reflect(SerializationContext *context)
    {
        context->Register<VegetationAssetData>("VegetationAssetData")
            .BinLoad<&VegetationAssetData::Load>()
            .BinSave<&VegetationAssetData::Save>();
    }

    void VegetationSourceData::Reflect(SerializationContext *context)
    {
        context->Register<VegetationSourceData>("VegetationSourceData")
            .Member<&VegetationSourceData::seed>("seed")
            .Member<&VegetationSourceData::pointsPerSquareMeter>("pointsPerSquareMeter")
            .Member<&VegetationSourceData::paletteSource>("paletteSource")
            .Member<&VegetationSourceData::biomeCount>("biomeCount");
    }

    void RegisterVegetationAssetType()
    {
        VegetationAssetData::Reflect(SerializationContext::Get());
        VegetationSourceData::Reflect(SerializationContext::Get());
        AssetManager::Get()->RegisterAssetHandler<VegetationAsset>();
    }

} // namespace sky::vegetation
