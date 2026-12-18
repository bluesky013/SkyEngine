#pragma once

#include <aurora/renderer/IRenderFeature.h>
#include <optional>
#include <variant>

namespace sky::aurora {
    struct SceneBloomSettings;
    struct ShaderResources;

    namespace shared {
        struct BloomParams;
    } // namespace shared

    class SceneBloomRenderer {
    public:
        FrameOperationResult                       Prepare(FrameFeaturePrepareContext &context, const ShaderResources &shaders);
        std::variant<FrameError, GraphImageHandle> Apply(FrameGraphBuildContext   &context,
                                                         GraphImageHandle          hdrColor,
                                                         Extent2D                  extent,
                                                         PixelFormat               hdrFormat,
                                                         const SceneBloomSettings &settings,
                                                         float                     exposureLog2);
        void                                       Reset();

    private:
        FrameOperationResult EnsureSampler(FrameGraphBuildContext &context);
        FrameOperationResult RunFullscreen(FrameGraphBuildContext    &context,
                                           const ShaderPtr           &shader,
                                           const shared::BloomParams &params,
                                           GraphImageHandle           source,
                                           GraphImageHandle           secondary,
                                           bool                       bindSampler,
                                           GraphImageHandle           destination,
                                           Extent2D                   destinationExtent,
                                           const char                *profileLabel);

        ShaderPtr                   prefilter;
        ShaderPtr                   prefilter32f;
        ShaderPtr                   downsample;
        ShaderPtr                   anamorphicBlur;
        ShaderPtr                   anamorphicCombine;
        ShaderPtr                   upsample;
        ShaderPtr                   composite;
        ShaderPtr                   composite32f;
        SamplerPtr                  linearSampler;
        std::optional<RendererInfo> preparedInfo;
    };
} // namespace sky::aurora
