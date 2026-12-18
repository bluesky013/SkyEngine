//
// Created on 2026/12/02.
//

#include <aurora/cook/mesh/AuroraMeshBuilder.h>

#include <aurora/adaptor/assets/MeshAsset.h>
#include <aurora/cook/mesh/MeshSource.h>
#include <core/hash/Sha256.h>
#include <framework/asset/AssetManager.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

namespace sky::aurora {
    namespace {
        bool Hash(std::span<const uint8_t> bytes, std::string &output)
        {
            const auto hash = Sha256(bytes);
            output.clear();
            for (const auto byte : hash) {
                output += "0123456789abcdef"[byte >> 4];
                output += "0123456789abcdef"[byte & 15];
            }
            return true;
        }
    } // namespace
    ProductStatus AuroraMeshBuilder::InspectProductStatistics(const AssetBuildRequest &request, std::string &output) const
    {
        if (!request.assetInfo || !request.file || !request.publication || request.inputFingerprint.empty())
            return {ProductError::InvalidData, "statistics requires the captured successful cook request"};
        std::unique_ptr<AssetPublicationScope> scope;
        if (const auto status = request.publication->Acquire(scope); !status)
            return status;
        std::vector<uint8_t> sourceBytes;
        if (!request.file->ReadBin(sourceBytes))
            return {ProductError::IOError, "statistics source read failed"};
        std::vector<cook::CookMeshSource> sources;
        if (const auto status = cook::LoadMeshSources(sourceBytes, request.assetInfo->ext, sources); !status)
            return {ProductError::InvalidData, status.message};
        if (sources.size() != 1 || sources.front().Skinned())
            return {ProductError::InvalidData, "module statistics supports one rigid mesh source"};
        for (const auto &primitive : sources.front().primitives)
            for (uint32_t i = 0; i < 16; ++i)
                if (std::abs(primitive.transform.v[i] - Matrix4::Identity().v[i]) > 1e-6f)
                    return {ProductError::InvalidData, "module statistics requires a baked identity node transform"};
        AssetProductInspection inspection;
        if (const auto status = AssetManager::Get()->InspectProduct(request.assetInfo->uuid, request.bundle, inspection); !status)
            return status;
        if (inspection.type != "AuroraMesh")
            return {ProductError::InvalidData, "statistics product type mismatch"};
        MeshAssetData      mesh;
        BinaryInputArchive archive(*inspection.payload);
        mesh.Load(archive);
        if (!archive.IsValid() || !mesh.IsLoadValid() || mesh.HasSkinInputs() || mesh.indexCount % 3)
            return {ProductError::InvalidData, "invalid rigid triangle mesh product"};
        const auto           workspace   = AssetManager::Get()->GetWorkSpaceFS();
        const auto           productPath = FilePath("products") / request.bundle / ProductFilePath(request.assetInfo->uuid);
        const auto           file        = workspace ? workspace->OpenFile(productPath) : FilePtr{};
        std::vector<uint8_t> productBytes;
        std::string          sourceHash, productHash;
        if (!file || !file->ReadBin(productBytes) || !Hash(sourceBytes, sourceHash) || !Hash(productBytes, productHash))
            return {ProductError::IOError, "statistics product fingerprint failed"};
        std::string bundle;
        const auto *config = presets->Resolve(request.target, bundle);
        if (!config || !presets->loadError.empty())
            return {ProductError::InvalidData, "statistics preset unavailable"};
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        writer.StartObject();
        writer.Key("schema");
        writer.Uint(1);
        writer.Key("producer");
        writer.String("Aurora.MeshStatistics.v1");
        writer.Key("source");
        writer.String(request.assetInfo->path.GetStr().c_str());
        writer.Key("mount");
        writer.String(request.assetInfo->mount.c_str());
        writer.Key("sourceUuid");
        writer.String(request.assetInfo->uuid.ToString().c_str());
        writer.Key("sourceSha256");
        writer.String(sourceHash.c_str());
        writer.Key("sourceBytes");
        writer.Uint64(sourceBytes.size());
        writer.Key("inputFingerprint");
        writer.String(request.inputFingerprint.c_str());
        writer.Key("target");
        writer.String(request.target.c_str());
        writer.Key("bundle");
        writer.String(request.bundle.c_str());
        writer.Key("product");
        writer.String(productPath.GetStr().c_str());
        writer.Key("productSha256");
        writer.String(productHash.c_str());
        writer.Key("productBytes");
        writer.Uint64(productBytes.size());
        writer.Key("productVersion");
        writer.Uint(mesh.version);
        writer.Key("vertices");
        writer.Uint(mesh.vertexCount);
        writer.Key("indices");
        writer.Uint(mesh.indexCount);
        writer.Key("triangles");
        writer.Uint(mesh.indexCount / 3);
        writer.Key("subMeshes");
        writer.Uint(static_cast<uint32_t>(mesh.subMeshes.size()));
        writer.Key("bounds");
        writer.StartArray();
        for (const auto &point : {mesh.bounds.Min(), mesh.bounds.Max()}) {
            writer.StartArray();
            writer.Double(point.x);
            writer.Double(point.y);
            writer.Double(point.z);
            writer.EndArray();
        }
        writer.EndArray();
        writer.Key("effectiveConfig");
        writer.StartObject();
        writer.Key("defaultMaterial");
        writer.String(config->defaultMaterial.ToString().c_str());
        writer.Key("tangents");
        writer.Bool(config->tangents);
        writer.Key("optimize");
        writer.Bool(config->optimize);
        writer.Key("skinning");
        writer.Bool(config->skinning);
        writer.Key("materialBindings");
        const auto bindings = request.settings.find("materialBindings");
        writer.String(bindings == request.settings.end() ? "" : bindings->second.c_str());
        writer.EndObject();
        writer.EndObject();
        output.assign(buffer.GetString(), buffer.GetSize());
        return {};
    }
} // namespace sky::aurora
