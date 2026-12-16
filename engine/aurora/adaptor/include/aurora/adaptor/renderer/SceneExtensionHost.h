#pragma once

#include <aurora/adaptor/renderer/ISceneRenderExtensionSource.h>
#include <aurora/adaptor/renderer/SceneExtensionRetirementQueue.h>
#include <aurora/adaptor/renderer/SceneRenderExtensionSourceRegistry.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace sky::aurora {

    // Host-side coordinator for scene extension epochs, retirement tracking, and source appends.
    class SceneExtensionHost {
    public:
        void Begin(RenderFeatureId scene)
        {
            sceneFeature = scene;
            hostEpoch    = scene.IsValid() ? SceneExtensionRetirementQueue::Get()->NextHostEpoch() : 0;
            retiringExtensions.clear();
        }

        void OnEvent(const RendererEvent &event)
        {
            if (const auto *retired = std::get_if<RenderFeatureRetired>(&event))
                std::erase(retiringExtensions, retired->feature.index);
            if (std::holds_alternative<RendererStopped>(event))
                retiringExtensions.clear();
        }

        void DrainRetirements(FramePacket &packet, uint64_t deviceEpoch)
        {
            if (!sceneFeature.IsValid() || hostEpoch == 0 || deviceEpoch == 0)
                return;
            std::vector<SceneExtensionRetirement> retirements;
            SceneExtensionRetirementQueue::Get()->DrainForSession(sceneFeature, hostEpoch, deviceEpoch, retirements);
            for (const auto &item : retirements) {
                packet.featureCommands.push_back(RetireSceneExtension{item.extension, item.scene});
                if (std::find(retiringExtensions.begin(), retiringExtensions.end(), item.extension.index) == retiringExtensions.end())
                    retiringExtensions.push_back(item.extension.index);
            }
        }

        bool HasSources() const
        {
            return !SceneRenderExtensionSourceRegistry::Get()->Empty();
        }

        std::optional<RendererError> AppendSources(FramePacket                                &packet,
                                                   const RendererInfo                         &info,
                                                   const std::shared_ptr<ISceneResourceSource> &resources,
                                                   std::span<const SceneExtensionSourceView>   views,
                                                   const ShaderResources                      &shaders)
        {
            auto *sources = SceneRenderExtensionSourceRegistry::Get();
            if (sources->Empty())
                return {};
            return sources->Append(packet, {sceneFeature, hostEpoch, info, resources, views, shaders, retiringExtensions});
        }

        void Reset(uint64_t deviceEpoch)
        {
            if (sceneFeature.IsValid() && hostEpoch != 0 && deviceEpoch != 0)
                SceneExtensionRetirementQueue::Get()->ClearForSession(sceneFeature, hostEpoch, deviceEpoch);
            sceneFeature = {};
            hostEpoch    = 0;
            retiringExtensions.clear();
        }

    private:
        RenderFeatureId       sceneFeature;
        uint64_t              hostEpoch = 0;
        std::vector<uint32_t> retiringExtensions;
    };

} // namespace sky::aurora
