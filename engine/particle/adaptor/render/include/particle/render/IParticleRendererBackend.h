#pragma once

#include <aurora/renderer/IRenderFeature.h>
#include <aurora/shader/ShaderTechnique.h>
#include <core/math/Matrix4.h>
#include <core/math/Vector4.h>
#include <core/util/Uuid.h>
#include <particle/ParticleCompiled.h>
#include <particle/ParticleState.h>
#include <particle/ParticleTypes.h>

#include <cstdint>
#include <optional>
#include <span>

namespace sky::particle {

    // Unified renderer-agnostic simulation output binding shared by CPU upload and GPU Compute paths.
    struct ParticleRenderDataBinding {
        Uuid                                      instanceId;
        uint64_t                                  worldRevision  = 0u;
        aurora::RasterBufferRange                 stateBuffer;      // StructuredBuffer<float4> (6 float4s per ParticleState)
        aurora::RasterBufferRange                 aliveIndexBuffer; // StructuredBuffer<uint> (GPU indirection or 4B dummy)
        std::span<const ParticleState>            cpuStates;        // Non-empty for CPU emitters (used by trajectory ribbon trails)
        bool                                      useIndirection = false;
        uint32_t                                  directCount    = 0u;
        std::optional<aurora::RasterIndirectDraw> indirectDraw;
        Matrix4                                   emitterToWorld = Matrix4::Identity();
        ParticleSimSpace                          simSpace       = ParticleSimSpace::WORLD;
        uint32_t                                  subUvColumns   = 1u;
        uint32_t                                  subUvRows      = 1u;
    };

    struct ParticleDecodedRenderer {
        ParticleRendererType       type                 = ParticleRendererType::SPRITE;
        ParticleBlendMode          blend                = ParticleBlendMode::ALPHA;
        ParticleSortMode           sortMode             = ParticleSortMode::NONE;
        bool                       lit                  = false;
        bool                       soft                 = false;
        uint32_t                   textureResourceIndex = UINT32_MAX;
        std::span<const Vector4>   paramBlock;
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
