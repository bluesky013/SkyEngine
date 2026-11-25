//
// Created on 2026/11/14.
//
#pragma once

#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/renderer/PassResourceBindings.h>

namespace sky::aurora {
    class SceneEnvironmentRenderer {
    public:
        explicit SceneEnvironmentRenderer(const SceneEnvironmentQuality &value = {}) : quality(value)
        {
        }
        const SceneEnvironmentQuality &GetQuality() const
        {
            return quality;
        }
        FrameOperationResult                                   Prepare(FrameFeaturePrepareContext &context,
                                                                       ShaderFileSystem           *sources,
                                                                       IFileSystem                *products,
                                                                       bool                        physicalSky,
                                                                       bool                        authoredSpecular,
                                                                       bool                        physicalMedium,
                                                                       bool                        physicalCloud);
        std::variant<FrameError, SceneMediumLightingResources> BuildLightingResources(FrameGraphBuildContext              &context,
                                                                                      const std::optional<SceneHeightFog> &medium);
        FrameOperationResult                                   Build(FrameGraphBuildContext              &context,
                                                                     const PreparedViewData              &view,
                                                                     const SceneEnvironmentInputs        &inputs,
                                                                     const SceneViewSettings             &settings,
                                                                     const std::optional<SceneHeightFog> &medium,
                                                                     const SceneMediumLightingResources  &lighting,
                                                                     PassResourceBindings                &bindings);
        void                                                   Reset();

    private:
        enum class Program : uint32_t {
            RADIANCE,
            DIFFUSE,
            SPECULAR,
            BRDF,
            ATMOSPHERE_TRANSMITTANCE,
            CLOUD_OPTICAL_DEPTH,
            ATMOSPHERE_INCIDENT,
            CLOUD_SCATTERING,
            END
        };
        enum class Lookup : uint32_t { TRANSMITTANCE, CLOUD_OPTICAL_DEPTH, ATMOSPHERE_INCIDENT, CLOUD_SCATTERING, END };
        using LookupKey = std::array<float, 32>;
        struct CachedImage {
            LookupKey            key{};
            Image::Descriptor    descriptor;
            FramePersistentImage resource;
            uint64_t             scheduledGraph = 0;
        };
        struct CachedImageUse {
            CachedImage     *cache;
            GraphImageHandle image;
            bool             ready;
        };
        struct FrameLookup {
            LookupKey        key{};
            GraphImageHandle image;
        };
        LookupKey                                MakeLookupKey(Lookup, const SceneVolume &) const;
        uint32_t                                 SampleCount(Program) const;
        std::variant<FrameError, CachedImageUse> AcquireCachedImage(FrameGraphBuildContext &, Program, const LookupKey &, const Image::Descriptor &);
        FrameOperationResult                     PublishCachedImage(FrameGraphBuildContext &, const CachedImageUse &);
        std::variant<FrameError, GraphImageHandle>
        BuildLookup(FrameGraphBuildContext &context, const std::optional<SceneHeightFog> &medium, Lookup lookup, GraphImageHandle transmittance);
        FrameOperationResult                                                      BuildSkyEnvironment(FrameGraphBuildContext                         &context,
                                                                                                      const PreparedViewData                         &view,
                                                                                                      const SceneHeightFog                           &medium,
                                                                                                      bool                                            dynamicSky,
                                                                                                      const SceneMediumLightingResources             &lighting,
                                                                                                      std::array<std::optional<GraphImageHandle>, 3> &images);
        std::array<ShaderPtr, static_cast<uint32_t>(Program::END)>                skyProbeShaders;
        std::array<std::vector<CachedImage>, static_cast<uint32_t>(Program::END)> cachedImages;
        uint64_t                                                                  cloudLookupGraph = 0;
        std::vector<FrameLookup>                                                  cloudLookups;
        SamplerPtr                                                                environmentSampler, brdfSampler;
        SceneEnvironmentQuality                                                   quality;
    };
} // namespace sky::aurora
