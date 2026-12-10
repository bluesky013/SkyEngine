//
// Created on 2026/11/10.
//
#pragma once

#include <array>
#include <aurora/renderer/IRenderFeature.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <utility>
#include <weather/EnvironmentFrame.h>

namespace sky::weather {
    std::variant<aurora::RendererError, aurora::FrameExtensionPayload>
    EncodeEnvironment(const EnvironmentSettings &, aurora::ViewportId, double timeSeconds);
    std::variant<aurora::RendererError, aurora::FrameExtensionPayload> EncodeEnvironment(const EnvironmentFrame &, aurora::ViewportId);
    std::variant<aurora::RendererError, EnvironmentFrame>              DecodeEnvironmentFrame(const aurora::FrameExtensionPayload &);

    class EnvironmentRenderFeature final : public aurora::ISceneRenderExtension {
    public:
        explicit EnvironmentRenderFeature(aurora::ShaderResources resources = {}) : files(std::move(resources))
        {
        }
        Name GetName() const override
        {
            return Name("weather.environment");
        }
        uint32_t GetOrder() const override
        {
            return 50;
        }
        bool SupportsReverseDepth() const override
        {
            return true;
        }
        aurora::SceneTemporalResponse GetTemporalResponse() const override
        {
            return aurora::SceneTemporalResponse::REACTIVE;
        }
        bool RequiresSampledDepth() const override
        {
            return true;
        }
        std::optional<aurora::RendererError> Validate(const aurora::FrameExtensionPayload &) const override;
        std::variant<aurora::RendererError, std::optional<aurora::SceneHeightFog>>
                                     DescribeMedium(const aurora::FrameExtensionPayload &) const override;
        aurora::FrameOperationResult Prepare(aurora::FrameFeaturePrepareContext &) override;
        aurora::FrameOperationResult
             Build(aurora::FrameGraphBuildContext &, const aurora::SceneRenderStageContext &, const aurora::FrameExtensionPayload &) override;
        void OnRetired() override;

    private:
        enum class Program : uint32_t { COMPOSITE, INTEGRATE, RESOLVE, REACTIVE, END };
        aurora::ShaderResources                                            files;
        std::array<aurora::ShaderPtr, static_cast<uint32_t>(Program::END)> shaders;
        aurora::API                                                        backend = aurora::API::DEFAULT;
        uint64_t                                                           epoch   = 0;
    };
} // namespace sky::weather
