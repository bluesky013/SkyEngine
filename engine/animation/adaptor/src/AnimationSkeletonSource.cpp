#include <animation/world/AnimationSkeletonSource.h>

#include <animation/assets/SkeletonAsset.h>
#include <framework/asset/AssetManager.h>

namespace sky::animation {

    namespace {
        class SkeletonSourceRequest final : public IAnimationSourceRequest<Skeleton> {
        public:
            explicit SkeletonSourceRequest(const Uuid &id) : assetId(id)
            {
                if (auto *mgr = AssetManager::Get(); mgr != nullptr && assetId) {
                    asset = mgr->LoadAsset<Skeleton>(assetId, AssetLoadPolicy::ProductsOnly);
                }
            }

            AnimationSourceResult<Skeleton> Poll() override
            {
                AnimationSourceResult<Skeleton> res;
                res.version.asset = assetId;
                if (!asset) {
                    res.state  = AnimationSourceState::Error;
                    res.status = AnimationStatus::Error(AnimationError::InvalidSkeleton, "Skeleton asset could not be requested");
                    return res;
                }
                if (asset->GetStatus() == AssetBase::Status::FAILED) {
                    res.state  = AnimationSourceState::Error;
                    res.status = AnimationStatus::Error(AnimationError::InvalidAsset, "Skeleton product failed to load");
                    return res;
                }
                if (!asset->IsLoaded()) {
                    res.state = AnimationSourceState::Pending;
                    return res;
                }
                AnimationStatus status;
                auto            skeleton = FetchOrCreateSkeletonByAsset(asset, &status);
                if (!skeleton || !status) {
                    res.state  = AnimationSourceState::Error;
                    res.status = status ? AnimationStatus::Error(AnimationError::InvalidSkeleton, "Skeleton build failed") : status;
                    return res;
                }
                res.assetLease         = asset;
                res.resource           = std::move(skeleton);
                res.version.generation = asset->GetInstanceId();
                res.version.revision   = asset->GetRevision();
                res.version.layout     = res.resource->GetLayoutSignature();
                res.state              = AnimationSourceState::Ready;
                res.status             = AnimationStatus::Ok();
                return res;
            }

        private:
            Uuid                             assetId;
            std::shared_ptr<Asset<Skeleton>> asset;
        };

        class AnimationSkeletonSourceImpl final : public IAnimationSkeletonSource {
        public:
            AnimationSourceRequest<Skeleton> Request(const Uuid &id) override
            {
                return AnimationSourceRequest<Skeleton>(std::make_shared<SkeletonSourceRequest>(id));
            }
            uint64_t GetChangeSerial() const override
            {
                auto *mgr = AssetManager::Get();
                return mgr != nullptr ? mgr->GetProductChangeSerial() : 0u;
            }
        };
    } // namespace

    std::unique_ptr<IAnimationSkeletonSource> CreateAnimationSkeletonSource()
    {
        return std::make_unique<AnimationSkeletonSourceImpl>();
    }

} // namespace sky::animation
