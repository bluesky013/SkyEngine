//
// Created on 2026/10/20.
//

#pragma once

#include <array>
#include <aurora/pipeline/SceneBloom.h>
#include <aurora/pipeline/SceneGi.h>
#include <aurora/pipeline/SceneTsaa.h>
#include <aurora/renderer/IRenderFeature.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <core/file/FileSystem.h>
#include <core/math/Vector3.h>

namespace sky::aurora {
    class ShaderFileSystem;
    struct FramePacket;
    struct SceneEnvironmentQuality {
        static constexpr uint32_t MAX_IMAGE_DIMENSION     = 4096;
        static constexpr uint32_t MAX_INTEGRATION_SAMPLES = 4096;
        static constexpr uint32_t MAX_CACHE_ENTRIES       = 64;
        static constexpr uint32_t MAX_RESOLUTION_DIVISOR  = 16;
        Extent2D                  transmittanceExtent{256, 64};
        Extent2D                  atmosphereIncidentExtent{32, 32};
        Extent2D                  cloudOpticalDepthExtent{256, 256};
        Extent2D                  cloudScatteringExtent{64, 64};
        Extent2D                  skyExtent{128, 64};
        Extent2D                  diffuseExtent{32, 16};
        Extent2D                  brdfExtent{64, 64};
        uint32_t                  specularMipLevels         = 6;
        uint32_t                  transmittanceSamples      = 64;
        uint32_t                  atmosphereIncidentSamples = 24;
        uint32_t                  diffuseSamples            = 64;
        uint32_t                  specularSamples           = 64;
        uint32_t                  brdfSamples               = 128;
        uint32_t                  lookupCacheEntries        = 4;
        uint32_t                  brdfCacheEntries          = 1;
        bool                      cachedLighting            = true;
        SceneMediumRenderQuality  medium{.resolutionDivisor = 4};
    };
    std::optional<RendererError> ValidateSceneEnvironmentQuality(const SceneEnvironmentQuality &);
    struct SceneViewSettings {
        uint32_t           hdr                          = 0;
        float              exposure                     = 0;
        float              environmentIntensity         = 1;
        RenderExposureMode exposureMode                 = RenderExposureMode::RELATIVE_STOPS;
        uint32_t           referenceMedium              = 0;
        float              lensTransmittance            = 0.65f;
        RenderToneMapMode  toneMap                      = RenderToneMapMode::REINHARD;
        uint32_t           atmosphereMultipleScattering = 1;
        uint32_t           cloudMultipleScattering      = 1;
        Vector3            groundAlbedo{};
        uint32_t           environmentEnabled = 1;
        SceneGiSettings    gi;
        SceneTsaaSettings  tsaa;
        SceneBloomSettings bloom;
    };
    std::optional<RendererError> ValidateSceneExposure(const SceneViewSettings &settings);
    float                        SceneExposureLog2(const SceneViewSettings &settings);
    // Diffuse irradiance, roughness-prefiltered specular, then BRDF integration; all are linear 2D images.
    using SceneEnvironmentInputs = std::array<std::optional<RenderResourceKey>, 3>;
    std::vector<ShaderVariant> ScenePipelineRequests(const ShaderVariantSchema &schema);
    FrameExtensionPayload
    SceneViewInput(Name feature, ViewportId output, const SceneViewSettings &settings, const SceneEnvironmentInputs &environment = {});
    std::shared_ptr<IFrameGraphFeature> CreateSceneRenderFeature(Name                           name,
                                                                 ShaderResources                shaders,
                                                                 const SceneEnvironmentQuality &quality = {});
    std::shared_ptr<IFrameGraphFeature> CreateSceneRenderFeature(Name                              name,
                                                                 std::shared_ptr<ShaderFileSystem> sources  = {},
                                                                 FileSystemPtr                     products = {},
                                                                 const SceneEnvironmentQuality    &quality  = {});
    std::optional<RendererError> RegisterScenePass(FramePacket &, RenderFeatureId, ShaderResources shaders, const SceneEnvironmentQuality &quality = {});
    std::optional<RendererError>
    RegisterScenePass(FramePacket &, RenderFeatureId, std::shared_ptr<ShaderFileSystem> sources = {}, FileSystemPtr products = {});
    std::optional<RendererError> RegisterScenePass(
        FramePacket &, RenderFeatureId, std::shared_ptr<ShaderFileSystem> sources, FileSystemPtr products, const SceneEnvironmentQuality &quality);
} // namespace sky::aurora
