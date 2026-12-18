//
// Created on 2026/12/15.
//

#pragma once

#include <aurora/pipeline/SceneOcclusionCuller.h>
#include <aurora/pipeline/ScenePostProcess.h>
#include <aurora/renderer/IRenderFeature.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <variant>

namespace sky::aurora {

    bool                                        IsScenePostProcessInput(const FrameExtensionPayload &input);
    std::optional<RendererError>                ValidateScenePostProcessInput(const FrameExtensionPayload &input);
    std::variant<FrameError, ScenePostProcessSettings>
    ReadScenePostProcessInput(const FrameGraphBuildContext &context, Name feature, ViewportId output);

    class ScenePostProcessRenderer {
    public:
        struct Requirements {
            bool gtao = false;
            bool ssr  = false;
        };

        FrameOperationResult Prepare(FrameFeaturePrepareContext &context, const ShaderResources &shaders, const Requirements &req);

        // Executes enabled GTAO -> Hi-Z SSR passes on `colorTarget`, returning the updated HDR image handle.
        std::variant<FrameError, GraphImageHandle> Render(FrameGraphBuildContext         &context,
                                                          GraphImageHandle                colorTarget,
                                                          GraphImageHandle                sceneDepth,
                                                          Extent2D                        extent,
                                                          PixelFormat                     hdrFormat,
                                                          const Matrix4                  &viewProjection,
                                                          const Matrix4                  &projection,
                                                          const Vector3                  &cameraPosition,
                                                          RenderDepthMode                 depthMode,
                                                          const ScenePostProcessSettings &settings);

        void Reset();

    private:
        SceneOcclusionCuller occlusionCuller;
        ShaderPtr            gtaoShader;
        ShaderPtr            gtaoCompositeShader;
        ShaderPtr            ssrShader;
        SamplerPtr           nearestClampSampler;
    };

} // namespace sky::aurora
