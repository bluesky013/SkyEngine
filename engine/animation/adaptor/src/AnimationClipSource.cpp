#include <animation/world/AnimationClipSource.h>

#include <animation/assets/AnimationAsset.h>
#include <framework/asset/AssetManager.h>

namespace sky::animation {

    namespace {
        class ClipSourceRequest final : public IAnimationSourceRequest<AnimationClip> {
        public:
            explicit ClipSourceRequest(const Uuid &id) : assetId(id)
            {
                if (auto *mgr = AssetManager::Get(); mgr != nullptr && assetId) {
                    asset = mgr->LoadAsset<AnimationClip>(assetId, AssetLoadPolicy::ProductsOnly);
                }
            }

            AnimationSourceResult<AnimationClip> Poll() override
            {
                AnimationSourceResult<AnimationClip> res;
                res.version.asset = assetId;
                if (!asset) {
                    res.state  = AnimationSourceState::Error;
                    res.status = AnimationStatus::Error(AnimationError::MissingClip, "AnimationClip asset could not be requested");
                    return res;
                }
                if (asset->GetStatus() == AssetBase::Status::FAILED) {
                    res.state  = AnimationSourceState::Error;
                    res.status = AnimationStatus::Error(AnimationError::InvalidAsset, "AnimationClip product failed to load");
                    return res;
                }
                if (!asset->IsLoaded()) {
                    res.state = AnimationSourceState::Pending;
                    return res;
                }
                AnimationStatus status;
                auto            clip = FetchOrCreateAnimationClipByAsset(asset, &status);
                if (!clip || !status) {
                    res.state  = AnimationSourceState::Error;
                    res.status = status ? AnimationStatus::Error(AnimationError::InvalidAsset, "AnimationClip instantiation failed") : status;
                    return res;
                }
                res.assetLease         = asset;
                res.resource           = std::move(clip);
                res.skeletonHint       = asset->Data().skeleton;
                res.version.generation = asset->GetInstanceId();
                res.version.revision   = asset->GetRevision();
                res.state              = AnimationSourceState::Ready;
                res.status             = AnimationStatus::Ok();
                return res;
            }

        private:
            Uuid                                  assetId;
            std::shared_ptr<Asset<AnimationClip>> asset;
        };

        class AnimationClipSourceImpl final : public IAnimationClipSource {
        public:
            AnimationSourceRequest<AnimationClip> Request(const Uuid &id) override
            {
                return AnimationSourceRequest<AnimationClip>(std::make_shared<ClipSourceRequest>(id));
            }
            uint64_t GetChangeSerial() const override
            {
                auto *mgr = AssetManager::Get();
                return mgr != nullptr ? mgr->GetProductChangeSerial() : 0u;
            }
        };
    } // namespace

    std::unique_ptr<IAnimationClipSource> CreateAnimationClipSource()
    {
        return std::make_unique<AnimationClipSourceImpl>();
    }

} // namespace sky::animation
