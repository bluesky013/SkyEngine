#pragma once

#include <particle/render/IParticleRendererBackend.h>

namespace sky::particle {

    // Unified sprite renderer consuming ParticleRenderDataBinding (StructuredBuffer<ParticleState>) for both CPU and GPU emitters.
    class SpriteRendererBackend final : public IParticleRendererBackend {
    public:
        ParticleRendererType         GetType() const noexcept override { return ParticleRendererType::SPRITE; }
        aurora::FrameOperationResult Prepare(aurora::FrameFeaturePrepareContext &context,
                                             const aurora::ShaderResources      &files,
                                             bool                                needReactive) override;
        aurora::FrameOperationResult EncodeDraw(aurora::FrameGraphBuildContext           &context,
                                                const aurora::SceneRenderStageContext    &stage,
                                                const aurora::FrameExtensionPayload      &payload,
                                                const ParticleRenderDataBinding          &binding,
                                                const ParticleDecodedRenderer            &renderer,
                                                aurora::FrameRasterPass                  &colorPass,
                                                aurora::FrameRasterPass                  &reactivePass) override;
        void                         OnRetired() override;

    private:
        aurora::ShaderPtr  spriteShader;
        aurora::ShaderPtr  reactiveShader;
        aurora::SamplerPtr spriteSampler;
        aurora::SamplerPtr depthSampler;
        aurora::API        shaderBackend = aurora::API::DEFAULT;
        uint64_t           shaderEpoch   = 0u;
    };

} // namespace sky::particle
