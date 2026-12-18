#include <animation/builder/SkeletonBuilder.h>

#include <animation/assets/SkeletonAsset.h>
#include <framework/asset/AssetManager.h>

namespace sky::animation {

    std::string_view SkeletonBuilder::QueryType(const std::string &ext) const
    {
        return ext == ".skeleton" ? AssetTraits<Skeleton>::ASSET_TYPE : std::string_view{};
    }

    void SkeletonBuilder::Request(const AssetBuildRequest &request, AssetBuildResult &result)
    {
        result.retCode = AssetBuildRetCode::FAILED;
        result.error.clear();
        if (!request.assetInfo || !request.file) {
            result.error = "skeleton cook request lacks assetInfo or source file";
            return;
        }
        if (request.assetInfo->ext != ".skeleton") {
            result.error = "unsupported skeleton source extension: " + request.assetInfo->ext;
            return;
        }

        std::string text;
        if (!request.file->ReadString(text) || text.empty()) {
            result.error = "failed to read skeleton source file";
            return;
        }

        SkeletonData parsed;
        if (const auto status = ParseSkeletonSource(text, parsed); !status) {
            result.error = status.message;
            return;
        }

        auto      *manager = AssetManager::Get();
        const auto product = manager->CreateBuildAsset(request.assetInfo->uuid, Name(AssetTraits<Skeleton>::ASSET_TYPE.data()));
        if (!product) {
            result.error = "AuroraSkeleton asset handler unavailable";
            return;
        }
        const auto asset = std::static_pointer_cast<Asset<Skeleton>>(product);
        static_cast<SkeletonData &>(asset->Data()) = std::move(parsed);
        asset->Data().version                      = SkeletonAssetData::CURRENT_VERSION;
        asset->Data().validation                   = AnimationStatus::Ok();

        const auto &bundle = request.bundle.empty() ? request.target : request.bundle;
        if (const auto status = manager->SaveAsset(product, bundle, request.publication); !status) {
            result.error = status.Describe();
            return;
        }
        result.retCode = AssetBuildRetCode::SUCCESS;
    }

} // namespace sky::animation
