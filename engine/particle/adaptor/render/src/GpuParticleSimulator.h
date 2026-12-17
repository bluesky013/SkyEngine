#pragma once

#include <aurora/renderer/IRenderFeature.h>
#include <core/util/Uuid.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace sky::aurora {
    struct ShaderResources;
}

namespace sky::particle {

    struct DecodedGpuEmitterRecord;
    struct ParticleRenderDataBinding;

    // Global GPU Pool & Wave-Batched Compute particle simulator.
    // All active GPU emitters share persistent global pool buffers and execute in O(waves) batched compute dispatches.
    class GpuParticleSimulator {
    public:
        aurora::FrameOperationResult Prepare(aurora::FrameFeaturePrepareContext      &context,
                                             const aurora::ShaderResources           &files,
                                             std::span<const DecodedGpuEmitterRecord> gpuRecords);

        aurora::FrameOperationResult SimulateAndBindBatch(aurora::FrameGraphBuildContext          &context,
                                                          std::span<const DecodedGpuEmitterRecord> records,
                                                          std::vector<ParticleRenderDataBinding>  &outBindings);

        void OnRetired();

    private:
        // First-fit coalescing range allocator in element units.
        class RangeAllocator {
        public:
            struct Block {
                uint32_t offset = 0u;
                uint32_t count  = 0u;
            };

            void                    Reset(uint32_t totalCapacity = 0u);
            void                    GrowTo(uint32_t newTotalCapacity);
            std::optional<uint32_t> Allocate(uint32_t count);
            void                    Free(uint32_t offset, uint32_t count);
            uint32_t                Capacity() const noexcept { return totalCap; }

        private:
            uint32_t           totalCap = 0u;
            std::vector<Block> freeBlocks;
        };

        // Per-buffer persistent pool tracking initialization and pending growth migration independently.
        struct PooledBuffer {
            aurora::BufferPtr         buf;
            uint64_t                  bytes         = 0u;
            bool                      initialized   = false;
            aurora::BufferPtr         migrateSrc;
            uint64_t                  migrateBytes  = 0u;
            uint64_t                  cachedGraphId = 0u;
            aurora::GraphBufferHandle handle;

            void Reset()
            {
                buf           = nullptr;
                bytes         = 0u;
                initialized   = false;
                migrateSrc    = nullptr;
                migrateBytes  = 0u;
                cachedGraphId = 0u;
                handle        = {};
            }
        };

        struct ScratchBuffer {
            aurora::BufferPtr         buf;
            uint64_t                  bytes         = 0u;
            uint64_t                  cachedGraphId = 0u;
            aurora::GraphBufferHandle handle;

            void Reset()
            {
                buf           = nullptr;
                bytes         = 0u;
                cachedGraphId = 0u;
                handle        = {};
            }
        };

        struct ProgramAtlasEntry {
            uint32_t opOffset     = 0u;
            uint32_t opBytes      = 0u;
            uint32_t paramOffset  = 0u;
            uint32_t paramBytes   = 0u;
            uint32_t lutRowOffset = 0u;
            uint32_t lutRowBytes  = 0u;
            uint32_t lutBytes     = 0u;
        };

        struct RibbonSlotAlloc {
            uint32_t maxPoints     = 0u;
            uint32_t metaBase      = 0u;
            uint32_t metaCount     = 0u;
            uint32_t pointsBase    = 0u;
            uint32_t pointsCount   = 0u;
            uint32_t segmentsBase  = 0u;
            uint32_t segmentsCount = 0u;
            uint32_t drawArgsSlot  = UINT32_MAX;
            bool     initialized   = false;
            uint64_t builtGraphId  = 0u;
        };

        struct MeshSlotAlloc {
            uint32_t drawArgsSlot = UINT32_MAX;
            uint32_t vertexCount  = 0u;
            bool     dirty        = true;
        };

        struct InstancePoolAlloc {
            uint32_t                     capacity             = 0u;
            uint32_t                     particleBase         = 0u;
            uint32_t                     particleAlignedCount = 0u;
            uint32_t                     slotId               = UINT32_MAX;
            uint32_t                     eventSlice           = UINT32_MAX;
            uint64_t                     programHash          = 0u;
            uint32_t                     pingPong             = 0u;
            std::optional<uint64_t>      lastSimulatedRevision;
            uint64_t                     lastSimulatedGraphId = 0u;
            uint64_t                     lastResetGraphId     = 0u;
            uint64_t                     lastSeenFrame        = 0u;
            bool                         initialized          = false;
            std::vector<RibbonSlotAlloc> ribbonSlots;
            std::vector<MeshSlotAlloc>   meshSlots;
        };

        static void                  CommitReplacedBuffer(PooledBuffer &pb, aurora::BufferPtr newBuf, uint64_t newBytes, uint64_t oldValidBytes);
        aurora::FrameOperationResult EnsureShaders(aurora::FrameFeaturePrepareContext &context, const aurora::ShaderResources &files);
        aurora::FrameOperationResult EnsureMainPools(aurora::FrameFeaturePrepareContext &context,
                                                     uint32_t                            minParticles,
                                                     uint32_t                            minSlots,
                                                     uint32_t                            minEventSlices,
                                                     uint32_t                            minWaveGroups = 0u);
        aurora::FrameOperationResult EnsureRibbonPools(aurora::FrameFeaturePrepareContext &context,
                                                       uint32_t                            minMeta,
                                                       uint32_t                            minPoints,
                                                       uint32_t                            minSegments,
                                                       uint32_t                            minDrawSlots);
        aurora::FrameOperationResult EnsureMeshIndirectPool(aurora::FrameFeaturePrepareContext &context, uint32_t minDrawSlots);
        aurora::FrameOperationResult EnsureProgramEntry(aurora::FrameFeaturePrepareContext &context, const DecodedGpuEmitterRecord &rec);
        void                         CompactProgramAtlasIfNeeded();
        aurora::FrameOperationResult EnsureInstanceAlloc(aurora::FrameFeaturePrepareContext &context, const DecodedGpuEmitterRecord &rec);
        void                         ReleaseInstanceAlloc(InstancePoolAlloc &inst);
        void                         ReleaseRibbonSlot(RibbonSlotAlloc &slot);
        void                         ReleaseMeshSlot(MeshSlotAlloc &slot);

        // Compiled compute shaders (batched global-pool entry points).
        aurora::ShaderPtr zeroBufferShader;
        aurora::ShaderPtr initFreeListShader;
        aurora::ShaderPtr beginStepShader;
        aurora::ShaderPtr prepareSimShader;
        aurora::ShaderPtr buildDrawShader;
        aurora::ShaderPtr buildMeshDrawShader;
        aurora::ShaderPtr prepareEventSpawnShader;
        aurora::ShaderPtr spawnShader;
        aurora::ShaderPtr spawnFromEventsShader;
        aurora::ShaderPtr simulateShader;
        aurora::ShaderPtr clearTrailsShader;
        aurora::ShaderPtr prepareRibbonShader;
        aurora::ShaderPtr updateAndBuildRibbonShader;

        // Global persistent particle pools.
        RangeAllocator               particleAlloc;
        RangeAllocator               slotAlloc;
        RangeAllocator               eventSliceAlloc;
        PooledBuffer                 statePoolBuf;
        PooledBuffer                 freePoolBuf;
        std::array<PooledBuffer, 2>  alivePoolBuf;
        PooledBuffer                 counterPoolBuf;
        PooledBuffer                 indirectPoolBuf;
        PooledBuffer                 eventPoolBuf;
        ScratchBuffer                waveDispatchArgsBuf;
        ScratchBuffer                waveGroupMapBuf;
        uint32_t                     waveGroupMapCap = 0u;

        // Global persistent mesh indirect draw-argument pool (allocated on demand).
        RangeAllocator meshDrawSlotAlloc;
        PooledBuffer   meshIndirectPoolBuf;

        // Global persistent ribbon pools (allocated on demand).
        RangeAllocator ribbonMetaAlloc;
        RangeAllocator ribbonPointsAlloc;
        RangeAllocator ribbonSegmentsAlloc;
        RangeAllocator ribbonDrawSlotAlloc;
        PooledBuffer   ribbonMetaPoolBuf;
        PooledBuffer   ribbonPointsPoolBuf;
        PooledBuffer   ribbonSegmentsPoolBuf;
        PooledBuffer   ribbonDrawArgsPoolBuf;
        ScratchBuffer  ribbonDispatchArgsBuf;
        ScratchBuffer  ribbonGroupMapBuf;
        uint32_t       ribbonGroupMapCap = 0u;

        // Global persistent program atlas (opStream / paramArena / lutAtlas).
        std::unordered_map<uint64_t, ProgramAtlasEntry> programAtlas;
        std::vector<std::byte>                          opAtlasCpu;
        std::vector<std::byte>                          paramAtlasCpu;
        std::vector<std::byte>                          lutAtlasCpu;
        aurora::BufferPtr                               opAtlasBuf;
        aurora::BufferPtr                               paramAtlasBuf;
        aurora::BufferPtr                               lutAtlasBuf;
        uint64_t                                        opAtlasBufCap        = 0u;
        uint64_t                                        paramAtlasBufCap     = 0u;
        uint64_t                                        lutAtlasBufCap       = 0u;
        uint64_t                                        opAtlasUploaded      = 0u;
        uint64_t                                        paramAtlasUploaded   = 0u;
        uint64_t                                        lutAtlasUploaded     = 0u;
        bool                                            programAtlasDirty    = false;
        uint64_t                                        programCachedGraphId = 0u;
        aurora::GraphBufferHandle                       hOpAtlas;
        aurora::GraphBufferHandle                       hParamAtlas;
        aurora::GraphBufferHandle                       hLutAtlas;

        aurora::API                                 shaderBackend = aurora::API::DEFAULT;
        uint64_t                                    shaderEpoch   = 0u;
        uint64_t                                    frameCounter  = 0u;
        std::unordered_map<Uuid, InstancePoolAlloc> instances;
    };

} // namespace sky::particle
