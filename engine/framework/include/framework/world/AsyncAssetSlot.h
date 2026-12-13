#pragma once

#include <core/util/Uuid.h>
#include <framework/asset/AssetManager.h>
#include <framework/world/Component.h>

#include <memory>
#include <string>

namespace sky {

    // Reusable non-blocking asset loading slot for components implementing PrepareForWorld / PollWorldPreparation.
    template <typename AssetT>
    class AsyncAssetSlot {
    public:
        using Ptr = std::shared_ptr<Asset<AssetT>>;

        ComponentPreparation Prepare(const Uuid &id, std::string &error)
        {
            error.clear();
            if (!id) {
                Reset();
                return ComponentPreparation::Ready;
            }
            Request(id);
            return Poll(id, error);
        }

        ComponentPreparation Poll(const Uuid &id, std::string &error) const
        {
            error.clear();
            if (!id) {
                return ComponentPreparation::Ready;
            }
            if (!asset || asset->GetUuid() != id) {
                error = "Asset could not be requested: " + id.ToString();
                return ComponentPreparation::Failed;
            }
            const auto status = asset->GetStatus();
            if (status == AssetBase::Status::FAILED) {
                error = "Asset failed to load: " + id.ToString();
                return ComponentPreparation::Failed;
            }
            return status == AssetBase::Status::LOADED ? ComponentPreparation::Ready : ComponentPreparation::Preparing;
        }

        void Request(const Uuid &id)
        {
            if (!id) {
                Reset();
                return;
            }
            if (!asset || asset->GetUuid() != id) {
                asset   = AssetManager::Get()->LoadAsset<AssetT>(id);
                applied = false;
            }
        }

        // Invokes onLoaded once when the requested asset reaches LOADED; returns false while pending or failed.
        template <typename Fn>
        bool ConsumeIfReady(Fn &&onLoaded)
        {
            if (applied || !asset) {
                return false;
            }
            if (asset->GetStatus() == AssetBase::Status::FAILED) {
                asset.reset();
                return false;
            }
            if (!asset->IsLoaded()) {
                return false;
            }
            onLoaded(asset);
            applied = true;
            return true;
        }

        bool HasPending() const
        {
            return asset != nullptr && !applied;
        }

        void InvalidateApplied()
        {
            applied = false;
        }

        void Reset()
        {
            asset.reset();
            applied = false;
        }

    private:
        Ptr  asset;
        bool applied = false;
    };

} // namespace sky
