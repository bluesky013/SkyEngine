#pragma once

#include <aurora/renderer/IRenderFeature.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <core/util/Uuid.h>
#include <particle/render/IParticleRendererBackend.h>
#include <particle/render/ParticleRenderPayload.h>

#include <array>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <variant>
#include <vector>

namespace sky::particle {

    // Aurora RDG GPU Compute particle simulator (InitFreeList / Spawn / PrepareSim / Simulate / BuildDraw).
    // Owns persistent per-instance GPU buffers and per-programHash immutable op/param/LUT caches.
    class GpuParticleSimulator {
    public:
        aurora::FrameOperationResult Prepare(aurora::FrameFeaturePrepareContext     &context,
                                             const aurora::ShaderResources          &files,
                                             std::span<const DecodedGpuEmitterRecord> gpuRecords);

        std::variant<aurora::FrameError, ParticleRenderDataBinding>
        SimulateAndBind(aurora::FrameGraphBuildContext &context, const DecodedGpuEmitterRecord &record);

        void OnRetired();

    private:
        struct ProgramGpuCache {
            aurora::BufferPtr      opStreamBuf;
            aurora::BufferPtr      paramArenaBuf;
            aurora::BufferPtr      lutAtlasBuf;
            uint64_t               opStreamBytes   = 0u;
            uint64_t               paramArenaBytes = 0u;
            uint64_t               lutAtlasBytes   = 0u;
            std::vector<std::byte> pendingOpStream;
            std::vector<std::byte> pendingParamArena;
            std::vector<std::byte> pendingLutAtlas;
            bool                   uploaded = false;
        };

        struct InstanceGpuBuffers {
            aurora::BufferPtr              stateBuf;
            aurora::BufferPtr              freeListBuf;
            std::array<aurora::BufferPtr, 2> aliveBuf;
            aurora::BufferPtr              counterBuf;
            aurora::BufferPtr              indirectArgsBuf;
            uint32_t                       capacity                 = 0u;
            uint32_t                       pingPong                 = 0u;
            uint64_t                       lastSimulatedRevision    = 0u;
            uint64_t                       lastSeenFrame            = 0u;
            bool                           initialized              = false;
        };

        aurora::FrameOperationResult EnsureShaders(aurora::FrameFeaturePrepareContext &context, const aurora::ShaderResources &files);
        aurora::FrameOperationResult EnsureProgramCache(aurora::FrameFeaturePrepareContext &context, const DecodedGpuEmitterRecord &rec);
        aurora::FrameOperationResult EnsureInstanceBuffers(aurora::FrameFeaturePrepareContext &context, const DecodedGpuEmitterRecord &rec);

        aurora::ShaderPtr initFreeListShader;
        aurora::ShaderPtr spawnShader;
        aurora::ShaderPtr prepareSimShader;
        aurora::ShaderPtr simulateShader;
        aurora::ShaderPtr buildDrawShader;
        aurora::API       shaderBackend = aurora::API::DEFAULT;
        uint64_t          shaderEpoch   = 0u;
        uint64_t          frameCounter  = 0u;

        std::unordered_map<uint64_t, ProgramGpuCache>  programCaches;
        std::unordered_map<Uuid, InstanceGpuBuffers>   instances;
    };

} // namespace sky::particle
