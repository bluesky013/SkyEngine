//
// Created on 2026/11/10.
//
#pragma once

#include <aurora/adaptor/renderer/ISceneRenderExtensionSource.h>
#include <aurora/adaptor/renderer/SceneExtensionRegistration.h>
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
        struct ViewFrameKey {
            Uuid     world;
            uint32_t outputIndex      = 0;
            uint32_t outputGeneration = 0;

            bool operator==(const ViewFrameKey &other) const noexcept = default;
        };
        struct ViewFrameKeyHash {
            size_t operator()(const ViewFrameKey &key) const noexcept
            {
                size_t h = std::hash<Uuid>{}(key.world);
                h ^= std::hash<uint32_t>{}(key.outputIndex) + 0x9e3779b9u + (h << 6) + (h >> 2);
                h ^= std::hash<uint32_t>{}(key.outputGeneration) + 0x9e3779b9u + (h << 6) + (h >> 2);
                return h;
            }
        };
        struct WorldFrame {
            Uuid             attachment;
            EnvironmentFrame frame;
        };
        void                                                           ReportIssues(std::vector<EnvironmentBindingIssue> next);
        std::unordered_map<Uuid, WorldFrame>                           worldFrames;
        std::unordered_map<ViewFrameKey, WorldFrame, ViewFrameKeyHash> viewFrames;
        std::vector<EnvironmentBindingIssue>                             issues;
        std::shared_ptr<EnvironmentFrameEvaluator>                       evaluator;
        aurora::SceneExtensionRegistration<EnvironmentRenderFeature>     registration;
    };
} // namespace sky::weather
