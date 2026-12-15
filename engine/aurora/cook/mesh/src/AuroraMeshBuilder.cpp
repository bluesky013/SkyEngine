//
// Aurora mesh builder (see AuroraMeshBuilder.h).
//

#include <aurora/cook/mesh/AuroraMeshBuilder.h>

#include <aurora/adaptor/assets/MeshAsset.h>
#include <aurora/adaptor/assets/SkeletonAsset.h>
#include <aurora/adaptor/assets/SkinAsset.h>
#include <aurora/cook/mesh/MeshAssembler.h>
#include <aurora/cook/mesh/MeshAssetWriter.h>
#include <aurora/cook/mesh/MeshOptimizer.h>
#include <aurora/cook/mesh/MeshSource.h>
#include <framework/asset/AssetDataBase.h>

#include <framework/asset/AssetManager.h>

#include <algorithm>
#include <core/logger/Logger.h>
#include <unordered_set>

static const char *TAG = "AuroraMeshBuilder";

namespace sky::aurora {

    std::string_view AuroraMeshBuilder::QueryType(const std::string &) const
    {
        return AssetTraits<Mesh>::ASSET_TYPE;
    }

    namespace {

        // Move the build-scratch vertex/index streams into the product bulk
        // (the header keeps only the section table). Order must match the offsets
        // written by WriteMeshAsset.
        void CommitMeshBulk(Asset<Mesh> &asset)
        {
            auto &data = asset.Data();
            if (!data.vertexData.empty()) {
                asset.AddBulk(data.vertexData.data(), data.vertexData.size());
            }
            if (!data.indexData.empty()) {
                asset.AddBulk(data.indexData.data(), data.indexData.size());
            }
            data.vertexData.clear();
            data.indexData.clear();
        }

    } // namespace

    void AuroraMeshBuilder::LoadConfig(const FileSystemPtr &cfg)
    {
        *presets = {};
        if (cfg == nullptr) {
            return;
        }
        auto file = cfg->OpenFile(FilePath("mesh_build_presets.json"));
        if (!file) {
            LOG_W(TAG, "mesh_build_presets.json not found; using fallback config");
            return;
        }

        std::string text;
        if (!file->ReadString(text)) {
            presets->loadError = "Mesh build presets could not be read";
            return;
        }
        if (const auto status = presets->LoadJson(text); !status) {
            presets->loadError = status.message;
            LOG_E(TAG, "%s", presets->loadError.c_str());
            return;
        }
        LOG_I(TAG, "loaded %u mesh build bundles (default '%s')", static_cast<uint32_t>(presets->bundles.size()), presets->defaultBundle.c_str());
    }

    void AuroraMeshBuilder::Request(const AssetBuildRequest &request, AssetBuildResult &result)
    {
        result.retCode = AssetBuildRetCode::FAILED;
        result.error.clear();
        if (!request.assetInfo || !request.file) {
            result.error = "mesh cook request lacks source data";
            return;
        }

        if (!presets->loadError.empty()) {
            result.error = presets->loadError;
            return;
        }
        std::string                  bundleKey;
        const std::string           &resolveKey = request.bundle.empty() ? request.target : request.bundle;
        const cook::MeshBuildConfig *config     = presets->Resolve(resolveKey, bundleKey);
        if (config == nullptr) {
            result.error = "no mesh build configuration for bundle '" + resolveKey + "'";
            LOG_E(TAG, "%s", result.error.c_str());
            return;
        }

        std::vector<uint8_t> bytes;
        if (!request.file->ReadBin(bytes) || bytes.empty()) {
            result.error = "mesh source read failed: " + request.assetInfo->path.GetStr();
            LOG_E(TAG, "%s", result.error.c_str());
            return;
        }

        std::vector<cook::CookMeshSource> sources;
        if (const auto status = cook::LoadMeshSources(bytes, request.assetInfo->ext, sources); !status) {
            result.error = status.message;
            return;
        }
        std::vector<cook::CookedMesh> cooked(sources.size());
        for (size_t i = 0; i < sources.size(); ++i) {
            if (!config->skinning) {
                sources[i].skin = {};
                sources[i].bones.clear();
                for (auto &primitive : sources[i].primitives) {
                    primitive.joints.clear();
                    primitive.weights.clear();
                }
            }
            if (const auto status = cook::MeshAssembler({&sources[i], config, &cooked[i]}).DoWork(); !status) {
                result.error = status.message;
                return;
            }
            if (config->optimize) {
                if (const auto status = cook::MeshOptimizer({&cooked[i]}).DoWork(); !status) {
                    result.error = status.message;
                    return;
                }
            }
        }
        uint32_t slotCount = 0;
        for (const auto &mesh : cooked) {
            for (const auto &part : mesh.subMeshes) {
                if (part.materialIndex >= 8192) {
                    result.error = "Mesh material slot exceeds the product limit";
                    return;
                }
                slotCount = std::max(slotCount, part.materialIndex + 1);
            }
        }
        std::vector<Uuid> materials;
        if (const auto status = cook::ResolveMeshMaterials(*config, slotCount, {}, materials); !status) {
            result.error = status.message;
            return;
        }
        std::vector<GeneratedAssetDescriptor> descriptors;
        std::map<std::string, std::string>    defaults;
        std::vector<std::string>              meshKeys(sources.size());
        const auto                            sameGeometry = [](const cook::CookedMesh &a, const cook::CookedMesh &b) {
            if (a.vertexStride != b.vertexStride || a.indexType != b.indexType || a.vertexData != b.vertexData || a.indexData != b.indexData ||
                a.skinInput != b.skinInput || a.attributes.size() != b.attributes.size() || a.subMeshes.size() != b.subMeshes.size()) {
                return false;
            }
            for (size_t i = 0; i < a.attributes.size(); ++i) {
                const auto &x = a.attributes[i];
                const auto &y = b.attributes[i];
                if (x.semantic != y.semantic || x.semanticIndex != y.semanticIndex || x.format != y.format || x.offset != y.offset) {
                    return false;
                }
            }
            for (size_t i = 0; i < a.subMeshes.size(); ++i) {
                const auto &x = a.subMeshes[i];
                const auto &y = b.subMeshes[i];
                if (x.indexOffset != y.indexOffset || x.indexCount != y.indexCount || x.materialIndex != y.materialIndex) {
                    return false;
                }
            }
            return true;
        };
        for (size_t i = 0; i < sources.size(); ++i) {
            meshKeys[i] = i == 0 ? "$source" : "mesh:" + sources[i].key;
            for (size_t previous = 0; previous < i; ++previous) {
                if (sources[i].materialNames == sources[previous].materialNames && sameGeometry(cooked[i], cooked[previous])) {
                    meshKeys[i] = meshKeys[previous];
                    break;
                }
            }
            if (i && meshKeys[i] == "mesh:" + sources[i].key) {
                descriptors.push_back({meshKeys[i], "AuroraMesh"});
            }
            defaults["binding:" + sources[i].key + ":mesh"] = meshKeys[i];
            if (sources[i].Skinned()) {
                const auto skinKey = "skin:" + sources[i].key;
                const auto rigKey  = "skeleton:" + sources[i].key;
                descriptors.push_back({skinKey, "AuroraSkin"});
                descriptors.push_back({rigKey, "AuroraSkeleton"});
                defaults["binding:" + sources[i].key + ":skin"]     = skinKey;
                defaults["binding:" + sources[i].key + ":skeleton"] = rigKey;
                if (i == 0) {
                    defaults["skin"]     = skinKey;
                    defaults["skeleton"] = rigKey;
                }
            }
        }
        defaults["mesh"]              = "$source";
        const auto             bundle = request.bundle.empty() ? bundleKey : request.bundle;
        GeneratedAssetManifest manifest;
        if (const auto status =
                AssetDataBase::Get()->UpdateGeneratedProducts(request.assetInfo->uuid, descriptors, defaults, manifest, request.publication);
            !status) {
            result.error = status.Describe();
            return;
        }
        std::map<std::string, Uuid> ids{{"$source", request.assetInfo->uuid}};
        for (const auto &record : manifest.records) {
            if (record.active) {
                ids.emplace(record.key, record.uuid);
            }
        }
        auto                    *manager = AssetManager::Get();
        std::vector<AssetPtr>    products;
        std::vector<Uuid>        dependencies;
        std::unordered_set<Uuid> meshes;
        for (size_t i = 0; i < sources.size(); ++i) {
            const auto meshId = ids.at(meshKeys[i]);
            if (meshes.insert(meshId).second) {
                const auto product = manager->CreateBuildAsset(meshId, Name("AuroraMesh"));
                if (!product) {
                    result.error = "AuroraMesh handler unavailable";
                    return;
                }
                const auto asset = std::static_pointer_cast<Asset<Mesh>>(product);
                cook::WriteMeshAsset(cooked[i], asset->Data());
                if (const auto status = cook::BindMeshMaterials(*asset, materials); !status) {
                    result.error = status.message;
                    return;
                }
                for (const auto &material : asset->Data().materials)
                    if (std::find(dependencies.begin(), dependencies.end(), material) == dependencies.end())
                        dependencies.push_back(material);
                CommitMeshBulk(*asset);
                products.push_back(product);
            }
            if (!sources[i].Skinned()) {
                continue;
            }
            const auto skinProduct = manager->CreateBuildAsset(ids.at("skin:" + sources[i].key), Name("AuroraSkin"));
            const auto rigProduct  = manager->CreateBuildAsset(ids.at("skeleton:" + sources[i].key), Name("AuroraSkeleton"));
            if (!skinProduct || !rigProduct) {
                result.error = "Skin or Skeleton handler unavailable";
                return;
            }
            const auto skinAsset          = std::static_pointer_cast<Asset<Skin>>(skinProduct);
            skinAsset->Data().binding     = sources[i].skin;
            skinAsset->Data().sourceOwner = request.assetInfo->uuid;
            cook::WriteSkeletonAsset(sources[i], std::static_pointer_cast<Asset<sky::Skeleton>>(rigProduct)->Data());
            products.push_back(skinProduct);
            products.push_back(rigProduct);
        }
        if (const auto status = manager->SaveProducts(products, bundle, request.publication); !status) {
            result.error = status.Describe();
            return;
        }
        request.assetInfo->dependencies = std::move(dependencies);
        result.retCode                  = AssetBuildRetCode::SUCCESS;
    }
} // namespace sky::aurora
