//
// Created on 2026/11/10.
//
#pragma once

#include <aurora/adaptor/renderer/ISceneRenderExtensionSource.h>
#include <memory>
#include <unordered_map>
#include <weather/EnvironmentFrame.h>

namespace sky::weather {
    class EnvironmentRenderFeature;
    class EnvironmentFrameEvaluator;
    struct EnvironmentBindingIssue {
        Uuid         world;
        WeatherError error;
        bool         authoredFallback = false;
    };
    class EnvironmentRenderSource final : public aurora::ISceneRenderExtensionSource {
    public:
        explicit EnvironmentRenderSource(aurora::RenderFeatureId featureId, std::shared_ptr<EnvironmentFrameEvaluator> evaluator = {});
        std::optional<aurora::RendererError>     Append(aurora::FramePacket &, const aurora::SceneExtensionSourceContext &) override;
        void                                     RequestRetire();
        std::span<const EnvironmentBindingIssue> GetIssues() const
        {
            return issues;
        }

    private:
        struct WorldFrame {
            Uuid             attachment;
            EnvironmentFrame frame;
        };
        void                                       ReportIssues(std::vector<EnvironmentBindingIssue> next);
        std::unordered_map<Uuid, WorldFrame>       worldFrames;
        std::vector<EnvironmentBindingIssue>       issues;
        std::shared_ptr<EnvironmentRenderFeature>  feature;
        aurora::ShaderResources                    shaders;
        std::shared_ptr<EnvironmentFrameEvaluator> evaluator;
        aurora::RenderFeatureId                    id;
        aurora::RenderFeatureId                    registeredScene;
        uint64_t                                   hostEpoch   = 0;
        uint64_t                                   deviceEpoch = 0;
    };
} // namespace sky::weather
