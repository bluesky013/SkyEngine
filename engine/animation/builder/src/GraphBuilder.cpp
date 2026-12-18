#include <animation/builder/GraphBuilder.h>

#include <animation/assets/AnimationAsset.h>
#include <animation/assets/GraphAsset.h>
#include <animation/assets/SkeletonAsset.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>

namespace sky::animation {

    std::string_view GraphBuilder::QueryType(const std::string &ext) const
    {
        return ext == ".graph" ? AssetTraits<GraphAsset>::ASSET_TYPE : std::string_view{};
    }

    void GraphBuilder::Request(const AssetBuildRequest &request, AssetBuildResult &result)
    {
        result.retCode = AssetBuildRetCode::FAILED;
        result.error.clear();
        if (!request.assetInfo || !request.file) {
            result.error = "graph cook request lacks assetInfo or source file";
            return;
        }
        if (request.assetInfo->ext != ".graph") {
            result.error = "unsupported graph source extension: " + request.assetInfo->ext;
            return;
        }

        std::string text;
        if (!request.file->ReadString(text) || text.empty()) {
            result.error = "failed to read .graph source file";
            return;
        }

        GraphSource parsed;
        if (const auto val = ParseGraphSource(text, parsed, request.assetInfo->uuid); !val) {
            result.error = val.diagnostics.front().message;
            return;
        }

        CookedGraph cooked;
        if (const auto val = CompileGraphDefinition(parsed.definition, cooked); !val) {
            result.error = val.diagnostics.front().message;
            return;
        }

        if (auto *db = AssetDataBase::Get()) {
            auto verifyDep = [&](const Uuid &id, std::string_view expectedType) -> bool {
                if (!id) {
                    return false;
                }
                if (const auto src = db->FindAsset(id)) {
                    if (auto *b = AssetBuilderManager::Get()->QueryBuilder(src->ext)) {
                        return b->QueryType(src->ext) == expectedType;
                    }
                    if (src->ext == ".skeleton") {
                        return expectedType == AssetTraits<Skeleton>::ASSET_TYPE;
                    }
                    if (src->ext == ".anim") {
                        return expectedType == AssetTraits<AnimationClip>::ASSET_TYPE;
                    }
                    return false;
                }
                GeneratedAssetRecord rec;
                if (db->GetGenerated(id, rec)) {
                    return rec.active && rec.type == expectedType;
                }
                return false;
            };

            if (!verifyDep(cooked.definition.skeleton, AssetTraits<Skeleton>::ASSET_TYPE)) {
                result.error = "graph references missing or wrong type skeleton dependency";
                return;
            }
            for (const auto &node : cooked.definition.nodes) {
                if (node.kind == GraphNodeKind::Clip) {
                    if (!verifyDep(node.clip, AssetTraits<AnimationClip>::ASSET_TYPE)) {
                        result.error = "graph Clip node '" + node.name + "' references missing or wrong type AnimationClip";
                        return;
                    }
                } else if (node.kind == GraphNodeKind::BlendSpace1D || node.kind == GraphNodeKind::BlendSpace2D) {
                    for (const auto &s : node.samples) {
                        if (!verifyDep(s.clip, AssetTraits<AnimationClip>::ASSET_TYPE)) {
                            result.error = "graph BlendSpace node '" + node.name + "' references missing or wrong type AnimationClip";
                            return;
                        }
                    }
                }
            }
        }

        auto      *manager = AssetManager::Get();
        const auto product = manager->CreateBuildAsset(request.assetInfo->uuid, Name(AssetTraits<GraphAsset>::ASSET_TYPE.data()));
        if (!product) {
            result.error = "AnimationGraph asset handler unavailable";
            return;
        }
        const auto asset = std::static_pointer_cast<Asset<GraphAsset>>(product);
        asset->Data().graph      = std::move(cooked);
        asset->Data().validation = {};

        asset->ResetDependencies();
        request.assetInfo->dependencies.clear();
        for (const auto &dep : asset->Data().graph.dependencies) {
            asset->AddDependencies(dep);
            request.assetInfo->dependencies.push_back(dep);
        }

        const auto &bundle = request.bundle.empty() ? request.target : request.bundle;
        if (const auto status = manager->SaveAsset(product, bundle, request.publication); !status) {
            result.error = status.Describe();
            return;
        }
        result.retCode = AssetBuildRetCode::SUCCESS;
    }

} // namespace sky::animation
