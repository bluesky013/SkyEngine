//
// Created on 2026/12/15.
//

#pragma once

#include <aurora/pipeline/SceneDecal.h>
#include <aurora/renderer/IRenderFeature.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <span>
#include <variant>
#include <vector>

namespace sky::aurora {

    bool                                        IsSceneDecalInput(const FrameExtensionPayload &input);
    std::optional<RendererError>                ValidateSceneDecalInput(const FrameExtensionPayload &input);
    std::variant<FrameError, std::vector<SceneDecalDesc>>
    ReadSceneDecalInput(const FrameGraphBuildContext &context, Name feature, ViewportId output);

    class SceneDecalRenderer {
    public:
        FrameOperationResult Prepare(FrameFeaturePrepareContext &context, const ShaderResources &shaders);
        FrameOperationResult Render(FrameGraphBuildContext         &context,
                                    GraphImageHandle                colorTarget,
                                    GraphImageHandle                sceneDepth,
                                    Extent2D                        extent,
                                    const Matrix4                  &viewProjection,
                                    RenderDepthMode                 depthMode,
                                    std::span<const SceneDecalDesc> decals);
        void                 Reset();

    private:
        ShaderPtr decalShader;
    };

} // namespace sky::aurora
