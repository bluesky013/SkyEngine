#pragma once

#include <particle/render/IParticleRendererBackend.h>

#include <deque>
#include <unordered_map>
#include <vector>

namespace sky::particle {

    // Pluggable curved 3D trail ribbon renderer backend consuming ParticleRenderDataBinding via ParticleRibbonRender.slang.
    class RibbonRendererBackend final : public IParticleRendererBackend {
    public:
        ParticleRendererType         GetType() const noexcept override { return ParticleRendererType::RIBBON; }
        aurora::FrameOperationResult Prepare(aurora::FrameFeaturePrepareContext &context,
                                             const aurora::ShaderResources      &files,
                                             bool                                needReactive) override;
        aurora::FrameOperationResult EncodeDraw(aurora::FrameGraphBuildContext        &context,
                                                const aurora::SceneRenderStageContext &stage,
                                                const aurora::FrameExtensionPayload   &payload,
                                                const ParticleRenderDataBinding       &binding,
                                                const ParticleDecodedRenderer         &renderer,
                                                aurora::FrameRasterPass               &colorPass,
                                                aurora::FrameRasterPass               &reactivePass) override;
        void                         OnRetired() override;

    private:
        struct TrailPoint {
            Vector3 position{0.f, 0.f, 0.f};
            Color   color{1.f, 1.f, 1.f, 1.f};
            float   size = 0.1f;
        };

        struct TrailTrack {
            std::deque<TrailPoint> points;
            float                  lastAge     = 0.f;
            bool                   seenThisRev = false;
        };

        struct TrailKey {
            Uuid     instanceId;
            uint32_t rendererIndex = 0u;
            bool     operator==(const TrailKey &) const = default;
        };

        struct TrailKeyHash {
            size_t operator()(const TrailKey &k) const noexcept
            {
                return std::hash<Uuid>{}(k.instanceId) ^ (static_cast<size_t>(k.rendererIndex) * 2654435761u);
            }
        };

        struct EmitterTrailState {
            uint64_t                                 lastRevision  = UINT64_MAX;
            uint64_t                                 lastSeenFrame = 0u;
            std::unordered_map<uint32_t, TrailTrack> tracks;
        };

        aurora::ShaderPtr                                             ribbonShader;
        aurora::ShaderPtr                                             reactiveShader;
        aurora::SamplerPtr                                            ribbonSampler;
        aurora::SamplerPtr                                            ribbonRepeatUSampler;
        aurora::API                                                   shaderBackend = aurora::API::DEFAULT;
        uint64_t                                                      shaderEpoch   = 0u;
        uint64_t                                                      frameCounter  = 0u;
        std::unordered_map<TrailKey, EmitterTrailState, TrailKeyHash> emitterTrails;
        std::vector<Vector4>                                          segmentScratch;
    };

} // namespace sky::particle
