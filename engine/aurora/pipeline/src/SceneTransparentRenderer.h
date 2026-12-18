#pragma once

#include <aurora/renderer/IRenderFeature.h>
#include <optional>
#include <span>
#include <variant>

namespace sky::aurora {
    struct ShaderResources;

    namespace shared {
        struct TransparentPassParams;
    } // namespace shared

    class SceneTransparentRenderer {
    public:
        void PrepareSceneCopy(FrameFeaturePrepareContext &context, const ShaderResources &shaders);
        std::variant<FrameError, GraphImageHandle>
                                               CopySceneColor(FrameGraphBuildContext &context, GraphImageHandle source, Extent2D extent, PixelFormat sourceFormat);
        std::variant<FrameError, SamplerPtr>   EnsureColorSampler(FrameGraphBuildContext &context);
        void                                   Reset();

        static void                 SortDrawsBackToFront(std::span<ResolvedRasterDraw> draws, const Vector3 &cameraPosition);
        static FrameOperationResult BuildPassParams(const FrameRenderTarget       &target,
                                                    const PreparedViewData        &view,
                                                    API                            backend,
                                                    bool                           reverseDepth,
                                                    shared::TransparentPassParams &out);

    private:
        ShaderPtr                   sceneCopyShader;
        std::optional<FrameError>   sceneCopyError;
        SamplerPtr                  colorSampler;
        std::optional<RendererInfo> preparedInfo;
    };
} // namespace sky::aurora
