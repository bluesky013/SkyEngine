#include <animation/editor/AnimationAssetViews.h>

#include <animation/assets/AnimationAsset.h>
#include <animation/assets/GraphAsset.h>
#include <animation/assets/SkeletonAsset.h>
#include <editor/core/asset/AssetViewData.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>

#include <string>

namespace sky::animation::editor {

    namespace {
        struct AnimationSkeletonView {
            uint32_t boneCount   = 0;
            uint32_t socketCount = 0;
        };

        struct AnimationClipView {
            uint32_t channelCount  = 0;
            uint32_t eventCount    = 0;
            float    frameRate     = 0.f;
            uint32_t frameCount    = 0;
            uint32_t aclCompressed = 0;
            uint32_t skeletonBound = 0;
        };

        struct AnimationGraphView {
            uint32_t nodeCount       = 0;
            uint32_t stateCount      = 0;
            uint32_t transitionCount = 0;
            uint32_t parameterCount  = 0;
            uint32_t skeletonBound   = 0;
        };

        class ClipViewProvider final : public sky::editor::IAssetViewDataProvider {
        public:
            sky::editor::AssetViewData Build(const Uuid &uuid, const std::string &) override
            {
                auto *mgr = AssetManager::Get();
                if (mgr == nullptr) {
                    return {};
                }
                const auto asset = mgr->LoadAsset<AnimationClip>(uuid);
                if (asset == nullptr) {
                    return {};
                }
                asset->BlockUntilLoaded();
                if (!asset->IsLoaded() || !asset->Data().IsLoadValid()) {
                    return {};
                }
                const auto &data = asset->Data();

                AnimationClipView view;
                view.channelCount  = static_cast<uint32_t>(data.channels.size());
                view.eventCount    = static_cast<uint32_t>(data.events.size());
                view.frameRate     = data.frameRate;
                view.frameCount    = data.sourceFrameCount;
                view.aclCompressed = data.encoding == ClipTrackEncoding::Acl ? 1u : 0u;
                view.skeletonBound = data.skeleton ? 1u : 0u;

                Any any(view);
                return sky::editor::AssetViewData{std::move(any), GetTypeNode(any)};
            }
        };

        class GraphSummaryViewProvider final : public sky::editor::IAssetViewDataProvider {
        public:
            sky::editor::AssetViewData Build(const Uuid &uuid, const std::string &) override
            {
                auto *mgr = AssetManager::Get();
                if (mgr == nullptr) {
                    return {};
                }
                const auto asset = mgr->LoadAsset<GraphAsset>(uuid);
                if (asset == nullptr) {
                    return {};
                }
                asset->BlockUntilLoaded();
                if (!asset->IsLoaded() || !asset->Data().IsLoadValid()) {
                    return {};
                }
                const auto &def = asset->Data().graph.definition;

                AnimationGraphView view;
                view.nodeCount       = static_cast<uint32_t>(def.nodes.size());
                view.stateCount      = static_cast<uint32_t>(def.states.size());
                view.transitionCount = static_cast<uint32_t>(def.transitions.size());
                view.parameterCount  = static_cast<uint32_t>(def.parameters.size());
                view.skeletonBound   = def.skeleton ? 1u : 0u;

                Any any(view);
                return sky::editor::AssetViewData{std::move(any), GetTypeNode(any)};
            }
        };

        class SkeletonViewProvider final : public sky::editor::IAssetViewDataProvider {
        public:
            sky::editor::AssetViewData Build(const Uuid &uuid, const std::string &) override
            {
                auto *mgr = AssetManager::Get();
                if (mgr == nullptr) {
                    return {};
                }
                const auto asset = mgr->LoadAsset<Skeleton>(uuid);
                if (asset == nullptr) {
                    return {};
                }
                asset->BlockUntilLoaded();
                if (!asset->IsLoaded() || !asset->Data().IsLoadValid()) {
                    return {};
                }
                const auto &data = asset->Data();

                AnimationSkeletonView view;
                view.boneCount   = static_cast<uint32_t>(data.boneData.size());
                view.socketCount = static_cast<uint32_t>(data.sockets.size());

                Any any(view);
                return sky::editor::AssetViewData{std::move(any), GetTypeNode(any)};
            }
        };

        SkeletonViewProvider     g_skeletonView;
        ClipViewProvider         g_clipView;
        GraphSummaryViewProvider g_graphView;
    } // namespace

    void ReflectAnimationAssetViews(SerializationContext *context)
    {
        constexpr uint32_t kReadOnly = static_cast<uint32_t>(CommonPropertyKey::READONLY);
        context->Register<AnimationSkeletonView>("AnimationSkeletonView")
            .Member<&AnimationSkeletonView::boneCount>("boneCount")
            .Property(kReadOnly, Any(true))
            .Member<&AnimationSkeletonView::socketCount>("socketCount")
            .Property(kReadOnly, Any(true));

        context->Register<AnimationClipView>("AnimationClipView")
            .Member<&AnimationClipView::channelCount>("channelCount")
            .Property(kReadOnly, Any(true))
            .Member<&AnimationClipView::eventCount>("eventCount")
            .Property(kReadOnly, Any(true))
            .Member<&AnimationClipView::frameRate>("frameRate")
            .Property(kReadOnly, Any(true))
            .Member<&AnimationClipView::frameCount>("frameCount")
            .Property(kReadOnly, Any(true))
            .Member<&AnimationClipView::aclCompressed>("aclCompressed")
            .Property(kReadOnly, Any(true))
            .Member<&AnimationClipView::skeletonBound>("skeletonBound")
            .Property(kReadOnly, Any(true));

        context->Register<AnimationGraphView>("AnimationGraphView")
            .Member<&AnimationGraphView::nodeCount>("nodeCount")
            .Property(kReadOnly, Any(true))
            .Member<&AnimationGraphView::stateCount>("stateCount")
            .Property(kReadOnly, Any(true))
            .Member<&AnimationGraphView::transitionCount>("transitionCount")
            .Property(kReadOnly, Any(true))
            .Member<&AnimationGraphView::parameterCount>("parameterCount")
            .Property(kReadOnly, Any(true))
            .Member<&AnimationGraphView::skeletonBound>("skeletonBound")
            .Property(kReadOnly, Any(true));
    }

    void RegisterAnimationAssetViews()
    {
        auto *registry = sky::editor::AssetViewDataRegistry::Get();
        registry->Register(std::string(AssetTraits<Skeleton>::ASSET_TYPE), &g_skeletonView);
        registry->Register(std::string(AssetTraits<AnimationClip>::ASSET_TYPE), &g_clipView);
        registry->Register(std::string(AssetTraits<GraphAsset>::ASSET_TYPE), &g_graphView);
    }

    void UnregisterAnimationAssetViews()
    {
        auto *registry = sky::editor::AssetViewDataRegistry::Get();
        registry->Unregister(std::string(AssetTraits<Skeleton>::ASSET_TYPE), &g_skeletonView);
        registry->Unregister(std::string(AssetTraits<AnimationClip>::ASSET_TYPE), &g_clipView);
        registry->Unregister(std::string(AssetTraits<GraphAsset>::ASSET_TYPE), &g_graphView);
    }

} // namespace sky::animation::editor
