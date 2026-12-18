#include <animation/builder/ClipBuilder.h>

#include <animation/assets/AnimationAsset.h>
#include <animation/assets/SkeletonAsset.h>
#include <animation/authoring/AnimationClipCompressor.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>

namespace sky::animation {

    std::string_view ClipBuilder::QueryType(const std::string &ext) const
    {
        return ext == ".anim" ? AssetTraits<AnimationClip>::ASSET_TYPE : std::string_view{};
    }

    void ClipBuilder::Request(const AssetBuildRequest &request, AssetBuildResult &result)
    {
        result.retCode = AssetBuildRetCode::FAILED;
        result.error.clear();
        if (!request.assetInfo || !request.file) {
            result.error = "clip cook request lacks assetInfo or source file";
            return;
        }
        if (request.assetInfo->ext != ".anim") {
            result.error = "unsupported animation clip source extension: " + request.assetInfo->ext;
            return;
        }

        AnimationClip    clip;
        Uuid             skeletonUuid;
        AnimAclBuildHint aclHint;

        std::string text;
        if (!request.file->ReadString(text) || text.empty()) {
            result.error = "failed to read .anim JSON source";
            return;
        }
        if (const auto s = ParseAnimJsonSource(text, clip, skeletonUuid, aclHint); !s) {
            result.error = s.message;
            return;
        }

        // Preserve explicit source frame count before key reduction.
        if (!clip.HasExplicitFrameCount()) {
            clip.SetSourceFrameCount(clip.GetFrameCount());
        }

        const auto &bundle  = request.bundle.empty() ? request.target : request.bundle;
        auto       *manager = AssetManager::Get();
        if (manager == nullptr) {
            result.error = "AssetManager is unavailable";
            return;
        }

        // Validate referenced skeleton and resolve synchronously without touching cook/load worker pools.
        if (skeletonUuid) {
            AssetSourcePtr skelSrc;
            if (auto *db = AssetDataBase::Get()) {
                skelSrc = db->FindAsset(skeletonUuid);
                if (skelSrc) {
                    std::string resolvedType;
                    if (auto *b = AssetBuilderManager::Get()->QueryBuilder(skelSrc->ext)) {
                        resolvedType = std::string(b->QueryType(skelSrc->ext));
                    } else if (skelSrc->ext == ".skeleton") {
                        resolvedType = std::string(AssetTraits<Skeleton>::ASSET_TYPE);
                    }
                    if (!resolvedType.empty() && resolvedType != AssetTraits<Skeleton>::ASSET_TYPE) {
                        result.error = "clip skeleton dependency has wrong asset type: " + resolvedType;
                        return;
                    }
                } else {
                    GeneratedAssetRecord genRec;
                    if (db->GetGenerated(skeletonUuid, genRec) && !genRec.type.empty() &&
                        genRec.type != AssetTraits<Skeleton>::ASSET_TYPE) {
                        result.error = "clip skeleton dependency has wrong generated asset type: " + genRec.type;
                        return;
                    }
                }
            }

            SkeletonPtr skeleton;
            if (const auto cached = manager->FindAsset<Skeleton>(skeletonUuid); cached && cached->IsLoaded()) {
                AnimationStatus skelStatus;
                skeleton = FetchOrCreateSkeletonByAsset(cached, &skelStatus);
            }
            if (!skeleton) {
                AssetProductInspection insp;
                if (manager->InspectProduct(skeletonUuid, bundle, insp) && insp.type == AssetTraits<Skeleton>::ASSET_TYPE && insp.payload) {
                    BinaryInputArchive skelBin(*insp.payload);
                    SkeletonAssetData  skelData;
                    skelData.Load(skelBin);
                    if (skelData.IsLoadValid()) {
                        skeleton = Skeleton::BuildSkeleton(skelData);
                    }
                }
            }
            if (!skeleton && skelSrc && skelSrc->ext == ".skeleton") {
                if (auto *db = AssetDataBase::Get()) {
                    if (const auto srcFile = db->OpenFile(skelSrc)) {
                        std::string skelJson;
                        SkeletonData skelData;
                        if (srcFile->ReadString(skelJson) && ParseSkeletonSource(skelJson, skelData)) {
                            skeleton = Skeleton::BuildSkeleton(skelData);
                        }
                    }
                }
            }

            if (skeleton) {
                if (const auto s = clip.Validate(*skeleton); !s) {
                    result.error = s.message;
                    return;
                }
                if (aclHint.enabled && clip.GetFrameCount() > 0 && clip.GetFrameRate() > 0.f) {
                    AclCompressionSettings compSettings;
                    compSettings.enabled          = true;
                    compSettings.errorThreshold   = aclHint.errorThreshold;
                    compSettings.compressionLevel = aclHint.compressionLevel;
                    AnimationCompressedClip compressed;
                    if (const auto compStatus = AnimationClipCompressor::Compress(clip, *skeleton, compSettings, compressed); !compStatus) {
                        result.error = compStatus.message;
                        return;
                    }
                    clip.GetCompressedPayloadMutable() = std::move(compressed);
                }
            }
        }

        clip.CompressAllPlateaus();

        const auto product = manager->CreateBuildAsset(request.assetInfo->uuid, Name(AssetTraits<AnimationClip>::ASSET_TYPE.data()));
        if (!product) {
            result.error = "AnimationClip asset handler unavailable";
            return;
        }
        const auto asset = std::static_pointer_cast<Asset<AnimationClip>>(product);
        if (const auto s = asset->Data().PopulateFromClip(clip, skeletonUuid, aclHint); !s) {
            result.error = s.message;
            return;
        }

        std::vector<uint8_t> bulk;
        if (const auto s = asset->Data().BuildBulk(bulk); !s) {
            result.error = s.message;
            return;
        }
        if (!bulk.empty()) {
            asset->AddBulk(bulk.data(), bulk.size());
        }

        asset->ResetDependencies();
        request.assetInfo->dependencies.clear();
        if (skeletonUuid) {
            asset->AddDependencies(skeletonUuid);
            request.assetInfo->dependencies.push_back(skeletonUuid);
        }

        if (const auto status = manager->SaveAsset(product, bundle, request.publication); !status) {
            result.error = status.Describe();
            return;
        }
        result.retCode = AssetBuildRetCode::SUCCESS;
    }

} // namespace sky::animation
