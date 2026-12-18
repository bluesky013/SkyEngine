#include <aurora/cook/mesh/AuroraSkinRigBuilder.h>

#include <animation/assets/SkeletonAsset.h>
#include <animation/assets/SkinRigRecipe.h>
#include <animation/authoring/AutoSkinning.h>
#include <animation/core/AnimationMath.h>
#include <aurora/adaptor/assets/MeshAsset.h>
#include <aurora/adaptor/assets/SkinAsset.h>
#include <aurora/cook/mesh/MeshAssembler.h>
#include <aurora/cook/mesh/MeshAssetWriter.h>
#include <aurora/cook/mesh/MeshOptimizer.h>
#include <aurora/cook/mesh/MeshProcess.h>
#include <aurora/cook/mesh/MeshSource.h>
#include <aurora/cook/procedural/ProceduralMeshRecipe.h>
#include <core/logger/Logger.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/BinaryArchive.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace sky::aurora {

    namespace {
        constexpr const char *TAG = "AuroraSkinRigBuilder";

        void CommitSkinnedMeshBulk(Asset<Mesh> &asset)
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

    std::string_view AuroraSkinRigBuilder::QueryType(const std::string &ext) const
    {
        return ext == ".skinrig" ? AssetTraits<Mesh>::ASSET_TYPE : std::string_view{};
    }

    void AuroraSkinRigBuilder::LoadConfig(const FileSystemPtr &cfg)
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
        }
    }

    void AuroraSkinRigBuilder::Request(const AssetBuildRequest &request, AssetBuildResult &result)
    {
        result.retCode = AssetBuildRetCode::FAILED;
        result.error.clear();
        if (!request.assetInfo || !request.file) {
            result.error = ".skinrig cook request lacks assetInfo or file";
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
            return;
        }

        std::string recipeText;
        if (!request.file->ReadString(recipeText) || recipeText.empty()) {
            result.error = "failed to read .skinrig source";
            return;
        }

        animation::SkinRigRecipeData recipe;
        if (const auto s = animation::ParseSkinRigRecipe(recipeText, recipe); !s) {
            result.error = s.message;
            return;
        }

        auto *db = AssetDataBase::Get();
        if (db == nullptr) {
            result.error = "AssetDataBase unavailable";
            return;
        }

        // 1. Load source geometry from `.skymesh` or `.gltf/.glb/.fbx/.obj`.
        const auto meshSrc = db->FindAsset(recipe.sourceMesh);
        if (!meshSrc) {
            result.error = "sourceMesh UUID not found in AssetDataBase";
            return;
        }
        const auto meshFile = db->OpenFile(meshSrc->path);
        if (!meshFile) {
            result.error = "failed to open sourceMesh file: " + meshSrc->path.GetStr();
            return;
        }

        cook::CookMeshSource     cookSrc;
        cookSrc.key = "skinrig";
        animation::AutoSkinningInput skinInput;
        std::vector<size_t>          primVertOffsets;
        std::vector<Uuid>            explicitMaterials;

        if (meshSrc->ext == ".skymesh") {
            std::string skymeshJson;
            if (!meshFile->ReadString(skymeshJson) || skymeshJson.empty()) {
                result.error = "failed to read source .skymesh";
                return;
            }
            cook::ProceduralMeshResult proc;
            if (const auto s = cook::EvaluateProceduralMeshRecipe(skymeshJson, proc); !s) {
                result.error = "source .skymesh evaluation failed: " + s.message;
                return;
            }
            for (const auto &mat : proc.materials) {
                cookSrc.materialNames.push_back(mat.name);
                explicitMaterials.push_back(mat.assetUuid.empty() ? Uuid{} : Uuid::CreateFromString(mat.assetUuid));
            }
            for (size_t pi = 0; pi < proc.parts.size(); ++pi) {
                auto &p = proc.parts[pi];
                const uint32_t partId = static_cast<uint32_t>(skinInput.partNames.size());
                skinInput.partNames.push_back(!p.boneTag.empty() ? p.boneTag : (!p.name.empty() ? p.name : ("part_" + std::to_string(pi))));

                const size_t baseV = skinInput.positions.size();
                primVertOffsets.push_back(baseV);

                cook::MeshSourcePrimitive prim;
                prim.positions     = std::move(p.streams.positions);
                prim.normals       = std::move(p.streams.normals);
                prim.tangents      = std::move(p.streams.tangents);
                prim.uvs           = std::move(p.streams.uvs);
                prim.indices       = std::move(p.streams.indices);
                prim.materialIndex = p.materialIndex;
                prim.transform     = p.transform;

                for (const auto &pos : prim.positions) {
                    const Vector4 wp = prim.transform * Vector4(pos.x, pos.y, pos.z, 1.f);
                    skinInput.positions.emplace_back(wp.x, wp.y, wp.z);
                    skinInput.vertexPartIds.push_back(partId);
                }
                for (const uint32_t idx : prim.indices) {
                    skinInput.indices.push_back(static_cast<uint32_t>(baseV + idx));
                }
                cookSrc.primitives.push_back(std::move(prim));
            }
        } else {
            std::vector<uint8_t> bytes;
            if (!meshFile->ReadBin(bytes) || bytes.empty()) {
                result.error = "failed to read binary sourceMesh";
                return;
            }
            std::vector<cook::CookMeshSource> imported;
            if (const auto s = cook::LoadMeshSources(bytes, meshSrc->ext, imported); !s || imported.empty()) {
                result.error = s ? "sourceMesh contained no geometry" : s.message;
                return;
            }
            cookSrc     = {};
            cookSrc.key = "skinrig";
            for (auto &src : imported) {
                const uint32_t matOffset = static_cast<uint32_t>(cookSrc.materialNames.size());
                cookSrc.materialNames.insert(cookSrc.materialNames.end(), src.materialNames.begin(), src.materialNames.end());
                for (auto &prim : src.primitives) {
                    prim.materialIndex += matOffset;
                    cookSrc.primitives.push_back(std::move(prim));
                }
            }
            for (size_t pi = 0; pi < cookSrc.primitives.size(); ++pi) {
                auto          &prim   = cookSrc.primitives[pi];
                const uint32_t partId = static_cast<uint32_t>(skinInput.partNames.size());
                skinInput.partNames.push_back("primitive_" + std::to_string(pi));
                const size_t baseV = skinInput.positions.size();
                primVertOffsets.push_back(baseV);
                for (const auto &pos : prim.positions) {
                    const Vector4 wp = prim.transform * Vector4(pos.x, pos.y, pos.z, 1.f);
                    skinInput.positions.emplace_back(wp.x, wp.y, wp.z);
                    skinInput.vertexPartIds.push_back(partId);
                }
                for (const uint32_t idx : prim.indices) {
                    skinInput.indices.push_back(static_cast<uint32_t>(baseV + idx));
                }
            }
        }

        auto *manager = AssetManager::Get();
        if (manager == nullptr) {
            result.error = "AssetManager is unavailable";
            return;
        }
        const auto &bundle = request.bundle.empty() ? bundleKey : request.bundle;

        // 2. Load SkeletonData (inline or external .skeleton source or cooked AuroraSkeleton).
        SkeletonData skeletonData;
        if (recipe.hasInlineSkeleton) {
            skeletonData = recipe.inlineSkeleton;
        } else {
            bool loadedSkel = false;
            if (const auto skelSrc = db->FindAsset(recipe.skeleton); skelSrc && skelSrc->ext == ".skeleton") {
                if (const auto skelFile = db->OpenFile(skelSrc->path)) {
                    std::string skelText;
                    if (skelFile->ReadString(skelText)) {
                        if (const auto s = animation::ParseSkeletonSource(skelText, skeletonData); !s) {
                            result.error = "failed to parse skeleton source: " + s.message;
                            return;
                        }
                        loadedSkel = true;
                    }
                }
            }
            // Resolve cooked skeleton synchronously without blocking on the load worker pool.
            if (!loadedSkel) {
                if (const auto cached = manager->FindAsset<Skeleton>(recipe.skeleton);
                    cached && cached->IsLoaded() && cached->Data().IsLoadValid()) {
                    skeletonData = cached->Data();
                    loadedSkel   = true;
                }
            }
            if (!loadedSkel) {
                AssetProductInspection insp;
                if (manager->InspectProduct(recipe.skeleton, bundle, insp) &&
                    insp.type == AssetTraits<Skeleton>::ASSET_TYPE && insp.payload) {
                    BinaryInputArchive           skelBin(*insp.payload);
                    animation::SkeletonAssetData skelData;
                    skelData.Load(skelBin);
                    if (skelData.IsLoadValid()) {
                        skeletonData = skelData;
                        loadedSkel   = true;
                    }
                }
            }
            if (!loadedSkel) {
                result.error = "failed to resolve skeleton for .skinrig";
                return;
            }
        }

        AnimationStatus skelStatus;
        const auto      skeleton = Skeleton::BuildSkeleton(skeletonData, &skelStatus);
        if (!skeleton) {
            result.error = skelStatus.message;
            return;
        }

        // 3. Run Core-only AutoSkinning solver.
        animation::AutoSkinningSettings skinSettings;
        if (!animation::ParseSkinSolverMode(recipe.solverMode, skinSettings.mode)) {
            result.error = "unsupported skinrig solverMode: " + recipe.solverMode;
            return;
        }
        skinSettings.defaultRadius       = recipe.defaultRadius;
        skinSettings.falloffPower        = recipe.falloffPower;
        skinSettings.smoothingIterations = recipe.smoothingIterations;
        skinSettings.smoothingStrength   = recipe.smoothingStrength;
        skinSettings.mirrorX             = recipe.mirrorX;
        for (const auto &pb : recipe.partBindings) {
            skinSettings.partBindings.push_back({pb.partName, pb.boneName});
        }
        for (const auto &env : recipe.envelopes) {
            skinSettings.envelopes.push_back({env.boneName, env.radius, env.falloff, env.tipOffset});
        }
        for (const auto &ov : recipe.overrides) {
            animation::SkinWeightOverride o;
            o.kind     = (ov.kind == "vertices") ? animation::SkinOverrideKind::VertexIndices : animation::SkinOverrideKind::SphereZone;
            o.boneName = ov.boneName;
            o.weight   = ov.weight;
            o.center   = ov.center;
            o.radius   = ov.radius;
            o.vertices = ov.vertices;
            skinSettings.overrides.push_back(std::move(o));
        }

        animation::AutoSkinningResult skinOut;
        if (const auto s = animation::ComputeAutoSkinning(skinInput, *skeleton, skinSettings, skinOut); !s) {
            result.error = s.message;
            return;
        }

        // 4. Populate CookMeshSource skin slots, bones, and per-vertex JOINTS/WEIGHTS.
        const size_t numBones                  = skeleton->GetNumBones();
        cookSrc.skin.mode                      = SkinBindingMode::Named;
        cookSrc.skin.input.modelSpaceSignature = skeleton->GetLayoutSignature();
        cookSrc.skin.input.slots.reserve(numBones);
        cookSrc.skin.binds.reserve(numBones);
        cookSrc.bones.reserve(numBones);

        for (size_t b = 0; b < numBones; ++b) {
            const Bone *bone = skeleton->GetBoneByIndex(static_cast<BoneIndex>(b));
            const std::string bName(bone->name.GetStr());
            cookSrc.skin.input.slots.push_back(bName);
            SkinBind bind;
            bind.inverseBind = skinOut.inverseBindMatrices[b];
            bind.targetBone  = bName;
            bind.targetIndex = static_cast<uint16_t>(b);
            cookSrc.skin.binds.push_back(std::move(bind));
            cookSrc.bones.push_back({bName, bone->parent, skeleton->GetRefPos()->transforms[b]});
        }

        for (size_t pi = 0; pi < cookSrc.primitives.size(); ++pi) {
            auto        &prim  = cookSrc.primitives[pi];
            const size_t baseV = primVertOffsets[pi];
            prim.joints.resize(prim.positions.size());
            prim.weights.resize(prim.positions.size());
            for (size_t v = 0; v < prim.positions.size(); ++v) {
                const auto &inf = skinOut.influences[baseV + v];
                prim.joints[v]  = Vector4(static_cast<float>(inf.joints[0]), static_cast<float>(inf.joints[1]),
                                          static_cast<float>(inf.joints[2]), static_cast<float>(inf.joints[3]));
                prim.weights[v] = Vector4(inf.weights[0], inf.weights[1], inf.weights[2], inf.weights[3]);
            }
        }

        // 5. Assemble & optimize cooked skinned mesh.
        cook::CookedMesh cooked;
        if (const auto s = cook::MeshAssembler({&cookSrc, config, &cooked}).DoWork(); !s) {
            result.error = s.message;
            return;
        }
        if (config->optimize && recipe.optimize) {
            if (const auto s = cook::MeshOptimizer({&cooked}).DoWork(); !s) {
                result.error = s.message;
                return;
            }
        }

        uint32_t slotCount = static_cast<uint32_t>(cookSrc.materialNames.size());
        for (const auto &sm : cooked.subMeshes) {
            slotCount = std::max(slotCount, sm.materialIndex + 1);
        }
        std::vector<Uuid> materials;
        if (const auto s = cook::ResolveMeshMaterials(*config, slotCount, explicitMaterials, materials); !s) {
            result.error = s.message;
            return;
        }

        // 6. Register generated AuroraSkin (+ optional inline AuroraSkeleton) and publish atomically.
        std::vector<GeneratedAssetDescriptor> descriptors;
        std::map<std::string, std::string>    defaults;
        descriptors.push_back({"skin:skinrig", "AuroraSkin"});
        defaults["mesh"]                     = "$source";
        defaults["skin"]                     = "skin:skinrig";
        defaults["binding:skinrig:mesh"]     = "$source";
        defaults["binding:skinrig:skin"]     = "skin:skinrig";

        if (recipe.hasInlineSkeleton) {
            descriptors.push_back({"skeleton:skinrig", "AuroraSkeleton"});
            defaults["skeleton"]                 = "skeleton:skinrig";
            defaults["binding:skinrig:skeleton"] = "skeleton:skinrig";
        }

        GeneratedAssetManifest manifest;
        if (const auto s = db->UpdateGeneratedProducts(request.assetInfo->uuid, descriptors, defaults, manifest, request.publication); !s) {
            result.error = s.Describe();
            return;
        }
        std::map<std::string, Uuid> ids{{"$source", request.assetInfo->uuid}};
        for (const auto &rec : manifest.records) {
            if (rec.active) {
                ids[rec.key] = rec.uuid;
            }
        }

        const auto skinIdIt = ids.find("skin:skinrig");
        if (skinIdIt == ids.end()) {
            result.error = "missing generated product id for skin:skinrig";
            return;
        }
        const auto meshProduct = manager->CreateBuildAsset(request.assetInfo->uuid, Name("AuroraMesh"));
        const auto skinProduct = manager->CreateBuildAsset(skinIdIt->second, Name("AuroraSkin"));
        if (!meshProduct || !skinProduct) {
            result.error = "AuroraMesh or AuroraSkin handler unavailable";
            return;
        }
        const auto meshAsset = std::static_pointer_cast<Asset<Mesh>>(meshProduct);
        cook::WriteMeshAsset(cooked, meshAsset->Data());
        if (const auto s = cook::BindMeshMaterials(*meshAsset, materials); !s) {
            result.error = s.message;
            return;
        }
        CommitSkinnedMeshBulk(*meshAsset);

        const auto skinAsset          = std::static_pointer_cast<Asset<Skin>>(skinProduct);
        skinAsset->Data().binding     = cookSrc.skin;
        skinAsset->Data().sourceOwner = request.assetInfo->uuid;

        std::vector<AssetPtr> products{meshProduct, skinProduct};
        if (recipe.hasInlineSkeleton) {
            const auto skelIdIt = ids.find("skeleton:skinrig");
            if (skelIdIt == ids.end()) {
                result.error = "missing generated product id for skeleton:skinrig";
                return;
            }
            const auto skelProduct = manager->CreateBuildAsset(skelIdIt->second, Name("AuroraSkeleton"));
            if (!skelProduct) {
                result.error = "AuroraSkeleton handler unavailable";
                return;
            }
            auto &sd                   = std::static_pointer_cast<Asset<Skeleton>>(skelProduct)->Data();
            static_cast<SkeletonData &>(sd) = skeletonData;
            sd.version                 = animation::SkeletonAssetData::CURRENT_VERSION;
            sd.validation              = AnimationStatus::Ok();
            products.push_back(skelProduct);
        }

        if (const auto s = manager->SaveProducts(products, bundle, request.publication); !s) {
            result.error = s.Describe();
            return;
        }

        std::vector<Uuid> deps = meshAsset->Data().materials;
        deps.push_back(recipe.sourceMesh);
        if (recipe.skeleton) {
            deps.push_back(recipe.skeleton);
        }
        request.assetInfo->dependencies = std::move(deps);
        LOG_I(TAG, "Cooked .skinrig (%u verts, %u bones, fallback=%u)", skinOut.diagnostics.vertexCount, skinOut.diagnostics.boneCount,
              skinOut.diagnostics.fallbackVertices);
        result.retCode = AssetBuildRetCode::SUCCESS;
    }

} // namespace sky::aurora
