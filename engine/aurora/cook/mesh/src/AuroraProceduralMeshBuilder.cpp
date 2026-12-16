//
// Aurora procedural mesh builder (see AuroraProceduralMeshBuilder.h).
//

#include <aurora/cook/mesh/AuroraProceduralMeshBuilder.h>

#include <aurora/adaptor/assets/MeshAsset.h>
#include <aurora/cook/mesh/MeshAssembler.h>
#include <aurora/cook/mesh/MeshAssetWriter.h>
#include <aurora/cook/mesh/MeshOptimizer.h>
#include <aurora/cook/mesh/MeshProcess.h>
#include <aurora/cook/procedural/ProceduralMeshRecipe.h>
#include <core/logger/Logger.h>
#include <framework/asset/AssetManager.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

static const char *TAG = "AuroraProceduralMeshBuilder";

namespace sky::aurora {

    namespace {

        bool TryParseStrictUuid(std::string_view text, Uuid &outUuid)
        {
            if (text.size() != 36 || text[8] != '-' || text[13] != '-' || text[18] != '-' || text[23] != '-') {
                return false;
            }
            const Uuid parsed = Uuid::CreateFromString(text);
            if (!parsed) {
                return false;
            }
            outUuid = parsed;
            return true;
        }

        // Move scratch vertex/index streams into product bulk matching WriteMeshAsset offsets.
        void CommitProceduralMeshBulk(Asset<Mesh> &asset)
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

    std::string_view AuroraProceduralMeshBuilder::QueryType(const std::string &) const
    {
        return AssetTraits<Mesh>::ASSET_TYPE;
    }

    void AuroraProceduralMeshBuilder::LoadConfig(const FileSystemPtr &cfg)
    {
        *presets = {};
        if (cfg == nullptr) {
            return;
        }
        auto file = cfg->OpenFile(FilePath("mesh_build_presets.json"));
        if (!file) {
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
        }
    }

    void AuroraProceduralMeshBuilder::Request(const AssetBuildRequest &request, AssetBuildResult &result)
    {
        result.retCode = AssetBuildRetCode::FAILED;
        result.error.clear();
        if (!request.assetInfo || !request.file) {
            result.error = "procedural mesh cook request lacks source data";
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

        std::string recipeText;
        if (!request.file->ReadString(recipeText) || recipeText.empty()) {
            result.error = "procedural mesh source read failed: " + request.assetInfo->path.GetStr();
            LOG_E(TAG, "%s", result.error.c_str());
            return;
        }

        cook::ProceduralMeshResult evaluated;
        if (const auto status = cook::EvaluateProceduralMeshRecipe(recipeText, evaluated); !status) {
            result.error = status.message;
            LOG_E(TAG, "recipe evaluation failed for '%s': %s", request.assetInfo->path.GetStr().c_str(), result.error.c_str());
            return;
        }

        cook::CookMeshSource source;
        source.key = "procedural";
        source.materialNames.reserve(evaluated.materials.size());
        for (const auto &slot : evaluated.materials) {
            source.materialNames.push_back(slot.name);
        }
        source.primitives.reserve(evaluated.parts.size());
        for (auto &part : evaluated.parts) {
            cook::MeshSourcePrimitive prim;
            prim.positions     = std::move(part.streams.positions);
            prim.normals       = std::move(part.streams.normals);
            prim.tangents      = std::move(part.streams.tangents);
            prim.uvs           = std::move(part.streams.uvs);
            prim.indices       = std::move(part.streams.indices);
            prim.materialIndex = part.materialIndex;
            prim.transform     = part.transform;
            source.primitives.push_back(std::move(prim));
        }

        cook::CookedMesh cooked;
        if (const auto status = cook::MeshAssembler({&source, config, &cooked}).DoWork(); !status) {
            result.error = status.message;
            return;
        }
        if (config->optimize && evaluated.optimize) {
            if (const auto status = cook::MeshOptimizer({&cooked}).DoWork(); !status) {
                result.error = status.message;
                return;
            }
        }

        uint32_t slotCount = static_cast<uint32_t>(evaluated.materials.size());
        for (const auto &part : cooked.subMeshes) {
            if (part.materialIndex >= 8192) {
                result.error = "Mesh material slot exceeds the product limit";
                return;
            }
            slotCount = std::max(slotCount, part.materialIndex + 1);
        }
        if (slotCount > 8192) {
            result.error = "Mesh material slot exceeds the product limit";
            return;
        }

        std::vector<Uuid> explicitMaterials(slotCount);
        bool              allExplicit = (slotCount > 0);
        for (uint32_t i = 0; i < slotCount; ++i) {
            if (i < evaluated.materials.size() && !evaluated.materials[i].assetUuid.empty()) {
                Uuid parsed;
                if (!TryParseStrictUuid(evaluated.materials[i].assetUuid, parsed)) {
                    result.error = "Procedural mesh material slot '" + evaluated.materials[i].name + "' has invalid assetUuid";
                    return;
                }
                explicitMaterials[i] = parsed;
            } else {
                allExplicit = false;
            }
        }

        std::vector<Uuid> materials;
        if (allExplicit) {
            if (const auto status = cook::ResolveMeshMaterials(*config, slotCount, explicitMaterials, materials); !status) {
                result.error = status.message;
                return;
            }
        } else {
            if (const auto status = cook::ResolveMeshMaterials(*config, slotCount, {}, materials); !status) {
                result.error = status.message;
                return;
            }
            for (uint32_t i = 0; i < slotCount; ++i) {
                if (explicitMaterials[i]) {
                    materials[i] = explicitMaterials[i];
                }
            }
        }

        auto      *manager = AssetManager::Get();
        const auto product = manager->CreateBuildAsset(request.assetInfo->uuid, Name(AssetTraits<Mesh>::ASSET_TYPE.data()));
        if (!product) {
            result.error = "AuroraMesh handler unavailable";
            return;
        }
        const auto asset = std::static_pointer_cast<Asset<Mesh>>(product);
        cook::WriteMeshAsset(cooked, asset->Data());
        if (const auto status = cook::BindMeshMaterials(*asset, materials); !status) {
            result.error = status.message;
            return;
        }

        std::vector<Uuid> dependencies;
        for (const auto &material : asset->Data().materials) {
            if (std::find(dependencies.begin(), dependencies.end(), material) == dependencies.end()) {
                dependencies.push_back(material);
            }
        }
        CommitProceduralMeshBulk(*asset);

        const auto            bundle = request.bundle.empty() ? bundleKey : request.bundle;
        std::vector<AssetPtr> products{product};
        if (const auto status = manager->SaveProducts(products, bundle, request.publication); !status) {
            result.error = status.Describe();
            return;
        }

        request.assetInfo->dependencies = std::move(dependencies);
        result.retCode                  = AssetBuildRetCode::SUCCESS;
    }

} // namespace sky::aurora
