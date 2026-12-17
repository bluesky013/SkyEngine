#pragma once

#include <aurora/renderer/IRenderFeature.h>
#include <core/math/Matrix4.h>
#include <core/util/Uuid.h>
#include <particle/ParticleState.h>
#include <particle/ParticleTypes.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace sky::aurora {
    struct ShaderResources;
}

namespace sky::particle {

    struct ParticleGpuRibbonDraw {
        aurora::RasterBufferRange  segments;
        aurora::RasterIndirectDraw indirectDraw;
    };

    // Unified renderer-agnostic simulation output binding shared by CPU upload and GPU Compute paths.
    struct ParticleRenderDataBinding {
        Uuid                                                   instanceId;
        uint64_t                                               worldRevision  = 0u;
        float                                                  elapsedTime    = 0.f;
        uint32_t                                               capacity       = 0u;
        aurora::RasterBufferRange                              stateBuffer;      // StructuredBuffer<float4> (6 float4s per ParticleState)
        aurora::RasterBufferRange                              aliveIndexBuffer; // StructuredBuffer<uint> (GPU indirection or 4B dummy)
        std::span<const ParticleState>                         cpuStates;        // Non-empty for CPU emitters
        bool                                                   useIndirection = false;
        uint32_t                                               directCount    = 0u;
        std::optional<aurora::RasterIndirectDraw>              indirectDraw;
        std::vector<std::optional<ParticleGpuRibbonDraw>>      gpuRibbonDraws;       // Indexed parallel to emitter renderers
        std::vector<std::optional<aurora::RasterIndirectDraw>> gpuMeshIndirectDraws; // Indexed parallel to emitter renderers
        Matrix4                                                emitterToWorld = Matrix4::Identity();
        ParticleSimSpace                                       simSpace       = ParticleSimSpace::WORLD;
        uint32_t                                               subUvColumns   = 1u;
        uint32_t                                               subUvRows      = 1u;
    };

    struct ParticleDecodedRenderer {
        uint32_t                   rendererIndex        = 0u;
        ParticleRendererType       type                 = ParticleRendererType::SPRITE;
        ParticleBlendMode          blend                = ParticleBlendMode::ALPHA;
        uint32_t                   textureResourceIndex = UINT32_MAX;
        std::span<const std::byte> paramBlockBytes;
        std::span<const std::byte> meshVertexBytes; // Non-empty for ASSET mesh renderers (2 float4s/vertex)
    };

    // Pluggable per-renderer-type backend (Sprite / Mesh / Ribbon) completely decoupled from CPU/GPU simulation.
    class IParticleRendererBackend {
    public:
        virtual ~IParticleRendererBackend() = default;

        virtual ParticleRendererType         GetType() const noexcept                                    = 0;
        virtual aurora::FrameOperationResult Prepare(aurora::FrameFeaturePrepareContext &context,
                                                     const aurora::ShaderResources      &files,
                                                     bool                                needReactive)   = 0;
        virtual aurora::FrameOperationResult EncodeDraw(aurora::FrameGraphBuildContext           &context,
                                                        const aurora::SceneRenderStageContext    &stage,
                                                        const aurora::FrameExtensionPayload      &payload,
                                                        const ParticleRenderDataBinding          &binding,
                                                        const ParticleDecodedRenderer            &renderer,
                                                        aurora::FrameRasterPass                  &colorPass,
                                                        aurora::FrameRasterPass                  &reactivePass) = 0;
        virtual void                         OnRetired()                                                 = 0;
    };

} // namespace sky::particle
