#pragma once

#include <particle/render/IParticleRendererBackend.h>

#include <array>
#include <cstdint>
#include <vector>

namespace sky::particle {

    // Instanced 3D mesh particle renderer consuming ParticleRenderDataBinding via ParticleMeshRender.slang.
    class MeshRendererBackend final : public IParticleRendererBackend {
    public:
        ParticleRendererType         GetType() const noexcept override { return ParticleRendererType::MESH; }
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
        struct PrimitiveBuffer {
            aurora::BufferPtr         buffer;
            std::vector<Vector4>      cpuVertices;
            uint32_t                  vertexCount   = 0u;
            bool                      uploaded      = false;
            uint64_t                  cachedGraphId = 0u;
            aurora::GraphBufferHandle cachedHandle;
        };

        aurora::ShaderPtr                                                                     meshShader;
        aurora::ShaderPtr                                                                     reactiveShader;
        aurora::SamplerPtr                                                                    meshSampler;
        std::array<PrimitiveBuffer, static_cast<size_t>(ParticleMeshPrimitive::END)>          primitives;
        aurora::API                                                                           shaderBackend = aurora::API::DEFAULT;
        uint64_t                                                                              shaderEpoch   = 0u;
    };

} // namespace sky::particle
