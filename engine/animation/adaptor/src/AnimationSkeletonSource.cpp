#include <animation/world/AnimationSkeletonSource.h>

#include <animation/assets/SkeletonAsset.h>
#include <framework/asset/AssetManager.h>

#include <mutex>
#include <unordered_map>

namespace sky::animation {

    aurora::SkinStatus BuildSkinTargetLayout(const Skeleton &skeleton, aurora::SkinTargetLayout &out)
    {
        if (!skeleton.GetRefPos()) {
            return {aurora::SkinError::InvalidData, "Skeleton reference pose is missing"};
        }
        aurora::SkinTargetLayout target;
        target.signature  = skeleton.GetLayoutSignature();
        const auto status = skeleton.GetRefPos()->ToSkinRenderData(target.referenceModels, Transform::GetIdentity());
        if (!status) {
            return {aurora::SkinError::InvalidData, status.message};
        }
        target.paths.reserve(skeleton.GetNumBones());
        for (size_t i = 0; i < skeleton.GetNumBones(); ++i) {
            target.paths.emplace_back(skeleton.GetBoneByIndex(static_cast<BoneIndex>(i))->name.GetStr());
        }
        out = std::move(target);
        return {};
    }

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

        class SkeletalRigSourceImpl final : public aurora::ISkeletalRigSource {
        public:
            aurora::SkeletalRigLayoutResult ResolveRig(const Uuid &skeletonAssetId) const override
            {
                aurora::SkeletalRigLayoutResult out;
                out.version.asset = skeletonAssetId;
                auto *mgr         = AssetManager::Get();
                if (mgr == nullptr || !skeletonAssetId) {
                    out.state      = aurora::SkeletalPoseState::Error;
                    out.diagnostic = "Skeletal mesh requires a valid Skeleton asset id";
                    return out;
                }
                const auto asset = mgr->LoadAsset<Skeleton>(skeletonAssetId, AssetLoadPolicy::ProductsOnly);
                if (!asset || asset->GetType() != Name(aurora::SKELETON_ASSET_TYPE.data())) {
                    out.state      = aurora::SkeletalPoseState::Error;
                    out.diagnostic = "Skeletal mesh requires an AuroraSkeleton asset";
                    return out;
                }
                if (asset->GetStatus() == AssetBase::Status::FAILED) {
                    out.state      = aurora::SkeletalPoseState::Error;
                    out.diagnostic = "Skeletal mesh Skeleton failed to load";
                    return out;
                }
                if (!asset->IsLoaded()) {
                    out.state = aurora::SkeletalPoseState::Pending;
                    return out;
                }

                const Uuid     generation = asset->GetInstanceId();
                const uint64_t revision   = asset->GetRevision();
                {
                    std::lock_guard<std::mutex> lock(cacheMutex);
                    if (const auto it = cache.find(skeletonAssetId);
                        it != cache.end() && it->second.version.generation == generation && it->second.version.revision == revision) {
                        return it->second;
                    }
                }

                AnimationStatus rigStatus;
                const auto      rig = FetchOrCreateSkeletonByAsset(asset, &rigStatus);
                if (!rig || !rigStatus) {
                    out.state      = aurora::SkeletalPoseState::Error;
                    out.diagnostic = rigStatus.message.empty() ? "Skeleton build failed" : rigStatus.message;
                    return out;
                }

                const auto layoutStatus = BuildSkinTargetLayout(*rig, out.targetLayout);
                if (!layoutStatus) {
                    out.state      = aurora::SkeletalPoseState::Error;
                    out.diagnostic = layoutStatus.message;
                    return out;
                }

                out.state              = aurora::SkeletalPoseState::Ready;
                out.version.generation = generation;
                out.version.revision   = revision;
                out.version.layout     = out.targetLayout.signature;

                {
                    std::lock_guard<std::mutex> lock(cacheMutex);
                    constexpr size_t            kMaxCachedRigs = 512;
                    if (cache.size() >= kMaxCachedRigs) {
                        cache.clear();
                    }
                    cache[skeletonAssetId] = out;
                }
                return out;
            }

            uint64_t GetChangeSerial() const override
            {
                auto *mgr = AssetManager::Get();
                return mgr != nullptr ? mgr->GetProductChangeSerial() : 0u;
            }

        private:
            mutable std::mutex                                                 cacheMutex;
            mutable std::unordered_map<Uuid, aurora::SkeletalRigLayoutResult> cache;
        };
    } // namespace

    std::unique_ptr<IAnimationSkeletonSource> CreateAnimationSkeletonSource()
    {
        return std::make_unique<AnimationSkeletonSourceImpl>();
    }

    std::unique_ptr<aurora::ISkeletalRigSource> CreateSkeletalRigSource()
    {
        return std::make_unique<SkeletalRigSourceImpl>();
    }

} // namespace sky::animation
