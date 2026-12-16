#include <usd/UsdSchemaExporter.h>

#include <animation/assets/SkeletonAsset.h>
#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/assets/MaterialInstanceAsset.h>
#include <aurora/adaptor/assets/MeshAsset.h>
#include <aurora/rhi/Core.h>
#include <aurora/rhi/VertexSemantic.h>
#include <content/scene/SceneReflection.h>
#include <core/math/Transform.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <usd/UsdSceneStage.h>
#include <usd/UsdTypes.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>

namespace sky::usd {
    namespace fs = std::filesystem;

    namespace {
        constexpr float RAD_TO_DEG = 57.29577951308232F;

        std::string ToLowerAscii(std::string_view input)
        {
            std::string out(input);
            for (char &c : out) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return out;
        }

        std::string ShortId(const Uuid &id)
        {
            const std::string s = id.ToString();
            return s.size() >= 8 ? s.substr(0, 8) : s;
        }

        std::string AssetStemName(const Uuid &id, const char *fallbackPrefix)
        {
            if (auto *db = AssetDataBase::Get()) {
                if (const auto src = db->FindAsset(id); src && !src->path.GetStr().empty()) {
                    const std::string stem = fs::path(src->path.GetStr()).stem().string();
                    if (!stem.empty()) {
                        return UsdSceneStage::SanitizePrimName(stem) + "_" + ShortId(id);
                    }
                }
            }
            return std::string(fallbackPrefix) + "_" + ShortId(id);
        }

        std::string RelativeGenericPath(const std::string &fromDir, const fs::path &targetPath)
        {
            std::error_code ec;
            const fs::path  rel = fs::relative(targetPath, fromDir.empty() ? fs::current_path() : fs::path(fromDir), ec);
            if (!ec && !rel.empty()) {
                return rel.generic_string();
            }
            return targetPath.generic_string();
        }

        bool ReadNumberField(const scene::SceneValueObject &fields, const char *key, float &out)
        {
            const auto it = fields.find(key);
            if (it == fields.end()) {
                return false;
            }
            if (const auto *d = std::get_if<double>(&it->second.data)) {
                out = static_cast<float>(*d);
                return std::isfinite(out);
            }
            if (const auto *i = std::get_if<int64_t>(&it->second.data)) {
                out = static_cast<float>(*i);
                return true;
            }
            if (const auto *u = std::get_if<uint64_t>(&it->second.data)) {
                out = static_cast<float>(*u);
                return true;
            }
            return false;
        }

        bool ReadVec3Field(const scene::SceneValueObject &fields, const char *key, Vector3 &out)
        {
            const auto it = fields.find(key);
            if (it == fields.end()) {
                return false;
            }
            const auto *arr = std::get_if<scene::SceneValueArray>(&it->second.data);
            if (!arr || arr->size() != 3) {
                return false;
            }
            float vals[3] = {};
            for (size_t i = 0; i < 3; ++i) {
                if (const auto *d = std::get_if<double>(&(*arr)[i].data)) {
                    vals[i] = static_cast<float>(*d);
                } else if (const auto *n = std::get_if<int64_t>(&(*arr)[i].data)) {
                    vals[i] = static_cast<float>(*n);
                } else if (const auto *u = std::get_if<uint64_t>(&(*arr)[i].data)) {
                    vals[i] = static_cast<float>(*u);
                } else {
                    return false;
                }
                if (!std::isfinite(vals[i])) {
                    return false;
                }
            }
            out = {vals[0], vals[1], vals[2]};
            return true;
        }

        Uuid ReadAssetUuidField(const scene::SceneValueObject &fields, const char *key)
        {
            const auto it = fields.find(key);
            if (it == fields.end()) {
                return {};
            }
            if (const auto *ref = std::get_if<scene::SceneAssetRef>(&it->second.data)) {
                return scene::ResolveProjectAssetUuid(ref->path);
            }
            if (const auto *str = std::get_if<std::string>(&it->second.data)) {
                return scene::ResolveProjectAssetUuid(*str);
            }
            return {};
        }

        // Claims primPath's USD typeName if unused, otherwise defines a clean typed child prim to avoid schema contention.
        bool ClaimOrCreateSchemaPrim(UsdSchemaExportContext &ctx,
                                     const char             *usdTypeName,
                                     const char             *childName,
                                     std::string            &outTargetPath,
                                     std::string            &error)
        {
            if (!ctx.primTypeClaimed) {
                if (const auto s = ctx.usdStage.DefinePrimAtPath(ctx.primPath, usdTypeName, ctx.isSparseOverride); !s) {
                    error = s.message;
                    return false;
                }
                ctx.primTypeClaimed = true;
                outTargetPath       = ctx.primPath;
                return true;
            }
            outTargetPath = ctx.primPath + "/" + childName;
            if (const auto s = ctx.usdStage.DefinePrimAtPath(outTargetPath, usdTypeName, false); !s) {
                error = s.message;
                return false;
            }
            return true;
        }

        std::string ExportTextureToOutput(const Uuid &texUuid, const std::string &referringDir, UsdAssetExportCache &cache)
        {
            if (!texUuid || !cache.copyTextures) {
                return {};
            }
            if (const auto it = cache.exportedTextureRelPaths.find(texUuid); it != cache.exportedTextureRelPaths.end()) {
                return RelativeGenericPath(referringDir, fs::path(cache.outputDir) / it->second);
            }
            auto *db = AssetDataBase::Get();
            if (!db) {
                return {};
            }
            std::string srcAbsPath;
            if (!db->GetAbsoluteSourcePath(texUuid, srcAbsPath) || srcAbsPath.empty()) {
                cache.warnings.push_back("Texture source file not found for UUID " + texUuid.ToString());
                return {};
            }
            std::error_code ec;
            if (!fs::is_regular_file(srcAbsPath, ec) || ec) {
                cache.warnings.push_back("Texture file missing on disk: " + srcAbsPath);
                return {};
            }
            const fs::path    srcPath(srcAbsPath);
            const std::string ext     = srcPath.extension().string();
            const std::string relFromOut = "assets/textures/" + AssetStemName(texUuid, "Tex") + ext;
            const fs::path    dstAbs  = fs::path(cache.outputDir) / relFromOut;
            fs::create_directories(dstAbs.parent_path(), ec);
            if (ec) {
                cache.warnings.push_back("Failed to create texture export directory: " + ec.message());
                return {};
            }
            fs::copy_file(srcPath, dstAbs, fs::copy_options::overwrite_existing, ec);
            if (ec) {
                cache.warnings.push_back("Failed to copy texture '" + srcAbsPath + "': " + ec.message());
                return {};
            }
            cache.exportedTextureRelPaths.emplace(texUuid, relFromOut);
            cache.writtenFiles.push_back(dstAbs.string());
            return RelativeGenericPath(referringDir, dstAbs);
        }

        void ApplyMaterialScalarOrColor(const std::string                   &rawName,
                                        const aurora::MaterialPropertyValue &val,
                                        UsdPreviewMaterialData              &out)
        {
            const std::string name = ToLowerAscii(rawName);
            if (const auto *v4 = std::get_if<Vector4>(&val)) {
                if (name == "tint" || name.find("basecolor") != std::string::npos || name.find("albedo") != std::string::npos ||
                    name.find("diffuse") != std::string::npos) {
                    out.diffuseColor = {v4->x, v4->y, v4->z};
                    out.opacity      = std::clamp(v4->w, 0.0F, 1.0F);
                } else if (name == "surface") {
                    out.roughness = std::clamp(v4->x, 0.0F, 1.0F);
                    out.metallic  = std::clamp(v4->y, 0.0F, 1.0F);
                } else if (name.find("emissive") != std::string::npos) {
                    out.emissiveColor = {v4->x, v4->y, v4->z};
                }
            } else if (const auto *v3 = std::get_if<Vector3>(&val)) {
                if (name == "tint" || name.find("basecolor") != std::string::npos || name.find("albedo") != std::string::npos ||
                    name.find("diffuse") != std::string::npos) {
                    out.diffuseColor = *v3;
                } else if (name.find("emissive") != std::string::npos) {
                    out.emissiveColor = *v3;
                }
            } else if (const auto *f = std::get_if<float>(&val)) {
                if (name.find("roughness") != std::string::npos) {
                    out.roughness = std::clamp(*f, 0.0F, 1.0F);
                } else if (name.find("metallic") != std::string::npos || name.find("metalness") != std::string::npos) {
                    out.metallic = std::clamp(*f, 0.0F, 1.0F);
                } else if (name.find("opacity") != std::string::npos || name.find("alpha") != std::string::npos) {
                    out.opacity = std::clamp(*f, 0.0F, 1.0F);
                }
            }
        }

        void ApplyMaterialTextureSlot(const std::string   &rawName,
                                      const Uuid          &texUuid,
                                      const std::string   &materialFileDir,
                                      UsdAssetExportCache &cache,
                                      UsdPreviewMaterialData &out)
        {
            if (!texUuid) {
                return;
            }
            const std::string name = ToLowerAscii(rawName);
            const std::string rel  = ExportTextureToOutput(texUuid, materialFileDir, cache);
            if (rel.empty()) {
                return;
            }
            if (name.find("albedo") != std::string::npos || name.find("basecolor") != std::string::npos ||
                name.find("diffuse") != std::string::npos || name.find("color") != std::string::npos) {
                out.diffuseTexturePath = rel;
            } else if (name.find("normal") != std::string::npos) {
                out.normalTexturePath = rel;
            } else if (name.find("roughness") != std::string::npos) {
                out.roughnessTexturePath = rel;
            } else if (name.find("metallic") != std::string::npos || name.find("metal") != std::string::npos) {
                out.metallicTexturePath = rel;
            } else if (name.find("emissive") != std::string::npos) {
                out.emissiveTexturePath = rel;
            }
        }

        bool ExtractPreviewMaterialData(const Uuid              &matUuid,
                                        const std::string       &materialFileDir,
                                        UsdAssetExportCache     &cache,
                                        UsdPreviewMaterialData  &out)
        {
            out = {};
            auto *mgr = AssetManager::Get();
            if (!mgr || !matUuid) {
                return false;
            }

            // Try MaterialInstance first (most common on meshes), then base Material.
            if (const auto miAsset = mgr->LoadAsset<aurora::MaterialInstance>(matUuid)) {
                miAsset->BlockUntilLoaded();
                if (miAsset->IsLoaded()) {
                    const auto &miData = miAsset->Data();
                    if (miData.material) {
                        if (const auto parentAsset = mgr->LoadAsset<aurora::Material>(miData.material)) {
                            parentAsset->BlockUntilLoaded();
                            if (parentAsset->IsLoaded()) {
                                for (const auto &prop : parentAsset->Data().properties) {
                                    ApplyMaterialScalarOrColor(prop.name, prop.value, out);
                                    if (const auto *texId = std::get_if<Uuid>(&prop.value)) {
                                        ApplyMaterialTextureSlot(prop.name, *texId, materialFileDir, cache, out);
                                    }
                                }
                            }
                        }
                    }
                    for (const auto &ov : miData.valueOverrides) {
                        ApplyMaterialScalarOrColor(ov.name, ov.value, out);
                    }
                    for (const auto &texOv : miData.textureOverrides) {
                        ApplyMaterialTextureSlot(texOv.name, texOv.texture, materialFileDir, cache, out);
                    }
                    return true;
                }
            }

            if (const auto matAsset = mgr->LoadAsset<aurora::Material>(matUuid)) {
                matAsset->BlockUntilLoaded();
                if (matAsset->IsLoaded()) {
                    for (const auto &prop : matAsset->Data().properties) {
                        ApplyMaterialScalarOrColor(prop.name, prop.value, out);
                        if (const auto *texId = std::get_if<Uuid>(&prop.value)) {
                            ApplyMaterialTextureSlot(prop.name, *texId, materialFileDir, cache, out);
                        }
                    }
                    return true;
                }
            }
            return false;
        }

        // Ensures a UsdShadeMaterial is exported and returns its bindable prim path inside targetStage.
        std::string EnsureMaterialBoundPrim(UsdSceneStage       &targetStage,
                                            const std::string   &targetStageDir,
                                            const Uuid          &matUuid,
                                            const std::string   &materialScopePath,
                                            UsdAssetExportCache &cache)
        {
            if (!matUuid || !cache.exportMaterials) {
                return {};
            }
            const std::string matName    = AssetStemName(matUuid, "Mat");
            const std::string localPath  = materialScopePath + "/" + matName;

            if (cache.inlineAssets) {
                if (const auto it = cache.exportedMaterialRefs.find(matUuid); it != cache.exportedMaterialRefs.end()) {
                    return it->second;
                }
                UsdPreviewMaterialData preview;
                if (!ExtractPreviewMaterialData(matUuid, targetStageDir, cache, preview)) {
                    cache.warnings.push_back("Could not load material asset " + matUuid.ToString() + "; exporting default PreviewSurface");
                }
                (void)targetStage.EnsureScope(materialScopePath);
                if (!targetStage.WritePreviewMaterial(localPath, preview)) {
                    return {};
                }
                cache.exportedMaterialRefs.emplace(matUuid, localPath);
                return localPath;
            }

            // Layered mode: export reusable material .usda once under assets/materials/ and reference it into local scope.
            std::string relFromOut;
            if (const auto it = cache.exportedMaterialRefs.find(matUuid); it != cache.exportedMaterialRefs.end()) {
                relFromOut = it->second;
            } else {
                relFromOut               = "assets/materials/" + matName + ".usda";
                const fs::path matAbs    = fs::path(cache.outputDir) / relFromOut;
                const std::string matDir = matAbs.parent_path().string();

                UsdPreviewMaterialData preview;
                if (!ExtractPreviewMaterialData(matUuid, matDir, cache, preview)) {
                    cache.warnings.push_back("Could not load material asset " + matUuid.ToString() + "; exporting default PreviewSurface");
                }
                std::unique_ptr<UsdSceneStage> matStage;
                if (UsdSceneStage::Create(matAbs.string(), matStage, false)) {
                    if (matStage->WritePreviewMaterial("/Material", preview)) {
                        (void)matStage->SetDefaultPrim("/Material");
                        if (matStage->Save()) {
                            cache.exportedMaterialRefs.emplace(matUuid, relFromOut);
                            cache.writtenFiles.push_back(matAbs.string());
                        }
                    }
                }
            }
            if (relFromOut.empty()) {
                return {};
            }
            (void)targetStage.EnsureScope(materialScopePath);
            if (!targetStage.DefinePrimAtPath(localPath, "Material", false)) {
                return {};
            }
            const std::string relToLayer = RelativeGenericPath(targetStageDir, fs::path(cache.outputDir) / relFromOut);
            (void)targetStage.AddReference(localPath, relToLayer, "/Material");
            return localPath;
        }

        bool UnpackAuroraMesh(const Uuid               &meshUuid,
                              const Uuid               &overrideMatUuid,
                              UsdSceneStage            &matTargetStage,
                              const std::string        &matTargetDir,
                              const std::string        &materialScopePath,
                              UsdAssetExportCache      &cache,
                              UsdMeshGeometryData      &outMesh)
        {
            outMesh = {};
            auto *mgr = AssetManager::Get();
            if (!mgr || !meshUuid) {
                return false;
            }
            const auto meshAsset = mgr->LoadAsset<aurora::Mesh>(meshUuid);
            if (!meshAsset) {
                return false;
            }
            meshAsset->BlockUntilLoaded();
            if (!meshAsset->IsLoaded()) {
                return false;
            }
            const auto &data = meshAsset->Data();
            if (data.vertexCount == 0 || data.vertexStride == 0 || data.indexCount < 3 || data.indexCount % 3 != 0) {
                return false;
            }

            const std::vector<uint8_t> vtxBytes =
                !data.vertexData.empty() ? data.vertexData : meshAsset->ReadBulk(data.vertexOffset, data.vertexSize);
            const std::vector<uint8_t> idxBytes =
                !data.indexData.empty() ? data.indexData : meshAsset->ReadBulk(data.indexOffset, data.indexSize);

            if (vtxBytes.size() < static_cast<size_t>(data.vertexCount) * data.vertexStride) {
                return false;
            }

            const aurora::MeshVertexAttributeData *posAttr     = nullptr;
            const aurora::MeshVertexAttributeData *normAttr    = nullptr;
            const aurora::MeshVertexAttributeData *uvAttr      = nullptr;
            const aurora::MeshVertexAttributeData *colorAttr   = nullptr;
            const aurora::MeshVertexAttributeData *jointsAttr  = nullptr;
            const aurora::MeshVertexAttributeData *weightsAttr = nullptr;

            for (const auto &attr : data.attributes) {
                switch (static_cast<aurora::VertexSemantic>(attr.semantic)) {
                case aurora::VertexSemantic::POSITION:
                    posAttr = &attr;
                    break;
                case aurora::VertexSemantic::NORMAL:
                    normAttr = &attr;
                    break;
                case aurora::VertexSemantic::UV1:
                    if (!uvAttr) {
                        uvAttr = &attr;
                    }
                    break;
                case aurora::VertexSemantic::COLOR:
                    colorAttr = &attr;
                    break;
                case aurora::VertexSemantic::JOINTS:
                    jointsAttr = &attr;
                    break;
                case aurora::VertexSemantic::WEIGHTS:
                    weightsAttr = &attr;
                    break;
                default:
                    break;
                }
            }
            if (!posAttr) {
                return false;
            }

            const auto readFloat3 = [&](uint32_t vIdx, const aurora::MeshVertexAttributeData &attr, Vector3 &dst) -> bool {
                const size_t off = static_cast<size_t>(vIdx) * data.vertexStride + attr.offset;
                const auto   fmt = static_cast<aurora::Format>(attr.format);
                if (fmt == aurora::Format::F_RGB32 || fmt == aurora::Format::F_RGBA32) {
                    if (off + sizeof(float) * 3 > vtxBytes.size()) {
                        return false;
                    }
                    std::memcpy(&dst.x, vtxBytes.data() + off, sizeof(float) * 3);
                    return true;
                }
                if (fmt == aurora::Format::U_RGBA8 || fmt == aurora::Format::F_RGBA8 || fmt == aurora::Format::U_RGB8) {
                    if (off + 3 > vtxBytes.size()) {
                        return false;
                    }
                    dst.x = static_cast<float>(vtxBytes[off]) / 255.0F;
                    dst.y = static_cast<float>(vtxBytes[off + 1]) / 255.0F;
                    dst.z = static_cast<float>(vtxBytes[off + 2]) / 255.0F;
                    return true;
                }
                return false;
            };

            outMesh.points.resize(data.vertexCount);
            if (normAttr) {
                outMesh.normals.resize(data.vertexCount);
            }
            if (uvAttr) {
                outMesh.uvs.resize(data.vertexCount);
            }
            if (colorAttr) {
                outMesh.displayColors.resize(data.vertexCount);
            }
            if (jointsAttr && weightsAttr) {
                outMesh.jointIndices.resize(static_cast<size_t>(data.vertexCount) * 4, 0);
                outMesh.jointWeights.resize(static_cast<size_t>(data.vertexCount) * 4, 0.0F);
            }

            for (uint32_t i = 0; i < data.vertexCount; ++i) {
                if (!readFloat3(i, *posAttr, outMesh.points[i])) {
                    return false;
                }
                if (normAttr) {
                    (void)readFloat3(i, *normAttr, outMesh.normals[i]);
                }
                if (uvAttr) {
                    const size_t off = static_cast<size_t>(i) * data.vertexStride + uvAttr->offset;
                    if (off + sizeof(float) * 2 <= vtxBytes.size()) {
                        std::memcpy(&outMesh.uvs[i].x, vtxBytes.data() + off, sizeof(float) * 2);
                    }
                }
                if (colorAttr) {
                    (void)readFloat3(i, *colorAttr, outMesh.displayColors[i]);
                }
                if (jointsAttr && weightsAttr) {
                    const size_t jOff = static_cast<size_t>(i) * data.vertexStride + jointsAttr->offset;
                    const size_t wOff = static_cast<size_t>(i) * data.vertexStride + weightsAttr->offset;
                    const auto   jFmt = static_cast<aurora::Format>(jointsAttr->format);
                    const auto   wFmt = static_cast<aurora::Format>(weightsAttr->format);
                    if (jFmt == aurora::Format::U_RGBA8 && jOff + 4 <= vtxBytes.size()) {
                        for (size_t k = 0; k < 4; ++k) {
                            outMesh.jointIndices[static_cast<size_t>(i) * 4 + k] = static_cast<int32_t>(vtxBytes[jOff + k]);
                        }
                    } else if (jFmt == aurora::Format::U_RGBA16 && jOff + 8 <= vtxBytes.size()) {
                        uint16_t raw[4] = {};
                        std::memcpy(raw, vtxBytes.data() + jOff, sizeof(raw));
                        for (size_t k = 0; k < 4; ++k) {
                            outMesh.jointIndices[static_cast<size_t>(i) * 4 + k] = static_cast<int32_t>(raw[k]);
                        }
                    } else if (jFmt == aurora::Format::U_RGBA32 && jOff + 16 <= vtxBytes.size()) {
                        uint32_t raw[4] = {};
                        std::memcpy(raw, vtxBytes.data() + jOff, sizeof(raw));
                        for (size_t k = 0; k < 4; ++k) {
                            outMesh.jointIndices[static_cast<size_t>(i) * 4 + k] = static_cast<int32_t>(raw[k]);
                        }
                    }
                    if (wFmt == aurora::Format::F_RGBA32 && wOff + 16 <= vtxBytes.size()) {
                        std::memcpy(&outMesh.jointWeights[static_cast<size_t>(i) * 4], vtxBytes.data() + wOff, sizeof(float) * 4);
                    } else if ((wFmt == aurora::Format::U_RGBA8 || wFmt == aurora::Format::F_RGBA8) && wOff + 4 <= vtxBytes.size()) {
                        for (size_t k = 0; k < 4; ++k) {
                            outMesh.jointWeights[static_cast<size_t>(i) * 4 + k] = static_cast<float>(vtxBytes[wOff + k]) / 255.0F;
                        }
                    }
                }
            }

            const auto idxType = static_cast<aurora::IndexType>(data.indexType);
            outMesh.faceVertexIndices.resize(data.indexCount);
            if (idxType == aurora::IndexType::U16) {
                if (idxBytes.size() < static_cast<size_t>(data.indexCount) * sizeof(uint16_t)) {
                    return false;
                }
                for (uint32_t i = 0; i < data.indexCount; ++i) {
                    uint16_t v = 0;
                    std::memcpy(&v, idxBytes.data() + static_cast<size_t>(i) * sizeof(uint16_t), sizeof(uint16_t));
                    outMesh.faceVertexIndices[i] = static_cast<int32_t>(v);
                }
            } else if (idxType == aurora::IndexType::U32) {
                if (idxBytes.size() < static_cast<size_t>(data.indexCount) * sizeof(uint32_t)) {
                    return false;
                }
                for (uint32_t i = 0; i < data.indexCount; ++i) {
                    uint32_t v = 0;
                    std::memcpy(&v, idxBytes.data() + static_cast<size_t>(i) * sizeof(uint32_t), sizeof(uint32_t));
                    outMesh.faceVertexIndices[i] = static_cast<int32_t>(v);
                }
            } else {
                return false;
            }

            const uint32_t triCount = data.indexCount / 3;
            outMesh.faceVertexCounts.assign(triCount, 3);

            // Resolve materials per submesh (slot 0 override comes from StaticMeshComponentData::material).
            const auto resolveSlotMat = [&](uint32_t slot) -> Uuid {
                if (slot == 0 && overrideMatUuid) {
                    return overrideMatUuid;
                }
                if (const Uuid *m = data.GetMaterialUuid(slot)) {
                    return *m;
                }
                return {};
            };

            if (data.subMeshes.size() <= 1) {
                const uint32_t slot  = data.subMeshes.empty() ? 0U : data.subMeshes[0].materialIndex;
                const Uuid     matId = resolveSlotMat(slot);
                if (matId) {
                    outMesh.defaultMaterialPath =
                        EnsureMaterialBoundPrim(matTargetStage, matTargetDir, matId, materialScopePath, cache);
                }
            } else {
                for (size_t sIdx = 0; sIdx < data.subMeshes.size(); ++sIdx) {
                    const auto       &sm = data.subMeshes[sIdx];
                    UsdMeshSubsetData sub;
                    sub.name = "SubMesh_" + std::to_string(sIdx);
                    const uint32_t firstTri = sm.indexOffset / 3;
                    const uint32_t countTri = sm.indexCount / 3;
                    sub.faceIndices.reserve(countTri);
                    for (uint32_t t = 0; t < countTri && (firstTri + t) < triCount; ++t) {
                        sub.faceIndices.push_back(static_cast<int32_t>(firstTri + t));
                    }
                    const Uuid matId = resolveSlotMat(sm.materialIndex);
                    if (matId) {
                        sub.materialPath = EnsureMaterialBoundPrim(matTargetStage, matTargetDir, matId, materialScopePath, cache);
                    }
                    if (!sub.faceIndices.empty()) {
                        outMesh.subsets.push_back(std::move(sub));
                    }
                }
            }
            return true;
        }

        // Exports an AuroraMesh into either a deduplicated assets/meshes/*.usda file (Layered) or inline (Flattened).
        bool ExportMeshBinding(UsdSchemaExportContext &ctx,
                               const std::string      &targetPrimPath,
                               const Uuid             &meshUuid,
                               const Uuid             &overrideMatUuid,
                               const std::string      &skeletonPath,
                               std::string            &error)
        {
            if (!ctx.cache.exportMeshes || !meshUuid) {
                return true;
            }
            if (ctx.cache.inlineAssets) {
                UsdMeshGeometryData geom;
                if (!UnpackAuroraMesh(meshUuid, overrideMatUuid, ctx.usdStage, ctx.layerDir, "/World/_Assets/Materials", ctx.cache, geom)) {
                    ctx.cache.warnings.push_back("Mesh asset " + meshUuid.ToString() +
                                                 " is not loaded/cooked; keeping sky:comp metadata only");
                    return true;
                }
                geom.skeletonPath = skeletonPath;
                if (const auto s = ctx.usdStage.WriteMesh(targetPrimPath, geom); !s) {
                    error = s.message;
                    return false;
                }
                return true;
            }

            // Layered mode: export deduplicated assets/meshes/<stem>.usda once and reference it onto targetPrimPath.
            std::string relMeshFromOut;
            if (const auto it = ctx.cache.exportedMeshRefs.find(meshUuid); it != ctx.cache.exportedMeshRefs.end()) {
                relMeshFromOut = it->second;
            } else {
                const std::string meshName = AssetStemName(meshUuid, "Mesh");
                relMeshFromOut             = "assets/meshes/" + meshName + ".usda";
                const fs::path meshAbs     = fs::path(ctx.cache.outputDir) / relMeshFromOut;
                const std::string meshDir  = meshAbs.parent_path().string();

                std::unique_ptr<UsdSceneStage> meshStage;
                if (const auto s = UsdSceneStage::Create(meshAbs.string(), meshStage, false); !s) {
                    error = s.message;
                    return false;
                }
                UsdMeshGeometryData geom;
                if (!UnpackAuroraMesh(meshUuid, {}, *meshStage, meshDir, "/Mesh/_Materials", ctx.cache, geom)) {
                    ctx.cache.warnings.push_back("Mesh asset " + meshUuid.ToString() +
                                                 " is not loaded/cooked; keeping sky:comp metadata only");
                    std::error_code ec;
                    fs::remove(meshAbs, ec);
                    return true;
                }
                if (const auto s = meshStage->WriteMesh("/Mesh", geom); !s) {
                    error = s.message;
                    return false;
                }
                (void)meshStage->SetDefaultPrim("/Mesh");
                if (const auto s = meshStage->Save(); !s) {
                    error = s.message;
                    return false;
                }
                ctx.cache.exportedMeshRefs.emplace(meshUuid, relMeshFromOut);
                ctx.cache.writtenFiles.push_back(meshAbs.string());
            }

            const std::string relToLayer = RelativeGenericPath(ctx.layerDir, fs::path(ctx.cache.outputDir) / relMeshFromOut);
            if (const auto s = ctx.usdStage.AddReference(targetPrimPath, relToLayer, "/Mesh"); !s) {
                error = s.message;
                return false;
            }
            if (overrideMatUuid && ctx.cache.exportMaterials) {
                const std::string matPath =
                    EnsureMaterialBoundPrim(ctx.usdStage, ctx.layerDir, overrideMatUuid, "/World/_Materials", ctx.cache);
                if (!matPath.empty()) {
                    (void)ctx.usdStage.BindMaterial(targetPrimPath, matPath);
                }
            }
            return true;
        }

        class CameraSchemaExporter final : public IUsdSchemaExporter {
        public:
            std::string ComponentName() const override
            {
                return "CameraComponent";
            }
            bool ExportComponent(UsdSchemaExportContext &ctx, std::string &error) const override
            {
                std::string targetPath;
                if (!ClaimOrCreateSchemaPrim(ctx, "Camera", "Camera", targetPath, error)) {
                    return false;
                }
                UsdCameraData cam;
                float         fovRad = 0.785398F;
                if (ReadNumberField(ctx.fields, "fov", fovRad) && fovRad > 0.0F) {
                    cam.fovY = std::clamp(fovRad * RAD_TO_DEG, 1.0F, 179.0F);
                }
                float nearZ = 0.1F;
                float farZ  = 1000.0F;
                if (ReadNumberField(ctx.fields, "nearZ", nearZ) && nearZ > 0.0F) {
                    cam.nearPlane = nearZ;
                }
                if (ReadNumberField(ctx.fields, "farZ", farZ) && farZ > cam.nearPlane) {
                    cam.farPlane = farZ;
                }
                if (const auto s = ctx.usdStage.SetCamera(targetPath, cam); !s) {
                    error = s.message;
                    return false;
                }
                return true;
            }
        };

        class DirectLightSchemaExporter final : public IUsdSchemaExporter {
        public:
            std::string ComponentName() const override
            {
                return "DirectLightComponent";
            }
            bool ExportComponent(UsdSchemaExportContext &ctx, std::string &error) const override
            {
                std::string targetPath;
                if (!ClaimOrCreateSchemaPrim(ctx, "DistantLight", "DirectLight", targetPath, error)) {
                    return false;
                }
                UsdDistantLightData light;
                (void)ReadVec3Field(ctx.fields, "color", light.color);
                (void)ReadNumberField(ctx.fields, "intensity", light.intensity);
                light.intensity = std::max(0.0F, light.intensity);
                if (const auto s = ctx.usdStage.SetDistantLight(targetPath, light); !s) {
                    error = s.message;
                    return false;
                }
                return true;
            }
        };

        class PointLightSchemaExporter final : public IUsdSchemaExporter {
        public:
            std::string ComponentName() const override
            {
                return "PointLightComponent";
            }
            bool ExportComponent(UsdSchemaExportContext &ctx, std::string &error) const override
            {
                std::string targetPath;
                if (!ClaimOrCreateSchemaPrim(ctx, "SphereLight", "PointLight", targetPath, error)) {
                    return false;
                }
                UsdSphereLightData light;
                (void)ReadVec3Field(ctx.fields, "color", light.color);
                (void)ReadNumberField(ctx.fields, "intensity", light.intensity);
                light.intensity  = std::max(0.0F, light.intensity);
                light.hasShaping = false;
                if (const auto s = ctx.usdStage.SetSphereLight(targetPath, light); !s) {
                    error = s.message;
                    return false;
                }
                return true;
            }
        };

        class SpotLightSchemaExporter final : public IUsdSchemaExporter {
        public:
            std::string ComponentName() const override
            {
                return "SpotLightComponent";
            }
            bool ExportComponent(UsdSchemaExportContext &ctx, std::string &error) const override
            {
                std::string targetPath;
                if (!ClaimOrCreateSchemaPrim(ctx, "SphereLight", "SpotLight", targetPath, error)) {
                    return false;
                }
                UsdSphereLightData light;
                (void)ReadVec3Field(ctx.fields, "color", light.color);
                (void)ReadNumberField(ctx.fields, "intensity", light.intensity);
                light.intensity  = std::max(0.0F, light.intensity);
                light.hasShaping = true;

                float innerRad = 0.0F;
                float outerRad = 0.785398F;
                (void)ReadNumberField(ctx.fields, "innerConeAngle", innerRad);
                (void)ReadNumberField(ctx.fields, "outerConeAngle", outerRad);
                outerRad           = std::clamp(outerRad, 0.01F, 3.13F);
                innerRad           = std::clamp(innerRad, 0.0F, outerRad);
                light.coneAngleDeg = outerRad * RAD_TO_DEG;
                light.coneSoftness = outerRad > 1e-4F ? std::clamp((outerRad - innerRad) / outerRad, 0.0F, 1.0F) : 0.0F;

                if (const auto s = ctx.usdStage.SetSphereLight(targetPath, light); !s) {
                    error = s.message;
                    return false;
                }
                return true;
            }
        };

        class StaticMeshSchemaExporter final : public IUsdSchemaExporter {
        public:
            std::string ComponentName() const override
            {
                return "StaticMeshComponent";
            }
            bool ExportComponent(UsdSchemaExportContext &ctx, std::string &error) const override
            {
                if (!ctx.cache.exportMeshes) {
                    return true;
                }
                const Uuid meshUuid = ReadAssetUuidField(ctx.fields, "mesh");
                if (!meshUuid) {
                    return true;
                }
                const Uuid  matOverride = ReadAssetUuidField(ctx.fields, "material");
                std::string targetPath;
                if (!ClaimOrCreateSchemaPrim(ctx, "Mesh", "Mesh", targetPath, error)) {
                    return false;
                }
                return ExportMeshBinding(ctx, targetPath, meshUuid, matOverride, {}, error);
            }
        };

        class SkeletalMeshSchemaExporter final : public IUsdSchemaExporter {
        public:
            std::string ComponentName() const override
            {
                return "SkeletalMeshComponent";
            }
            bool ExportComponent(UsdSchemaExportContext &ctx, std::string &error) const override
            {
                if (!ctx.cache.exportMeshes) {
                    return true;
                }
                const Uuid meshUuid = ReadAssetUuidField(ctx.fields, "mesh");
                const Uuid skelUuid = ReadAssetUuidField(ctx.fields, "skeleton");
                if (!meshUuid && !skelUuid) {
                    return true;
                }
                const Uuid  matOverride = ReadAssetUuidField(ctx.fields, "material");
                std::string skelRootPath;
                if (!ClaimOrCreateSchemaPrim(ctx, "SkelRoot", "SkelRoot", skelRootPath, error)) {
                    return false;
                }

                std::string skelPrimPath;
                if (skelUuid) {
                    if (auto *mgr = AssetManager::Get()) {
                        if (const auto skelAsset = mgr->LoadAsset<sky::Skeleton>(skelUuid)) {
                            skelAsset->BlockUntilLoaded();
                            if (skelAsset->IsLoaded()) {
                                const auto &sData = skelAsset->Data();
                                const size_t n    = sData.boneData.size();
                                if (n > 0 && sData.refPos.size() == n) {
                                    std::vector<std::string> jointPaths(n);
                                    std::vector<Transform>   bindTransforms(n);
                                    for (size_t i = 0; i < n; ++i) {
                                        const std::string clean =
                                            UsdSceneStage::SanitizePrimName(std::string(sData.boneData[i].name.GetStr()));
                                        const uint32_t parent = sData.boneData[i].parentIndex;
                                        if (parent < i) {
                                            jointPaths[i]     = jointPaths[parent] + "/" + clean;
                                            bindTransforms[i] = bindTransforms[parent] * sData.refPos[i];
                                        } else {
                                            jointPaths[i]     = clean;
                                            bindTransforms[i] = sData.refPos[i];
                                        }
                                    }
                                    skelPrimPath = skelRootPath + "/Skeleton";
                                    if (const auto s = ctx.usdStage.WriteSkeleton(skelPrimPath, jointPaths, bindTransforms, sData.refPos); !s) {
                                        error = s.message;
                                        return false;
                                    }
                                }
                            }
                        }
                    }
                }

                if (meshUuid) {
                    const std::string meshPrimPath = skelRootPath + "/Mesh";
                    if (const auto s = ctx.usdStage.DefinePrimAtPath(meshPrimPath, "Mesh", false); !s) {
                        error = s.message;
                        return false;
                    }
                    if (!ExportMeshBinding(ctx, meshPrimPath, meshUuid, matOverride, skelPrimPath, error)) {
                        return false;
                    }
                }
                return true;
            }
        };
    } // namespace

    bool UsdSchemaExporterRegistry::Register(std::shared_ptr<IUsdSchemaExporter> exporter)
    {
        if (!exporter || exporter->ComponentName().empty()) {
            return false;
        }
        std::unique_lock lock(mutex);
        return exporters.emplace(exporter->ComponentName(), std::move(exporter)).second;
    }

    bool UsdSchemaExporterRegistry::Unregister(const std::string &componentName)
    {
        std::unique_lock lock(mutex);
        return exporters.erase(componentName) > 0;
    }

    std::shared_ptr<IUsdSchemaExporter> UsdSchemaExporterRegistry::Find(std::string_view componentName) const
    {
        std::shared_lock lock(mutex);
        const auto       it = exporters.find(std::string(componentName));
        return it == exporters.end() ? nullptr : it->second;
    }

    void UsdSchemaExporterRegistry::EnsureBuiltinExporters()
    {
        std::unique_lock lock(mutex);
        const auto       ensure = [&](std::shared_ptr<IUsdSchemaExporter> exp) {
            if (exp && !exporters.contains(exp->ComponentName())) {
                exporters.emplace(exp->ComponentName(), std::move(exp));
            }
        };
        ensure(std::make_shared<CameraSchemaExporter>());
        ensure(std::make_shared<DirectLightSchemaExporter>());
        ensure(std::make_shared<PointLightSchemaExporter>());
        ensure(std::make_shared<SpotLightSchemaExporter>());
        ensure(std::make_shared<StaticMeshSchemaExporter>());
        ensure(std::make_shared<SkeletalMeshSchemaExporter>());
    }

} // namespace sky::usd
