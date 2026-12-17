#include "GpuParticleSimulator.h"

#include "ParticleMeshPrimitives.h"
#include <aurora/shader/ShaderFileSystem.h>
#include <aurora/shader/ShaderTechnique.h>
#include <particle/ParticleState.h>
#include <particle/render/IParticleRendererBackend.h>
#include <particle/render/ParticleRenderPayload.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <variant>

namespace sky::particle {
    namespace {
        constexpr uint32_t kWorkgroupSize         = 64u;
        constexpr uint32_t kParticleAlign         = 64u; // 64 * 96B = 6144B and 64 * 4B = 256B (256B-aligned across Metal/Vulkan/DX12)
        constexpr uint32_t kRibbonSegmentAlign    = 64u; // 64 * 96B = 6144B (256B-aligned)
        constexpr uint32_t kCounterStrideUints    = 8u;  // 32B per emitter slot
        constexpr uint32_t kIndirectStrideUints   = 16u; // 64B per emitter slot (+4 sprite draw)
        constexpr uint64_t kIndirectStrideBytes   = static_cast<uint64_t>(kIndirectStrideUints) * sizeof(uint32_t);
        constexpr uint64_t kSingleIndirectBytes   = 16u;
        constexpr uint64_t kMeshDrawSlotBytes     = 16u;
        constexpr uint64_t kRibbonDrawSlotBytes   = 16u;
        constexpr uint64_t kEventBytes            = sizeof(GpuParticleEvent);
        constexpr uint64_t kEventSliceBytes       = static_cast<uint64_t>(MAX_PARTICLE_EVENTS_PER_FRAME) * kEventBytes;
        constexpr uint32_t kInitialParticlePool   = 65536u;
        constexpr uint32_t kInitialSlotPool       = 256u;
        constexpr uint32_t kInitialEventSlices    = 8u;
        constexpr uint32_t kInitialGroupMapCap    = 16384u;
        constexpr uint32_t kInitialMeshDrawCap    = 64u;
        constexpr uint32_t kInitialRibbonMetaCap  = 8192u;
        constexpr uint32_t kInitialRibbonPtsCap   = 131072u;
        constexpr uint32_t kInitialRibbonSegsCap  = 131072u;
        constexpr uint32_t kInitialRibbonDrawCap  = 64u;
        constexpr uint32_t kInitialRibbonGroupCap = 4096u;
        constexpr uint64_t kMaxSubLinkWorkPerRule = 262144u;

        // Matches BatchDispatchParams in ParticleCommon.slangh (16B).
        struct alignas(16) GpuBatchDispatchParams {
            uint32_t count     = 0u;
            uint32_t flags     = 0u;
            uint32_t maxGroups = 0u;
            uint32_t extra     = 0u;
        };
        static_assert(sizeof(GpuBatchDispatchParams) == 16u);

        // Matches BatchEmitterDesc in ParticleCommon.slangh (288B).
        struct alignas(16) GpuBatchEmitterDesc {
            GpuEmitterFrameHeader frame;
            uint32_t              pool0[4]{}; // stateBase, indexBase, counterBase, indirectBase
            uint32_t              pool1[4]{}; // opBase, paramBase, lutRowBase, dynBase
            uint32_t              pool2[4]{}; // eventBase, pingPong, reservedMeshVerts, flags
            uint32_t              pool3[4]{}; // reserved
        };
        static_assert(sizeof(GpuBatchEmitterDesc) == 288u);

        // Matches BatchSubEmitterLink in ParticleCommon.slangh (64B).
        struct alignas(16) GpuBatchSubEmitterLink {
            GpuSubEmitterSpawnHeader rule;
            uint32_t                 routing[4]{}; // targetEmitterIdx, srcCounterBase, srcEventBase, useGpuSourceCount
            uint32_t                 extra[4]{};   // cpuEventOffset, maxWork (0 = unlimited up to maxGroups), reserved0, reserved1
        };
        static_assert(sizeof(GpuBatchSubEmitterLink) == 64u);

        // Matches BatchRibbonDesc in ParticleCommon.slangh (144B).
        struct alignas(16) GpuBatchRibbonDesc {
            Matrix4  emitterToWorld = Matrix4::Identity();
            Vector4  cfg0{0.05f, 1e-4f, 0.f, 0.f};
            Vector4  cfg1{0.f, 1.f, 0.f, 1.f};
            uint32_t counts[4]{};     // capacity, maxPoints, isLocal, updateTrails
            uint32_t pool[4]{};       // stateBase, indexBase, counterBase, pingPong
            uint32_t ribbonPool[4]{}; // metaBase, pointsBase, segmentsBase, drawArgsSlot
        };
        static_assert(sizeof(GpuBatchRibbonDesc) == 144u);

        struct alignas(16) GpuGroupTask {
            uint32_t x = 0u;
            uint32_t y = 0u;
            uint32_t z = 0u;
            uint32_t w = 0u;
        };
        static_assert(sizeof(GpuGroupTask) == 16u);

        uint32_t AlignUp(uint32_t value, uint32_t alignment) noexcept
        {
            return (value + alignment - 1u) & ~(alignment - 1u);
        }

        uint32_t NextGrowth(uint32_t current, uint32_t needed, uint32_t initial) noexcept
        {
            uint32_t cap = std::max(current, initial);
            while (cap < needed)
                cap = cap > (UINT32_MAX / 2u) ? needed : (cap * 2u);
            return cap;
        }

        aurora::Buffer::Descriptor MakeGpuStorageDesc(uint64_t size, aurora::BufferUsageFlags extra = {}) noexcept
        {
            aurora::Buffer::Descriptor desc;
            desc.size   = std::max<uint64_t>(size, 16u);
            desc.memory = aurora::MemoryType::GPU_ONLY;
            desc.usage  = aurora::BufferUsageFlagBit::STORAGE | aurora::BufferUsageFlagBit::TRANSFER_SRC | aurora::BufferUsageFlagBit::TRANSFER_DST | extra;
            return desc;
        }

        std::variant<aurora::FrameError, aurora::ShaderPtr> CompileCompute(aurora::FrameFeaturePrepareContext &context,
                                                                           const aurora::ShaderResources      &files,
                                                                           aurora::API                         backend,
                                                                           const char                         *relPath,
                                                                           const char                         *entry)
        {
            aurora::ShaderTechnique tech;
            tech.compute        = {.relativePath = relPath, .entry = entry};
            const auto compiled = aurora::CompileShaderTechnique(files, backend, tech);
            if (const auto *err = std::get_if<aurora::RendererError>(&compiled))
                return aurora::FrameError{aurora::FrameErrorCode::COMPILE_FAILED, err->message};
            return context.CreateShader(std::get<aurora::RenderTechniqueData>(compiled));
        }

        aurora::FrameOperationResult UploadIntoPersistent(aurora::FrameGraphBuildContext &context,
                                                          aurora::GraphBufferHandle       dst,
                                                          std::span<const std::byte>      srcBytes)
        {
            static constexpr std::array<std::byte, 64> kZero64{};
            const auto                                 span = srcBytes.empty() ? std::span<const std::byte>{kZero64.data(), 16u} : srcBytes;
            const auto                                 up   = context.Upload(span, aurora::BufferUsageFlagBit::STORAGE);
            if (const auto *err = std::get_if<aurora::FrameError>(&up))
                return *err;
            const auto &range = std::get<aurora::RasterBufferRange>(up);
            return context.Copy(aurora::BufferCopyPass{range.buffer, dst, range.offset, 0u, range.size, true, "particle.gpu.atlas_upload"});
        }

        uint32_t RibbonMaxPointsFromRenderer(const ParticleDecodedRenderer &r) noexcept
        {
            GpuRibbonRenderParams cfg;
            if (!r.paramBlockBytes.empty())
                (void)ReadGpuParamBlock(r.paramBlockBytes, 0u, cfg);
            const float    rawTess = std::isfinite(cfg.widthTessFace.y) ? std::clamp(cfg.widthTessFace.y, 1.f, 32.f) : 1.f;
            const uint32_t tess    = std::clamp(static_cast<uint32_t>(rawTess + 0.5f), 1u, 32u);
            return std::clamp(tess * 4u + 4u, 8u, 32u);
        }

        uint32_t MeshVertexCountFromRenderer(const ParticleDecodedRenderer &r) noexcept
        {
            constexpr size_t kTriBytes  = 6u * sizeof(Vector4);
            constexpr size_t kVertBytes = 2u * sizeof(Vector4);
            if (!r.meshVertexBytes.empty() && (r.meshVertexBytes.size() % kTriBytes) == 0u)
                return static_cast<uint32_t>(r.meshVertexBytes.size() / kVertBytes);
            GpuMeshRenderParams cfg;
            if (!r.paramBlockBytes.empty())
                (void)ReadGpuParamBlock(r.paramBlockBytes, 0u, cfg);
            const float    maxPrimF = static_cast<float>(static_cast<uint32_t>(ParticleMeshPrimitive::END) - 1u);
            const float    rawPrim  = std::isfinite(cfg.flags.x) ? std::clamp(cfg.flags.x, 0.f, maxPrimF) : 0.f;
            const uint32_t primRaw  = static_cast<uint32_t>(rawPrim + 0.5f);
            const auto     prim     = (primRaw < static_cast<uint32_t>(ParticleMeshPrimitive::END) &&
                                       static_cast<ParticleMeshPrimitive>(primRaw) != ParticleMeshPrimitive::ASSET)
                                          ? static_cast<ParticleMeshPrimitive>(primRaw)
                                          : ParticleMeshPrimitive::CUBE;
            return GetPrimitiveMeshVertexCount(prim);
        }
    } // namespace

    void GpuParticleSimulator::RangeAllocator::Reset(uint32_t totalCapacity)
    {
        totalCap = totalCapacity;
        freeBlocks.clear();
        if (totalCapacity > 0u)
            freeBlocks.push_back({0u, totalCapacity});
    }

    void GpuParticleSimulator::RangeAllocator::GrowTo(uint32_t newTotalCapacity)
    {
        if (newTotalCapacity <= totalCap)
            return;
        const uint32_t added = newTotalCapacity - totalCap;
        Free(totalCap, added);
        totalCap = newTotalCapacity;
    }

    std::optional<uint32_t> GpuParticleSimulator::RangeAllocator::Allocate(uint32_t count)
    {
        if (count == 0u)
            return 0u;
        for (size_t i = 0u; i < freeBlocks.size(); ++i) {
            if (freeBlocks[i].count >= count) {
                const uint32_t off = freeBlocks[i].offset;
                freeBlocks[i].offset += count;
                freeBlocks[i].count -= count;
                if (freeBlocks[i].count == 0u)
                    freeBlocks.erase(freeBlocks.begin() + static_cast<ptrdiff_t>(i));
                return off;
            }
        }
        return std::nullopt;
    }

    void GpuParticleSimulator::RangeAllocator::Free(uint32_t offset, uint32_t count)
    {
        if (count == 0u)
            return;
        auto it = std::lower_bound(freeBlocks.begin(), freeBlocks.end(), offset, [](const Block &b, uint32_t off) { return b.offset < off; });
        it      = freeBlocks.insert(it, {offset, count});
        if (it != freeBlocks.begin()) {
            const auto prev = std::prev(it);
            if (prev->offset + prev->count == it->offset) {
                prev->count += it->count;
                it = freeBlocks.erase(it);
                it = prev;
            }
        }
        const auto next = std::next(it);
        if (next != freeBlocks.end() && it->offset + it->count == next->offset) {
            it->count += next->count;
            freeBlocks.erase(next);
        }
    }

    void GpuParticleSimulator::CommitReplacedBuffer(PooledBuffer &pb, aurora::BufferPtr newBuf, uint64_t newBytes, uint64_t oldValidBytes)
    {
        // Preserve original migrateSrc if the pool grows twice before SimulateAndBindBatch consumes the copy.
        if (pb.initialized && pb.buf && oldValidBytes > 0u) {
            pb.migrateSrc   = std::move(pb.buf);
            pb.migrateBytes = std::min(oldValidBytes, pb.bytes);
        }
        pb.buf           = std::move(newBuf);
        pb.bytes         = std::max<uint64_t>(newBytes, 16u);
        pb.initialized   = false;
        pb.cachedGraphId = 0u;
        pb.handle        = {};
    }

    aurora::FrameOperationResult GpuParticleSimulator::EnsureShaders(aurora::FrameFeaturePrepareContext &context,
                                                                     const aurora::ShaderResources      &files)
    {
        const auto info       = context.GetRendererInfo();
        const bool sameDevice = (shaderBackend == info.backend && shaderEpoch == info.deviceEpoch);
        if (sameDevice && zeroBufferShader && initFreeListShader && beginStepShader && prepareSimShader && buildDrawShader &&
            buildMeshDrawShader && prepareEventSpawnShader && spawnShader && spawnFromEventsShader && simulateShader && clearTrailsShader &&
            prepareRibbonShader && updateAndBuildRibbonShader)
            return aurora::FrameOperationComplete{};
        if (files.mode == aurora::ShaderResourceMode::DEVELOPMENT && !files.sources)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "Particle compute shader sources unavailable"};

        if (!sameDevice)
            OnRetired();

        auto sZero    = CompileCompute(context, files, info.backend, "particle/ParticleInitFreeList.slang", "CSZeroBuffer");
        if (const auto *e = std::get_if<aurora::FrameError>(&sZero)) return *e;
        auto sInit    = CompileCompute(context, files, info.backend, "particle/ParticleInitFreeList.slang", "CSMain");
        if (const auto *e = std::get_if<aurora::FrameError>(&sInit)) return *e;
        auto sBegin   = CompileCompute(context, files, info.backend, "particle/ParticlePrepareArgs.slang", "CSBeginStep");
        if (const auto *e = std::get_if<aurora::FrameError>(&sBegin)) return *e;
        auto sPrepSim = CompileCompute(context, files, info.backend, "particle/ParticlePrepareArgs.slang", "CSPrepareSim");
        if (const auto *e = std::get_if<aurora::FrameError>(&sPrepSim)) return *e;
        auto sDraw    = CompileCompute(context, files, info.backend, "particle/ParticlePrepareArgs.slang", "CSBuildDraw");
        if (const auto *e = std::get_if<aurora::FrameError>(&sDraw)) return *e;
        auto sMeshDrw = CompileCompute(context, files, info.backend, "particle/ParticlePrepareArgs.slang", "CSBuildMeshDraw");
        if (const auto *e = std::get_if<aurora::FrameError>(&sMeshDrw)) return *e;
        auto sPrepEv  = CompileCompute(context, files, info.backend, "particle/ParticlePrepareArgs.slang", "CSPrepareEventSpawn");
        if (const auto *e = std::get_if<aurora::FrameError>(&sPrepEv)) return *e;
        auto sSpawn   = CompileCompute(context, files, info.backend, "particle/ParticleSpawn.slang", "CSMain");
        if (const auto *e = std::get_if<aurora::FrameError>(&sSpawn)) return *e;
        auto sSpawnEv = CompileCompute(context, files, info.backend, "particle/ParticleSpawnFromEvents.slang", "CSMain");
        if (const auto *e = std::get_if<aurora::FrameError>(&sSpawnEv)) return *e;
        auto sSim     = CompileCompute(context, files, info.backend, "particle/ParticleSimulate.slang", "CSMain");
        if (const auto *e = std::get_if<aurora::FrameError>(&sSim)) return *e;
        auto sClrRib  = CompileCompute(context, files, info.backend, "particle/ParticleRibbonTrail.slang", "CSClearTrails");
        if (const auto *e = std::get_if<aurora::FrameError>(&sClrRib)) return *e;
        auto sPrepRib = CompileCompute(context, files, info.backend, "particle/ParticleRibbonTrail.slang", "CSPrepareRibbon");
        if (const auto *e = std::get_if<aurora::FrameError>(&sPrepRib)) return *e;
        auto sUpdRib  = CompileCompute(context, files, info.backend, "particle/ParticleRibbonTrail.slang", "CSUpdateAndBuildRibbon");
        if (const auto *e = std::get_if<aurora::FrameError>(&sUpdRib)) return *e;

        zeroBufferShader           = std::get<aurora::ShaderPtr>(std::move(sZero));
        initFreeListShader         = std::get<aurora::ShaderPtr>(std::move(sInit));
        beginStepShader            = std::get<aurora::ShaderPtr>(std::move(sBegin));
        prepareSimShader           = std::get<aurora::ShaderPtr>(std::move(sPrepSim));
        buildDrawShader            = std::get<aurora::ShaderPtr>(std::move(sDraw));
        buildMeshDrawShader        = std::get<aurora::ShaderPtr>(std::move(sMeshDrw));
        prepareEventSpawnShader    = std::get<aurora::ShaderPtr>(std::move(sPrepEv));
        spawnShader                = std::get<aurora::ShaderPtr>(std::move(sSpawn));
        spawnFromEventsShader      = std::get<aurora::ShaderPtr>(std::move(sSpawnEv));
        simulateShader             = std::get<aurora::ShaderPtr>(std::move(sSim));
        clearTrailsShader          = std::get<aurora::ShaderPtr>(std::move(sClrRib));
        prepareRibbonShader        = std::get<aurora::ShaderPtr>(std::move(sPrepRib));
        updateAndBuildRibbonShader = std::get<aurora::ShaderPtr>(std::move(sUpdRib));
        shaderBackend              = info.backend;
        shaderEpoch                = info.deviceEpoch;
        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult GpuParticleSimulator::EnsureMainPools(aurora::FrameFeaturePrepareContext &context,
                                                                       uint32_t                            minParticles,
                                                                       uint32_t                            minSlots,
                                                                       uint32_t                            minEventSlices,
                                                                       uint32_t                            minWaveGroups)
    {
        if (!statePoolBuf.buf || particleAlloc.Capacity() < minParticles) {
            const uint32_t oldCap    = particleAlloc.Capacity();
            const uint32_t newCap    = AlignUp(NextGrowth(oldCap, minParticles, kInitialParticlePool), kParticleAlign);
            const uint64_t newStSz   = static_cast<uint64_t>(newCap) * sizeof(ParticleState);
            const uint64_t newIdxSz  = static_cast<uint64_t>(newCap) * sizeof(uint32_t);
            auto           stCreated = context.CreatePersistentBuffer(MakeGpuStorageDesc(newStSz));
            if (const auto *e = std::get_if<aurora::FrameError>(&stCreated)) return *e;
            auto frCreated = context.CreatePersistentBuffer(MakeGpuStorageDesc(newIdxSz));
            if (const auto *e = std::get_if<aurora::FrameError>(&frCreated)) return *e;
            auto a0Created = context.CreatePersistentBuffer(MakeGpuStorageDesc(newIdxSz));
            if (const auto *e = std::get_if<aurora::FrameError>(&a0Created)) return *e;
            auto a1Created = context.CreatePersistentBuffer(MakeGpuStorageDesc(newIdxSz));
            if (const auto *e = std::get_if<aurora::FrameError>(&a1Created)) return *e;

            CommitReplacedBuffer(statePoolBuf, std::get<aurora::BufferPtr>(std::move(stCreated)), newStSz,
                                 static_cast<uint64_t>(oldCap) * sizeof(ParticleState));
            CommitReplacedBuffer(freePoolBuf, std::get<aurora::BufferPtr>(std::move(frCreated)), newIdxSz,
                                 static_cast<uint64_t>(oldCap) * sizeof(uint32_t));
            CommitReplacedBuffer(alivePoolBuf[0], std::get<aurora::BufferPtr>(std::move(a0Created)), newIdxSz,
                                 static_cast<uint64_t>(oldCap) * sizeof(uint32_t));
            CommitReplacedBuffer(alivePoolBuf[1], std::get<aurora::BufferPtr>(std::move(a1Created)), newIdxSz,
                                 static_cast<uint64_t>(oldCap) * sizeof(uint32_t));
            particleAlloc.GrowTo(newCap);
        }

        if (!counterPoolBuf.buf || slotAlloc.Capacity() < minSlots) {
            const uint32_t oldCap     = slotAlloc.Capacity();
            const uint32_t newCap     = NextGrowth(oldCap, minSlots, kInitialSlotPool);
            const uint64_t newCntSz   = static_cast<uint64_t>(newCap) * kCounterStrideUints * sizeof(uint32_t);
            const uint64_t newIndSz   = static_cast<uint64_t>(newCap) * kIndirectStrideBytes;
            auto           cntCreated = context.CreatePersistentBuffer(MakeGpuStorageDesc(newCntSz));
            if (const auto *e = std::get_if<aurora::FrameError>(&cntCreated)) return *e;
            auto indCreated = context.CreatePersistentBuffer(MakeGpuStorageDesc(newIndSz, aurora::BufferUsageFlagBit::INDIRECT));
            if (const auto *e = std::get_if<aurora::FrameError>(&indCreated)) return *e;

            CommitReplacedBuffer(counterPoolBuf, std::get<aurora::BufferPtr>(std::move(cntCreated)), newCntSz,
                                 static_cast<uint64_t>(oldCap) * kCounterStrideUints * sizeof(uint32_t));
            CommitReplacedBuffer(indirectPoolBuf, std::get<aurora::BufferPtr>(std::move(indCreated)), newIndSz,
                                 static_cast<uint64_t>(oldCap) * kIndirectStrideBytes);
            slotAlloc.GrowTo(newCap);
        }

        if (!eventPoolBuf.buf || eventSliceAlloc.Capacity() < minEventSlices) {
            const uint32_t oldCap    = eventSliceAlloc.Capacity();
            const uint32_t newCap    = NextGrowth(oldCap, minEventSlices, kInitialEventSlices);
            const uint64_t newEvSz   = static_cast<uint64_t>(newCap) * kEventSliceBytes;
            auto           evCreated = context.CreatePersistentBuffer(MakeGpuStorageDesc(newEvSz));
            if (const auto *e = std::get_if<aurora::FrameError>(&evCreated)) return *e;

            CommitReplacedBuffer(eventPoolBuf, std::get<aurora::BufferPtr>(std::move(evCreated)), newEvSz,
                                 static_cast<uint64_t>(oldCap) * kEventSliceBytes);
            eventSliceAlloc.GrowTo(newCap);
        }

        if (!waveDispatchArgsBuf.buf) {
            auto created = context.CreatePersistentBuffer(MakeGpuStorageDesc(kSingleIndirectBytes, aurora::BufferUsageFlagBit::INDIRECT));
            if (const auto *e = std::get_if<aurora::FrameError>(&created))
                return *e;
            waveDispatchArgsBuf.buf           = std::get<aurora::BufferPtr>(std::move(created));
            waveDispatchArgsBuf.bytes         = kSingleIndirectBytes;
            waveDispatchArgsBuf.cachedGraphId = 0u;
            waveDispatchArgsBuf.handle        = {};
        }

        const uint32_t baseGroups = (particleAlloc.Capacity() + kWorkgroupSize - 1u) / kWorkgroupSize + slotAlloc.Capacity() + 256u;
        const uint32_t minGroups  = std::max({kInitialGroupMapCap, baseGroups, minWaveGroups});
        if (!waveGroupMapBuf.buf || waveGroupMapCap < minGroups) {
            const uint32_t newCap   = NextGrowth(waveGroupMapCap, minGroups, kInitialGroupMapCap);
            const uint64_t newBytes = static_cast<uint64_t>(newCap) * sizeof(GpuGroupTask);
            auto           created  = context.CreatePersistentBuffer(MakeGpuStorageDesc(newBytes));
            if (const auto *e = std::get_if<aurora::FrameError>(&created))
                return *e;
            waveGroupMapBuf.buf           = std::get<aurora::BufferPtr>(std::move(created));
            waveGroupMapBuf.bytes         = newBytes;
            waveGroupMapBuf.cachedGraphId = 0u;
            waveGroupMapBuf.handle        = {};
            waveGroupMapCap               = newCap;
        }

        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult GpuParticleSimulator::EnsureMeshIndirectPool(aurora::FrameFeaturePrepareContext &context, uint32_t minDrawSlots)
    {
        if (!meshIndirectPoolBuf.buf || meshDrawSlotAlloc.Capacity() < minDrawSlots) {
            const uint32_t oldCap   = meshDrawSlotAlloc.Capacity();
            const uint32_t newCap   = NextGrowth(oldCap, minDrawSlots, kInitialMeshDrawCap);
            const uint64_t newBytes = static_cast<uint64_t>(newCap) * kMeshDrawSlotBytes;
            auto           created  = context.CreatePersistentBuffer(MakeGpuStorageDesc(newBytes, aurora::BufferUsageFlagBit::INDIRECT));
            if (const auto *e = std::get_if<aurora::FrameError>(&created))
                return *e;
            CommitReplacedBuffer(meshIndirectPoolBuf, std::get<aurora::BufferPtr>(std::move(created)), newBytes,
                                 static_cast<uint64_t>(oldCap) * kMeshDrawSlotBytes);
            meshDrawSlotAlloc.GrowTo(newCap);
        }
        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult GpuParticleSimulator::EnsureRibbonPools(aurora::FrameFeaturePrepareContext &context,
                                                                         uint32_t                            minMeta,
                                                                         uint32_t                            minPoints,
                                                                         uint32_t                            minSegments,
                                                                         uint32_t                            minDrawSlots)
    {
        if (!ribbonMetaPoolBuf.buf || ribbonMetaAlloc.Capacity() < minMeta) {
            const uint32_t oldCap   = ribbonMetaAlloc.Capacity();
            const uint32_t newCap   = AlignUp(NextGrowth(oldCap, minMeta, kInitialRibbonMetaCap), kParticleAlign);
            const uint64_t newBytes = static_cast<uint64_t>(newCap) * 16u;
            auto           created  = context.CreatePersistentBuffer(MakeGpuStorageDesc(newBytes));
            if (const auto *e = std::get_if<aurora::FrameError>(&created)) return *e;
            CommitReplacedBuffer(ribbonMetaPoolBuf, std::get<aurora::BufferPtr>(std::move(created)), newBytes,
                                 static_cast<uint64_t>(oldCap) * 16u);
            ribbonMetaAlloc.GrowTo(newCap);
        }

        if (!ribbonPointsPoolBuf.buf || ribbonPointsAlloc.Capacity() < minPoints) {
            const uint32_t oldCap   = ribbonPointsAlloc.Capacity();
            const uint32_t newCap   = AlignUp(NextGrowth(oldCap, minPoints, kInitialRibbonPtsCap), kParticleAlign);
            const uint64_t newBytes = static_cast<uint64_t>(newCap) * 32u;
            auto           created  = context.CreatePersistentBuffer(MakeGpuStorageDesc(newBytes));
            if (const auto *e = std::get_if<aurora::FrameError>(&created)) return *e;
            CommitReplacedBuffer(ribbonPointsPoolBuf, std::get<aurora::BufferPtr>(std::move(created)), newBytes,
                                 static_cast<uint64_t>(oldCap) * 32u);
            ribbonPointsAlloc.GrowTo(newCap);
        }

        if (!ribbonSegmentsPoolBuf.buf || ribbonSegmentsAlloc.Capacity() < minSegments) {
            const uint32_t oldCap   = ribbonSegmentsAlloc.Capacity();
            const uint32_t newCap   = AlignUp(NextGrowth(oldCap, minSegments, kInitialRibbonSegsCap), kRibbonSegmentAlign);
            const uint64_t newBytes = static_cast<uint64_t>(newCap) * 96u;
            auto           created  = context.CreatePersistentBuffer(MakeGpuStorageDesc(newBytes));
            if (const auto *e = std::get_if<aurora::FrameError>(&created)) return *e;
            CommitReplacedBuffer(ribbonSegmentsPoolBuf, std::get<aurora::BufferPtr>(std::move(created)), newBytes,
                                 static_cast<uint64_t>(oldCap) * 96u);
            ribbonSegmentsAlloc.GrowTo(newCap);
        }

        if (!ribbonDrawArgsPoolBuf.buf || ribbonDrawSlotAlloc.Capacity() < minDrawSlots) {
            const uint32_t oldCap   = ribbonDrawSlotAlloc.Capacity();
            const uint32_t newCap   = NextGrowth(oldCap, minDrawSlots, kInitialRibbonDrawCap);
            const uint64_t newBytes = static_cast<uint64_t>(newCap) * kRibbonDrawSlotBytes;
            auto           created  = context.CreatePersistentBuffer(MakeGpuStorageDesc(newBytes, aurora::BufferUsageFlagBit::INDIRECT));
            if (const auto *e = std::get_if<aurora::FrameError>(&created)) return *e;
            CommitReplacedBuffer(ribbonDrawArgsPoolBuf, std::get<aurora::BufferPtr>(std::move(created)), newBytes,
                                 static_cast<uint64_t>(oldCap) * kRibbonDrawSlotBytes);
            ribbonDrawSlotAlloc.GrowTo(newCap);
        }

        if (!ribbonDispatchArgsBuf.buf) {
            auto created = context.CreatePersistentBuffer(MakeGpuStorageDesc(kSingleIndirectBytes, aurora::BufferUsageFlagBit::INDIRECT));
            if (const auto *e = std::get_if<aurora::FrameError>(&created))
                return *e;
            ribbonDispatchArgsBuf.buf           = std::get<aurora::BufferPtr>(std::move(created));
            ribbonDispatchArgsBuf.bytes         = kSingleIndirectBytes;
            ribbonDispatchArgsBuf.cachedGraphId = 0u;
            ribbonDispatchArgsBuf.handle        = {};
        }

        const uint32_t minGroups =
            std::max(kInitialRibbonGroupCap, (ribbonMetaAlloc.Capacity() + kWorkgroupSize - 1u) / kWorkgroupSize + ribbonDrawSlotAlloc.Capacity() + 64u);
        if (!ribbonGroupMapBuf.buf || ribbonGroupMapCap < minGroups) {
            const uint32_t newCap   = NextGrowth(ribbonGroupMapCap, minGroups, kInitialRibbonGroupCap);
            const uint64_t newBytes = static_cast<uint64_t>(newCap) * sizeof(GpuGroupTask);
            auto           created  = context.CreatePersistentBuffer(MakeGpuStorageDesc(newBytes));
            if (const auto *e = std::get_if<aurora::FrameError>(&created))
                return *e;
            ribbonGroupMapBuf.buf           = std::get<aurora::BufferPtr>(std::move(created));
            ribbonGroupMapBuf.bytes         = newBytes;
            ribbonGroupMapBuf.cachedGraphId = 0u;
            ribbonGroupMapBuf.handle        = {};
            ribbonGroupMapCap               = newCap;
        }

        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult GpuParticleSimulator::EnsureProgramEntry(aurora::FrameFeaturePrepareContext &context,
                                                                          const DecodedGpuEmitterRecord      &rec)
    {
        if (programAtlas.contains(rec.programHash))
            return aurora::FrameOperationComplete{};
        if (!rec.program.present)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "GPU particle program cache miss without inline program bytes"};

        const size_t prevOpSize    = opAtlasCpu.size();
        const size_t prevParamSize = paramAtlasCpu.size();
        const size_t prevLutSize   = lutAtlasCpu.size();

        const auto rollbackCpu = [&]() {
            opAtlasCpu.resize(prevOpSize);
            paramAtlasCpu.resize(prevParamSize);
            lutAtlasCpu.resize(prevLutSize);
        };

        const auto appendBytes = [](std::vector<std::byte> &dst, std::span<const std::byte> src, size_t minUnitBytes,
                                    uint32_t &outByteLen) -> uint32_t {
            if (const size_t rem = dst.size() % minUnitBytes; rem != 0u)
                dst.resize(dst.size() + (minUnitBytes - rem), std::byte{0});
            const uint32_t elemOffset = static_cast<uint32_t>(dst.size() / minUnitBytes);
            if (src.empty()) {
                dst.resize(dst.size() + minUnitBytes, std::byte{0});
                outByteLen = static_cast<uint32_t>(minUnitBytes);
            } else {
                const size_t start = dst.size();
                dst.resize(start + src.size());
                std::memcpy(dst.data() + start, src.data(), src.size());
                outByteLen = static_cast<uint32_t>(src.size());
            }
            return elemOffset;
        };

        const size_t      lutRowBytes = static_cast<size_t>(std::max(1u, rec.program.lutWidth)) * sizeof(Vector4);
        ProgramAtlasEntry entry;
        entry.opOffset     = appendBytes(opAtlasCpu, rec.program.opStreamBytes, sizeof(GpuStageOp), entry.opBytes);
        entry.paramOffset  = appendBytes(paramAtlasCpu, rec.program.paramArenaBytes, sizeof(Vector4), entry.paramBytes);
        entry.lutRowOffset = appendBytes(lutAtlasCpu, rec.program.lutTexelBytes, lutRowBytes, entry.lutBytes);
        entry.lutRowBytes  = static_cast<uint32_t>(lutRowBytes);

        // Stage GPU buffer growth before committing atlas entry so allocation errors never leak partial entries.
        aurora::BufferPtr nextOpBuf    = opAtlasBuf;
        uint64_t          nextOpCap    = opAtlasBufCap;
        bool              rebuiltOp    = false;
        aurora::BufferPtr nextParamBuf = paramAtlasBuf;
        uint64_t          nextParamCap = paramAtlasBufCap;
        bool              rebuiltParam = false;
        aurora::BufferPtr nextLutBuf   = lutAtlasBuf;
        uint64_t          nextLutCap   = lutAtlasBufCap;
        bool              rebuiltLut   = false;

        const auto stageAtlasBuf = [&](aurora::BufferPtr &buf, uint64_t &capBytes, bool &rebuilt, uint64_t neededBytes,
                                       uint64_t initBytes) -> aurora::FrameOperationResult {
            if (buf && capBytes >= neededBytes)
                return aurora::FrameOperationComplete{};
            uint64_t newCap = std::max(capBytes, initBytes);
            while (newCap < neededBytes)
                newCap *= 2u;
            auto created = context.CreatePersistentBuffer(MakeGpuStorageDesc(newCap));
            if (const auto *e = std::get_if<aurora::FrameError>(&created))
                return *e;
            buf      = std::get<aurora::BufferPtr>(std::move(created));
            capBytes = newCap;
            rebuilt  = true;
            return aurora::FrameOperationComplete{};
        };

        if (const auto r = stageAtlasBuf(nextOpBuf, nextOpCap, rebuiltOp, opAtlasCpu.size(), 64u * 1024u);
            std::holds_alternative<aurora::FrameError>(r)) {
            rollbackCpu();
            return r;
        }
        if (const auto r = stageAtlasBuf(nextParamBuf, nextParamCap, rebuiltParam, paramAtlasCpu.size(), 256u * 1024u);
            std::holds_alternative<aurora::FrameError>(r)) {
            rollbackCpu();
            return r;
        }
        if (const auto r = stageAtlasBuf(nextLutBuf, nextLutCap, rebuiltLut, lutAtlasCpu.size(), 512u * 1024u);
            std::holds_alternative<aurora::FrameError>(r)) {
            rollbackCpu();
            return r;
        }

        if (rebuiltOp) {
            opAtlasBuf           = std::move(nextOpBuf);
            opAtlasBufCap        = nextOpCap;
            opAtlasUploaded      = 0u;
            programCachedGraphId = 0u;
        }
        if (rebuiltParam) {
            paramAtlasBuf        = std::move(nextParamBuf);
            paramAtlasBufCap     = nextParamCap;
            paramAtlasUploaded   = 0u;
            programCachedGraphId = 0u;
        }
        if (rebuiltLut) {
            lutAtlasBuf          = std::move(nextLutBuf);
            lutAtlasBufCap       = nextLutCap;
            lutAtlasUploaded     = 0u;
            programCachedGraphId = 0u;
        }
        programAtlas.emplace(rec.programHash, entry);
        programAtlasDirty = true;
        return aurora::FrameOperationComplete{};
    }

    void GpuParticleSimulator::CompactProgramAtlasIfNeeded()
    {
        if (instances.empty()) {
            if (!programAtlas.empty()) {
                programAtlas.clear();
                opAtlasCpu.clear();
                paramAtlasCpu.clear();
                lutAtlasCpu.clear();
                opAtlasUploaded    = 0u;
                paramAtlasUploaded = 0u;
                lutAtlasUploaded   = 0u;
                programAtlasDirty  = false;
            }
            return;
        }

        std::unordered_set<uint64_t> liveHashes;
        liveHashes.reserve(instances.size());
        for (const auto &[id, inst] : instances) {
            if (inst.programHash != 0u)
                liveHashes.insert(inst.programHash);
        }
        if (programAtlas.size() <= liveHashes.size() * 2u + 16u)
            return;

        std::unordered_map<uint64_t, ProgramAtlasEntry> nextAtlas;
        std::vector<std::byte>                          nextOp;
        std::vector<std::byte>                          nextParam;
        std::vector<std::byte>                          nextLut;
        nextAtlas.reserve(liveHashes.size());

        const auto copySlice = [](const std::vector<std::byte> &src, size_t srcByteOff, size_t byteLen, size_t unitBytes,
                                  std::vector<std::byte> &dst) -> uint32_t {
            if (const size_t rem = dst.size() % unitBytes; rem != 0u)
                dst.resize(dst.size() + (unitBytes - rem), std::byte{0});
            const uint32_t elemOff = static_cast<uint32_t>(dst.size() / unitBytes);
            const size_t   start   = dst.size();
            dst.resize(start + byteLen);
            if (byteLen > 0u && srcByteOff + byteLen <= src.size())
                std::memcpy(dst.data() + start, src.data() + srcByteOff, byteLen);
            return elemOff;
        };

        for (const uint64_t h : liveHashes) {
            const auto it = programAtlas.find(h);
            if (it == programAtlas.end())
                continue;
            const auto       &old = it->second;
            ProgramAtlasEntry nw  = old;
            nw.opOffset           = copySlice(opAtlasCpu, static_cast<size_t>(old.opOffset) * sizeof(GpuStageOp), old.opBytes, sizeof(GpuStageOp), nextOp);
            nw.paramOffset        = copySlice(paramAtlasCpu, static_cast<size_t>(old.paramOffset) * sizeof(Vector4), old.paramBytes, sizeof(Vector4), nextParam);
            const size_t rowB     = std::max<size_t>(old.lutRowBytes, sizeof(Vector4));
            nw.lutRowOffset       = copySlice(lutAtlasCpu, static_cast<size_t>(old.lutRowOffset) * rowB, old.lutBytes, rowB, nextLut);
            nextAtlas.emplace(h, nw);
        }

        programAtlas      = std::move(nextAtlas);
        opAtlasCpu        = std::move(nextOp);
        paramAtlasCpu     = std::move(nextParam);
        lutAtlasCpu       = std::move(nextLut);
        programAtlasDirty = true;
    }

    void GpuParticleSimulator::ReleaseRibbonSlot(RibbonSlotAlloc &slot)
    {
        if (slot.metaCount > 0u)
            ribbonMetaAlloc.Free(slot.metaBase, slot.metaCount);
        if (slot.pointsCount > 0u)
            ribbonPointsAlloc.Free(slot.pointsBase, slot.pointsCount);
        if (slot.segmentsCount > 0u)
            ribbonSegmentsAlloc.Free(slot.segmentsBase, slot.segmentsCount);
        if (slot.drawArgsSlot != UINT32_MAX)
            ribbonDrawSlotAlloc.Free(slot.drawArgsSlot, 1u);
        slot = {};
    }

    void GpuParticleSimulator::ReleaseMeshSlot(MeshSlotAlloc &slot)
    {
        if (slot.drawArgsSlot != UINT32_MAX)
            meshDrawSlotAlloc.Free(slot.drawArgsSlot, 1u);
        slot = {};
    }

    void GpuParticleSimulator::ReleaseInstanceAlloc(InstancePoolAlloc &inst)
    {
        for (auto &rs : inst.ribbonSlots)
            ReleaseRibbonSlot(rs);
        inst.ribbonSlots.clear();
        for (auto &ms : inst.meshSlots)
            ReleaseMeshSlot(ms);
        inst.meshSlots.clear();
        if (inst.particleAlignedCount > 0u)
            particleAlloc.Free(inst.particleBase, inst.particleAlignedCount);
        if (inst.slotId != UINT32_MAX)
            slotAlloc.Free(inst.slotId, 1u);
        if (inst.eventSlice != UINT32_MAX)
            eventSliceAlloc.Free(inst.eventSlice, 1u);
        inst = {};
    }

    aurora::FrameOperationResult GpuParticleSimulator::EnsureInstanceAlloc(aurora::FrameFeaturePrepareContext &context,
                                                                           const DecodedGpuEmitterRecord      &rec)
    {
        auto          &inst       = instances[rec.instanceId];
        inst.lastSeenFrame        = frameCounter;
        inst.programHash          = rec.programHash;
        const uint32_t cap        = std::max(1u, rec.frameHeader.capacity);
        const uint32_t alignedCap = AlignUp(cap, kParticleAlign);

        if (inst.slotId == UINT32_MAX || inst.capacity != cap) {
            if (inst.slotId != UINT32_MAX) {
                ReleaseInstanceAlloc(inst);
                inst.lastSeenFrame = frameCounter;
                inst.programHash   = rec.programHash;
            }
            if (const auto r = EnsureMainPools(context, particleAlloc.Capacity() == 0u ? alignedCap : 1u, 1u, 1u);
                std::holds_alternative<aurora::FrameError>(r))
                return r;

            auto pBase = particleAlloc.Allocate(alignedCap);
            if (!pBase) {
                if (const auto r = EnsureMainPools(context, particleAlloc.Capacity() + alignedCap, slotAlloc.Capacity(), eventSliceAlloc.Capacity());
                    std::holds_alternative<aurora::FrameError>(r))
                    return r;
                pBase = particleAlloc.Allocate(alignedCap);
            }
            if (!pBase)
                return aurora::FrameError{aurora::FrameErrorCode::OUT_OF_MEMORY, "Failed to allocate GPU particle pool range"};

            auto sId = slotAlloc.Allocate(1u);
            if (!sId) {
                if (const auto r = EnsureMainPools(context, particleAlloc.Capacity(), slotAlloc.Capacity() + 1u, eventSliceAlloc.Capacity());
                    std::holds_alternative<aurora::FrameError>(r)) {
                    particleAlloc.Free(*pBase, alignedCap);
                    return r;
                }
                sId = slotAlloc.Allocate(1u);
            }
            if (!sId) {
                particleAlloc.Free(*pBase, alignedCap);
                return aurora::FrameError{aurora::FrameErrorCode::OUT_OF_MEMORY, "Failed to allocate GPU particle slot"};
            }

            inst.capacity              = cap;
            inst.particleBase          = *pBase;
            inst.particleAlignedCount  = alignedCap;
            inst.slotId                = *sId;
            inst.eventSlice            = UINT32_MAX;
            inst.pingPong              = 0u;
            inst.lastSimulatedRevision = std::nullopt;
            inst.lastSimulatedGraphId  = 0u;
            inst.lastResetGraphId      = 0u;
            inst.initialized           = false;
        }

        if (rec.frameHeader.eventTriggerMask != 0u && inst.eventSlice == UINT32_MAX) {
            auto eSlice = eventSliceAlloc.Allocate(1u);
            if (!eSlice) {
                if (const auto r = EnsureMainPools(context, particleAlloc.Capacity(), slotAlloc.Capacity(), eventSliceAlloc.Capacity() + 1u);
                    std::holds_alternative<aurora::FrameError>(r))
                    return r;
                eSlice = eventSliceAlloc.Allocate(1u);
            }
            if (!eSlice)
                return aurora::FrameError{aurora::FrameErrorCode::OUT_OF_MEMORY, "Failed to allocate GPU particle event slice"};
            inst.eventSlice = *eSlice;
        } else if (rec.frameHeader.eventTriggerMask == 0u && inst.eventSlice != UINT32_MAX) {
            eventSliceAlloc.Free(inst.eventSlice, 1u);
            inst.eventSlice = UINT32_MAX;
        }

        // Shrink and release stale renderer slots when the emitter's renderer list changes or shrinks.
        while (inst.ribbonSlots.size() > rec.renderers.size()) {
            ReleaseRibbonSlot(inst.ribbonSlots.back());
            inst.ribbonSlots.pop_back();
        }
        if (inst.ribbonSlots.size() < rec.renderers.size())
            inst.ribbonSlots.resize(rec.renderers.size());

        while (inst.meshSlots.size() > rec.renderers.size()) {
            ReleaseMeshSlot(inst.meshSlots.back());
            inst.meshSlots.pop_back();
        }
        if (inst.meshSlots.size() < rec.renderers.size())
            inst.meshSlots.resize(rec.renderers.size());

        for (size_t rIdx = 0u; rIdx < rec.renderers.size(); ++rIdx) {
            const auto &r = rec.renderers[rIdx];
            if (r.type != ParticleRendererType::RIBBON && inst.ribbonSlots[rIdx].drawArgsSlot != UINT32_MAX)
                ReleaseRibbonSlot(inst.ribbonSlots[rIdx]);
            if (r.type != ParticleRendererType::MESH && inst.meshSlots[rIdx].drawArgsSlot != UINT32_MAX)
                ReleaseMeshSlot(inst.meshSlots[rIdx]);

            if (r.type == ParticleRendererType::MESH) {
                const uint32_t vCount = MeshVertexCountFromRenderer(r);
                auto          &mSlot  = inst.meshSlots[rIdx];
                if (mSlot.drawArgsSlot == UINT32_MAX) {
                    if (const auto res = EnsureMeshIndirectPool(context, std::max(meshDrawSlotAlloc.Capacity(), 1u));
                        std::holds_alternative<aurora::FrameError>(res))
                        return res;
                    auto dSlot = meshDrawSlotAlloc.Allocate(1u);
                    if (!dSlot) {
                        if (const auto res = EnsureMeshIndirectPool(context, meshDrawSlotAlloc.Capacity() + 1u);
                            std::holds_alternative<aurora::FrameError>(res))
                            return res;
                        dSlot = meshDrawSlotAlloc.Allocate(1u);
                    }
                    if (!dSlot)
                        return aurora::FrameError{aurora::FrameErrorCode::OUT_OF_MEMORY, "Failed to allocate GPU mesh draw slot"};
                    mSlot.drawArgsSlot = *dSlot;
                    mSlot.vertexCount  = vCount;
                    mSlot.dirty        = true;
                } else if (mSlot.vertexCount != vCount) {
                    mSlot.vertexCount = vCount;
                    mSlot.dirty       = true;
                }
            }

            if (r.type != ParticleRendererType::RIBBON)
                continue;
            const uint32_t maxPts = RibbonMaxPointsFromRenderer(r);
            auto          &slot   = inst.ribbonSlots[rIdx];
            if (slot.drawArgsSlot != UINT32_MAX && slot.maxPoints == maxPts)
                continue;
            if (slot.drawArgsSlot != UINT32_MAX)
                ReleaseRibbonSlot(slot);

            const uint32_t metaCnt = alignedCap;
            const uint32_t ptsCnt  = AlignUp(cap * maxPts, kParticleAlign);
            const uint32_t segsCnt = AlignUp(cap * (maxPts - 1u), kRibbonSegmentAlign);

            if (const auto res = EnsureRibbonPools(context, std::max(ribbonMetaAlloc.Capacity(), metaCnt),
                                                   std::max(ribbonPointsAlloc.Capacity(), ptsCnt),
                                                   std::max(ribbonSegmentsAlloc.Capacity(), segsCnt),
                                                   std::max(ribbonDrawSlotAlloc.Capacity(), 1u));
                std::holds_alternative<aurora::FrameError>(res))
                return res;

            std::optional<uint32_t> mBase;
            std::optional<uint32_t> ptBase;
            std::optional<uint32_t> sgBase;
            std::optional<uint32_t> dSlot;
            const auto              rollbackRibbon = [&]() {
                if (mBase) ribbonMetaAlloc.Free(*mBase, metaCnt);
                if (ptBase) ribbonPointsAlloc.Free(*ptBase, ptsCnt);
                if (sgBase) ribbonSegmentsAlloc.Free(*sgBase, segsCnt);
                if (dSlot) ribbonDrawSlotAlloc.Free(*dSlot, 1u);
            };

            mBase = ribbonMetaAlloc.Allocate(metaCnt);
            if (!mBase) {
                if (const auto res = EnsureRibbonPools(context, ribbonMetaAlloc.Capacity() + metaCnt, ribbonPointsAlloc.Capacity(),
                                                       ribbonSegmentsAlloc.Capacity(), ribbonDrawSlotAlloc.Capacity());
                    std::holds_alternative<aurora::FrameError>(res)) {
                    rollbackRibbon();
                    return res;
                }
                mBase = ribbonMetaAlloc.Allocate(metaCnt);
            }
            ptBase = ribbonPointsAlloc.Allocate(ptsCnt);
            if (!ptBase) {
                if (const auto res = EnsureRibbonPools(context, ribbonMetaAlloc.Capacity(), ribbonPointsAlloc.Capacity() + ptsCnt,
                                                       ribbonSegmentsAlloc.Capacity(), ribbonDrawSlotAlloc.Capacity());
                    std::holds_alternative<aurora::FrameError>(res)) {
                    rollbackRibbon();
                    return res;
                }
                ptBase = ribbonPointsAlloc.Allocate(ptsCnt);
            }
            sgBase = ribbonSegmentsAlloc.Allocate(segsCnt);
            if (!sgBase) {
                if (const auto res = EnsureRibbonPools(context, ribbonMetaAlloc.Capacity(), ribbonPointsAlloc.Capacity(),
                                                       ribbonSegmentsAlloc.Capacity() + segsCnt, ribbonDrawSlotAlloc.Capacity());
                    std::holds_alternative<aurora::FrameError>(res)) {
                    rollbackRibbon();
                    return res;
                }
                sgBase = ribbonSegmentsAlloc.Allocate(segsCnt);
            }
            dSlot = ribbonDrawSlotAlloc.Allocate(1u);
            if (!dSlot) {
                if (const auto res = EnsureRibbonPools(context, ribbonMetaAlloc.Capacity(), ribbonPointsAlloc.Capacity(),
                                                       ribbonSegmentsAlloc.Capacity(), ribbonDrawSlotAlloc.Capacity() + 1u);
                    std::holds_alternative<aurora::FrameError>(res)) {
                    rollbackRibbon();
                    return res;
                }
                dSlot = ribbonDrawSlotAlloc.Allocate(1u);
            }
            if (!mBase || !ptBase || !sgBase || !dSlot) {
                rollbackRibbon();
                return aurora::FrameError{aurora::FrameErrorCode::OUT_OF_MEMORY, "Failed to allocate GPU ribbon pool range"};
            }

            slot.maxPoints     = maxPts;
            slot.metaBase      = *mBase;
            slot.metaCount     = metaCnt;
            slot.pointsBase    = *ptBase;
            slot.pointsCount   = ptsCnt;
            slot.segmentsBase  = *sgBase;
            slot.segmentsCount = segsCnt;
            slot.drawArgsSlot  = *dSlot;
            slot.initialized   = false;
            slot.builtGraphId  = 0u;
        }
        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult GpuParticleSimulator::Prepare(aurora::FrameFeaturePrepareContext      &context,
                                                               const aurora::ShaderResources           &files,
                                                               std::span<const DecodedGpuEmitterRecord> gpuRecords)
    {
        ++frameCounter;
        const auto retireStale = [&]() {
            for (auto it = instances.begin(); it != instances.end();) {
                if (frameCounter - it->second.lastSeenFrame > 120u) {
                    ReleaseInstanceAlloc(it->second);
                    it = instances.erase(it);
                } else {
                    ++it;
                }
            }
        };

        if (gpuRecords.empty()) {
            retireStale();
            CompactProgramAtlasIfNeeded();
            return aurora::FrameOperationComplete{};
        }
        if (const auto r = EnsureShaders(context, files); std::holds_alternative<aurora::FrameError>(r))
            return r;

        uint64_t maxSubGroups = 0u;
        for (const auto &rec : gpuRecords) {
            if (const auto r = EnsureProgramEntry(context, rec); std::holds_alternative<aurora::FrameError>(r))
                return r;
            if (const auto r = EnsureInstanceAlloc(context, rec); std::holds_alternative<aurora::FrameError>(r))
                return r;
            for (const auto &link : rec.incomingSubEmitters) {
                const uint32_t perEvent = std::max(1u, link.header.spawnPerEvent);
                const uint32_t evCount  = link.sourceInstanceId
                                              ? ((link.header.eventCount > 0u) ? std::min(link.header.eventCount, MAX_PARTICLE_EVENTS_PER_FRAME)
                                                                               : MAX_PARTICLE_EVENTS_PER_FRAME)
                                              : static_cast<uint32_t>(link.cpuEventBytes.size() / kEventBytes);
                const uint64_t work     = std::min<uint64_t>(static_cast<uint64_t>(evCount) * perEvent, kMaxSubLinkWorkPerRule);
                maxSubGroups += (work + kWorkgroupSize - 1u) / kWorkgroupSize;
            }
        }
        if (maxSubGroups > waveGroupMapCap) {
            const uint32_t reqGroups = static_cast<uint32_t>(std::min<uint64_t>(maxSubGroups, 1048576u));
            if (const auto r = EnsureMainPools(context, particleAlloc.Capacity(), slotAlloc.Capacity(), eventSliceAlloc.Capacity(), reqGroups);
                std::holds_alternative<aurora::FrameError>(r))
                return r;
        }
        retireStale();
        CompactProgramAtlasIfNeeded();
        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult GpuParticleSimulator::SimulateAndBindBatch(aurora::FrameGraphBuildContext          &context,
                                                                            std::span<const DecodedGpuEmitterRecord> records,
                                                                            std::vector<ParticleRenderDataBinding>  &outBindings)
    {
        outBindings.clear();
        if (records.empty())
            return aurora::FrameOperationComplete{};
        if (!statePoolBuf.buf || !opAtlasBuf)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "GPU particle global pools were not prepared"};

        // Probe current FrameGraph identity cleanly and provide a tiny valid dummy upload range.
        static constexpr std::array<uint32_t, 4> kZero4{0u, 0u, 0u, 0u};
        const auto                               upDummy = context.Upload(std::as_bytes(std::span{kZero4}), aurora::BufferUsageFlagBit::STORAGE);
        if (const auto *e = std::get_if<aurora::FrameError>(&upDummy))
            return *e;
        const auto     dummyRange     = std::get<aurora::RasterBufferRange>(upDummy);
        const uint64_t currentGraphId = dummyRange.buffer.graph;

        std::vector<PooledBuffer *> pendingInitCommit;
        const auto                  importAndPreparePool = [&](PooledBuffer &pb, const char *copyLabel) -> aurora::FrameOperationResult {
            if (!pb.buf)
                return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "GPU particle pool buffer not prepared"};
            if (pb.cachedGraphId != currentGraphId) {
                const auto imp = context.ImportBuffer(pb.buf, aurora::CopyBufferState::COMMON, aurora::CopyBufferState::COMMON, pb.initialized);
                if (const auto *e = std::get_if<aurora::FrameError>(&imp))
                    return *e;
                pb.handle        = std::get<aurora::GraphBufferHandle>(imp);
                pb.cachedGraphId = currentGraphId;
            }
            if (!pb.initialized) {
                aurora::FrameComputePass    zeroPass;
                aurora::ComputeBindingDraft zeroDraft;
                zeroPass.shader       = zeroBufferShader;
                zeroPass.profileLabel = "particle.gpu.zero_buffer";
                zeroPass.sideEffect   = true;
                zeroPass.dispatch     = aurora::CmdDispatch{1u, 1u, 1u};
                zeroDraft.buffers.push_back({0, 9, {pb.handle, 0u, pb.bytes}, 0u, aurora::FrameAccessMode::WRITE});
                if (const auto r = aurora::SetComputeBindings(zeroPass, std::move(zeroDraft)); std::holds_alternative<aurora::FrameError>(r))
                    return r;
                if (const auto r = context.Compute(std::move(zeroPass)); std::holds_alternative<aurora::FrameError>(r))
                    return r;

                if (pb.migrateSrc && pb.migrateBytes > 0u) {
                    const auto impSrc = context.ImportBuffer(pb.migrateSrc, aurora::CopyBufferState::COMMON, aurora::CopyBufferState::COMMON, true);
                    if (const auto *e = std::get_if<aurora::FrameError>(&impSrc))
                        return *e;
                    if (const auto r = context.Copy(aurora::BufferCopyPass{std::get<aurora::GraphBufferHandle>(impSrc), pb.handle, 0u, 0u,
                                                                           pb.migrateBytes, true, copyLabel});
                        std::holds_alternative<aurora::FrameError>(r))
                        return r;
                }
                pendingInitCommit.push_back(&pb);
            }
            return aurora::FrameOperationComplete{};
        };

        const auto importScratch = [&](ScratchBuffer &sb) -> aurora::FrameOperationResult {
            if (!sb.buf)
                return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "GPU particle scratch buffer not prepared"};
            if (sb.cachedGraphId != currentGraphId) {
                const auto imp = context.ImportBuffer(sb.buf, aurora::CopyBufferState::COMMON, aurora::CopyBufferState::COMMON, false);
                if (const auto *e = std::get_if<aurora::FrameError>(&imp))
                    return *e;
                sb.handle        = std::get<aurora::GraphBufferHandle>(imp);
                sb.cachedGraphId = currentGraphId;
            }
            return aurora::FrameOperationComplete{};
        };

        // 1. Import and initialize/migrate each main pool buffer independently (never clobbering ungrown live pools).
        if (const auto r = importAndPreparePool(statePoolBuf, "particle.gpu.state_grow_copy"); std::holds_alternative<aurora::FrameError>(r)) return r;
        if (const auto r = importAndPreparePool(freePoolBuf, "particle.gpu.free_grow_copy"); std::holds_alternative<aurora::FrameError>(r)) return r;
        if (const auto r = importAndPreparePool(alivePoolBuf[0], "particle.gpu.alive0_grow_copy"); std::holds_alternative<aurora::FrameError>(r)) return r;
        if (const auto r = importAndPreparePool(alivePoolBuf[1], "particle.gpu.alive1_grow_copy"); std::holds_alternative<aurora::FrameError>(r)) return r;
        if (const auto r = importAndPreparePool(counterPoolBuf, "particle.gpu.counter_grow_copy"); std::holds_alternative<aurora::FrameError>(r)) return r;
        if (const auto r = importAndPreparePool(indirectPoolBuf, "particle.gpu.indirect_grow_copy"); std::holds_alternative<aurora::FrameError>(r)) return r;
        if (const auto r = importAndPreparePool(eventPoolBuf, "particle.gpu.event_grow_copy"); std::holds_alternative<aurora::FrameError>(r)) return r;
        if (const auto r = importScratch(waveDispatchArgsBuf); std::holds_alternative<aurora::FrameError>(r)) return r;
        if (const auto r = importScratch(waveGroupMapBuf); std::holds_alternative<aurora::FrameError>(r)) return r;

        const uint64_t statePoolBytes    = statePoolBuf.bytes;
        const uint64_t indexPoolBytes    = freePoolBuf.bytes;
        const uint64_t counterPoolBytes  = counterPoolBuf.bytes;
        const uint64_t indirectPoolBytes = indirectPoolBuf.bytes;
        const uint64_t eventPoolBytes    = eventPoolBuf.bytes;
        const uint64_t waveGroupMapBytes = waveGroupMapBuf.bytes;

        // 2. Import and (only when dirty) upload global persistent program atlas buffers.
        if (programCachedGraphId != currentGraphId) {
            const auto impOp = context.ImportBuffer(opAtlasBuf,
                                                    opAtlasUploaded > 0u ? aurora::CopyBufferState::SHADER_READ : aurora::CopyBufferState::COMMON,
                                                    aurora::CopyBufferState::SHADER_READ, opAtlasUploaded > 0u);
            if (const auto *e = std::get_if<aurora::FrameError>(&impOp)) return *e;
            const auto impPa = context.ImportBuffer(paramAtlasBuf,
                                                    paramAtlasUploaded > 0u ? aurora::CopyBufferState::SHADER_READ : aurora::CopyBufferState::COMMON,
                                                    aurora::CopyBufferState::SHADER_READ, paramAtlasUploaded > 0u);
            if (const auto *e = std::get_if<aurora::FrameError>(&impPa)) return *e;
            const auto impLu = context.ImportBuffer(lutAtlasBuf,
                                                    lutAtlasUploaded > 0u ? aurora::CopyBufferState::SHADER_READ : aurora::CopyBufferState::COMMON,
                                                    aurora::CopyBufferState::SHADER_READ, lutAtlasUploaded > 0u);
            if (const auto *e = std::get_if<aurora::FrameError>(&impLu)) return *e;
            hOpAtlas             = std::get<aurora::GraphBufferHandle>(impOp);
            hParamAtlas          = std::get<aurora::GraphBufferHandle>(impPa);
            hLutAtlas            = std::get<aurora::GraphBufferHandle>(impLu);
            programCachedGraphId = currentGraphId;
        }
        uint64_t activeOpBytes        = opAtlasUploaded;
        uint64_t activeParamBytes     = paramAtlasUploaded;
        uint64_t activeLutBytes       = lutAtlasUploaded;
        bool     uploadedProgramAtlas = false;
        if (programAtlasDirty || opAtlasUploaded == 0u || paramAtlasUploaded == 0u || lutAtlasUploaded == 0u) {
            if (const auto r = UploadIntoPersistent(context, hOpAtlas, opAtlasCpu); std::holds_alternative<aurora::FrameError>(r))
                return r;
            if (const auto r = UploadIntoPersistent(context, hParamAtlas, paramAtlasCpu); std::holds_alternative<aurora::FrameError>(r))
                return r;
            if (const auto r = UploadIntoPersistent(context, hLutAtlas, lutAtlasCpu); std::holds_alternative<aurora::FrameError>(r))
                return r;
            activeOpBytes        = std::max<uint64_t>(opAtlasCpu.size(), 16u);
            activeParamBytes     = std::max<uint64_t>(paramAtlasCpu.size(), 16u);
            activeLutBytes       = std::max<uint64_t>(lutAtlasCpu.size(), 16u);
            uploadedProgramAtlas = true;
        }

        // 3. Gather per-record metadata, pack combined dynamicArena, and identify resets / warmups / active waves.
        const size_t N = records.size();
        std::vector<InstancePoolAlloc *> instPtrs(N, nullptr);
        std::vector<ProgramAtlasEntry>   progEntries(N);
        std::vector<uint32_t>            dynBases(N, 0u);
        std::vector<std::byte>           combinedDynBytes;
        std::vector<bool>                didReset(N, false);
        std::vector<bool>                willSim(N, false);
        std::vector<uint32_t>            simPingPong(N, 0u);
        std::unordered_map<Uuid, uint32_t> idToRecIdx;
        idToRecIdx.reserve(N);

        for (size_t i = 0u; i < N; ++i) {
            const auto &rec = records[i];
            const auto  pIt = programAtlas.find(rec.programHash);
            const auto  iIt = instances.find(rec.instanceId);
            if (pIt == programAtlas.end() || iIt == instances.end())
                return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "GPU particle batch entry missing prepared pool allocation"};
            if (!idToRecIdx.emplace(rec.instanceId, static_cast<uint32_t>(i)).second)
                return aurora::FrameError{aurora::FrameErrorCode::INVALID_ARGUMENT, "Duplicate GPU particle instanceId in batch"};
            instPtrs[i]    = &iIt->second;
            progEntries[i] = pIt->second;
            simPingPong[i] = iIt->second.pingPong;

            dynBases[i] = static_cast<uint32_t>(combinedDynBytes.size() / sizeof(Vector4));
            if (!rec.dynamicArenaBytes.empty()) {
                const size_t start = combinedDynBytes.size();
                combinedDynBytes.resize(start + rec.dynamicArenaBytes.size());
                std::memcpy(combinedDynBytes.data() + start, rec.dynamicArenaBytes.data(), rec.dynamicArenaBytes.size());
            }

            const bool wantReset =
                (!iIt->second.initialized || (rec.resetRequested && iIt->second.lastResetGraphId != currentGraphId));
            const bool alreadySimmedInGraph = (iIt->second.lastSimulatedGraphId == currentGraphId);
            const bool alreadySimmedRev     = (rec.worldRevision != 0u && iIt->second.lastSimulatedRevision.has_value() &&
                                               *iIt->second.lastSimulatedRevision == rec.worldRevision);
            const bool alreadySimmed        = (iIt->second.initialized && !wantReset && (alreadySimmedInGraph || alreadySimmedRev));
            if (wantReset || (rec.simulateThisFrame && !alreadySimmed)) {
                didReset[i] = wantReset;
                willSim[i]  = rec.simulateThisFrame && !alreadySimmedInGraph;
            }
        }

        static constexpr std::array<std::byte, 16> kZero16{};
        const auto dynUploadSpan = combinedDynBytes.empty() ? std::span<const std::byte>{kZero16} : std::span<const std::byte>{combinedDynBytes};
        const auto upDyn         = context.Upload(dynUploadSpan, aurora::BufferUsageFlagBit::STORAGE);
        if (const auto *e = std::get_if<aurora::FrameError>(&upDyn))
            return *e;
        const auto dynBatchRange = std::get<aurora::RasterBufferRange>(upDyn);

        const auto buildEmitterDescs = [&](std::vector<GpuBatchEmitterDesc> &out) {
            out.resize(N);
            for (size_t i = 0u; i < N; ++i) {
                const auto &rec      = records[i];
                const auto &inst     = *instPtrs[i];
                const auto &prog     = progEntries[i];
                auto       &d        = out[i];
                d.frame              = rec.frameHeader;
                d.frame.maxEventsOut = std::min(rec.frameHeader.maxEventsOut, MAX_PARTICLE_EVENTS_PER_FRAME);
                d.pool0[0]           = inst.particleBase;
                d.pool0[1]           = inst.particleBase;
                d.pool0[2]           = inst.slotId * kCounterStrideUints;
                d.pool0[3]           = inst.slotId * kIndirectStrideUints;
                d.pool1[0]           = prog.opOffset;
                d.pool1[1]           = prog.paramOffset;
                d.pool1[2]           = prog.lutRowOffset;
                d.pool1[3]           = dynBases[i];
                d.pool2[0]           = (inst.eventSlice != UINT32_MAX) ? (inst.eventSlice * MAX_PARTICLE_EVENTS_PER_FRAME) : INVALID_PARTICLE_SLOT;
                d.pool2[1]           = simPingPong[i];
                d.pool2[2]           = 0u;
                d.pool2[3]           = 0u;
            }
        };

        const auto uploadEmitters = [&](const std::vector<GpuBatchEmitterDesc> &descs) -> std::variant<aurora::FrameError, aurora::RasterBufferRange> {
            return context.Upload(std::as_bytes(std::span{descs}), aurora::BufferUsageFlagBit::STORAGE);
        };

        // Helper lambdas for single batched wave dispatches.
        const auto dispatchWavePrepareSim = [&](const aurora::RasterBufferRange &emittersRange,
                                                const aurora::RasterBufferRange &waveIdxRange,
                                                uint32_t                         waveCount) -> aurora::FrameOperationResult {
            GpuBatchDispatchParams bp{waveCount, 0u, waveGroupMapCap, 0u};
            const auto             upBp = context.WriteUniform(0u, 0u, std::as_bytes(std::span{&bp, 1}));
            if (const auto *e = std::get_if<aurora::FrameError>(&upBp)) return *e;
            const auto                  hb = std::get<aurora::RasterUniformBinding>(upBp);
            aurora::FrameComputePass    pass;
            aurora::ComputeBindingDraft draft;
            pass.shader       = prepareSimShader;
            pass.profileLabel = "particle.gpu.prepare_sim_batch";
            pass.sideEffect   = true;
            pass.dispatch     = aurora::CmdDispatch{1u, 1u, 1u};
            draft.buffers.push_back({0, 0, hb.range, hb.dynamicOffset, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 1, emittersRange, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 2, waveIdxRange, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 4, {counterPoolBuf.handle, 0, counterPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 6, {waveDispatchArgsBuf.handle, 0, kSingleIndirectBytes}, 0, aurora::FrameAccessMode::WRITE});
            draft.buffers.push_back({0, 7, {waveGroupMapBuf.handle, 0, waveGroupMapBytes}, 0, aurora::FrameAccessMode::WRITE});
            if (const auto r = aurora::SetComputeBindings(pass, std::move(draft)); std::holds_alternative<aurora::FrameError>(r)) return r;
            return context.Compute(std::move(pass));
        };

        const auto dispatchWaveSimulate = [&](const aurora::RasterBufferRange &emittersRange) -> aurora::FrameOperationResult {
            GpuBatchDispatchParams bp{0u, 0u, waveGroupMapCap, 0u};
            const auto             upBp = context.WriteUniform(0u, 0u, std::as_bytes(std::span{&bp, 1}));
            if (const auto *e = std::get_if<aurora::FrameError>(&upBp)) return *e;
            const auto                  hb = std::get<aurora::RasterUniformBinding>(upBp);
            aurora::FrameComputePass    pass;
            aurora::ComputeBindingDraft draft;
            pass.shader       = simulateShader;
            pass.profileLabel = "particle.gpu.simulate_batch";
            pass.sideEffect   = true;
            pass.dispatch     = aurora::ComputeIndirectDispatch{{waveDispatchArgsBuf.handle, 0u, sizeof(aurora::CmdDispatch)}};
            draft.buffers.push_back({0, 0, hb.range, hb.dynamicOffset, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 1, emittersRange, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 2, {waveGroupMapBuf.handle, 0, waveGroupMapBytes}, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 3, {statePoolBuf.handle, 0, statePoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 4, {freePoolBuf.handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 5, {alivePoolBuf[0].handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 6, {alivePoolBuf[1].handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 7, {counterPoolBuf.handle, 0, counterPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 8, {hOpAtlas, 0, activeOpBytes}, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 9, {hParamAtlas, 0, activeParamBytes}, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 10, dynBatchRange, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 11, {hLutAtlas, 0, activeLutBytes}, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 12, {eventPoolBuf.handle, 0, eventPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            if (const auto r = aurora::SetComputeBindings(pass, std::move(draft)); std::holds_alternative<aurora::FrameError>(r)) return r;
            return context.Compute(std::move(pass));
        };

        const auto dispatchWaveBuildDraw = [&](const aurora::RasterBufferRange &emittersRange,
                                               const aurora::RasterBufferRange &waveIdxRange,
                                               uint32_t                         waveCount) -> aurora::FrameOperationResult {
            GpuBatchDispatchParams bp{waveCount, 0u, waveGroupMapCap, 0u};
            const auto             upBp = context.WriteUniform(0u, 0u, std::as_bytes(std::span{&bp, 1}));
            if (const auto *e = std::get_if<aurora::FrameError>(&upBp)) return *e;
            const auto                  hb = std::get<aurora::RasterUniformBinding>(upBp);
            aurora::FrameComputePass    pass;
            aurora::ComputeBindingDraft draft;
            pass.shader       = buildDrawShader;
            pass.profileLabel = "particle.gpu.build_draw_batch";
            pass.sideEffect   = true;
            pass.dispatch     = aurora::CmdDispatch{(waveCount + kWorkgroupSize - 1u) / kWorkgroupSize, 1u, 1u};
            draft.buffers.push_back({0, 0, hb.range, hb.dynamicOffset, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 1, emittersRange, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 2, waveIdxRange, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 4, {counterPoolBuf.handle, 0, counterPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 5, {indirectPoolBuf.handle, 0, indirectPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            if (const auto r = aurora::SetComputeBindings(pass, std::move(draft)); std::holds_alternative<aurora::FrameError>(r)) return r;
            return context.Compute(std::move(pass));
        };

        const auto dispatchWaveSpawn = [&](const aurora::RasterBufferRange &emittersRange,
                                           const std::vector<GpuGroupTask> &spawnTasks) -> aurora::FrameOperationResult {
            if (spawnTasks.empty())
                return aurora::FrameOperationComplete{};
            const auto upMap = context.Upload(std::as_bytes(std::span{spawnTasks}), aurora::BufferUsageFlagBit::STORAGE);
            if (const auto *e = std::get_if<aurora::FrameError>(&upMap)) return *e;
            const auto             mapRange = std::get<aurora::RasterBufferRange>(upMap);
            GpuBatchDispatchParams bp{static_cast<uint32_t>(spawnTasks.size()), 0u, static_cast<uint32_t>(spawnTasks.size()), 0u};
            const auto             upBp = context.WriteUniform(0u, 0u, std::as_bytes(std::span{&bp, 1}));
            if (const auto *e = std::get_if<aurora::FrameError>(&upBp)) return *e;
            const auto                  hb = std::get<aurora::RasterUniformBinding>(upBp);
            aurora::FrameComputePass    pass;
            aurora::ComputeBindingDraft draft;
            pass.shader       = spawnShader;
            pass.profileLabel = "particle.gpu.spawn_batch";
            pass.sideEffect   = true;
            pass.dispatch     = aurora::CmdDispatch{static_cast<uint32_t>(spawnTasks.size()), 1u, 1u};
            draft.buffers.push_back({0, 0, hb.range, hb.dynamicOffset, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 1, emittersRange, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 2, mapRange, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 3, {statePoolBuf.handle, 0, statePoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 4, {freePoolBuf.handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 5, {alivePoolBuf[0].handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 6, {alivePoolBuf[1].handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 7, {counterPoolBuf.handle, 0, counterPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 8, {hOpAtlas, 0, activeOpBytes}, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 9, {hParamAtlas, 0, activeParamBytes}, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 10, dynBatchRange, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 11, {hLutAtlas, 0, activeLutBytes}, 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 12, {eventPoolBuf.handle, 0, eventPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            if (const auto r = aurora::SetComputeBindings(pass, std::move(draft)); std::holds_alternative<aurora::FrameError>(r)) return r;
            return context.Compute(std::move(pass));
        };

        // 4. Batched Reset (1 single CSInitFreeList dispatch for all resetting emitters).
        std::vector<GpuGroupTask> initTasks;
        std::vector<uint32_t>     warmEmitters;
        uint32_t                  maxWarmSteps = 0u;
        for (size_t i = 0u; i < N; ++i) {
            if (!didReset[i])
                continue;
            simPingPong[i]       = 0u;
            const uint32_t cap   = instPtrs[i]->capacity;
            const uint32_t groups = (cap + kWorkgroupSize - 1u) / kWorkgroupSize;
            for (uint32_t g = 0u; g < groups; ++g)
                initTasks.push_back({static_cast<uint32_t>(i), g * kWorkgroupSize, cap, 0u});
            if (records[i].warmupSubsteps > 0u && records[i].warmupSubDt > 0.f) {
                const uint32_t steps = std::min(records[i].warmupSubsteps, 12u);
                warmEmitters.push_back(static_cast<uint32_t>(i));
                maxWarmSteps = std::max(maxWarmSteps, steps);
            }
        }

        std::vector<GpuBatchEmitterDesc> emitterDescs;
        if (!initTasks.empty()) {
            buildEmitterDescs(emitterDescs);
            const auto upEm = uploadEmitters(emitterDescs);
            if (const auto *e = std::get_if<aurora::FrameError>(&upEm)) return *e;
            const auto upMap = context.Upload(std::as_bytes(std::span{initTasks}), aurora::BufferUsageFlagBit::STORAGE);
            if (const auto *e = std::get_if<aurora::FrameError>(&upMap)) return *e;
            GpuBatchDispatchParams bp{static_cast<uint32_t>(initTasks.size()), 0u, static_cast<uint32_t>(initTasks.size()), 0u};
            const auto             upBp = context.WriteUniform(0u, 0u, std::as_bytes(std::span{&bp, 1}));
            if (const auto *e = std::get_if<aurora::FrameError>(&upBp)) return *e;
            const auto                  hb = std::get<aurora::RasterUniformBinding>(upBp);
            aurora::FrameComputePass    pass;
            aurora::ComputeBindingDraft draft;
            pass.shader       = initFreeListShader;
            pass.profileLabel = "particle.gpu.init_batch";
            pass.sideEffect   = true;
            pass.dispatch     = aurora::CmdDispatch{static_cast<uint32_t>(initTasks.size()), 1u, 1u};
            draft.buffers.push_back({0, 0, hb.range, hb.dynamicOffset, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 1, std::get<aurora::RasterBufferRange>(upEm), 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 2, std::get<aurora::RasterBufferRange>(upMap), 0, aurora::FrameAccessMode::READ});
            draft.buffers.push_back({0, 3, {statePoolBuf.handle, 0, statePoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 4, {freePoolBuf.handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 5, {alivePoolBuf[0].handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 6, {alivePoolBuf[1].handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 7, {counterPoolBuf.handle, 0, counterPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            draft.buffers.push_back({0, 8, {indirectPoolBuf.handle, 0, indirectPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
            if (const auto r = aurora::SetComputeBindings(pass, std::move(draft)); std::holds_alternative<aurora::FrameError>(r)) return r;
            if (const auto r = context.Compute(std::move(pass)); std::holds_alternative<aurora::FrameError>(r)) return r;
        }

        // 5. Batched Warmup (only runs on reset frame 0, shared across all warming emitters simultaneously).
        if (!warmEmitters.empty() && maxWarmSteps > 0u) {
            for (uint32_t s = 0u; s < maxWarmSteps; ++s) {
                std::vector<uint32_t>     stepWave;
                std::vector<GpuGroupTask> spawnTasks;
                buildEmitterDescs(emitterDescs);
                for (const uint32_t idx : warmEmitters) {
                    const uint32_t rawSteps = std::min(records[idx].warmupSubsteps, 32u);
                    const uint32_t steps    = std::min(rawSteps, 12u);
                    if (s >= steps)
                        continue;
                    const float stepDt = records[idx].warmupSubDt * (static_cast<float>(rawSteps) / static_cast<float>(steps));
                    const float baseDt = records[idx].frameHeader.emitterVelocityDt.w > 1e-5f ? records[idx].frameHeader.emitterVelocityDt.w : stepDt;
                    auto       &d      = emitterDescs[idx];
                    d.frame.emitterVelocityDt.w = stepDt;
                    d.frame.frameSeed           = records[idx].frameHeader.frameSeed ^ ((s + 1u) * 0x9e3779b9u);
                    uint32_t warmSpawn          = 0u;
                    if (records[idx].frameHeader.spawnCount > 0u) {
                        const float maxCapF = static_cast<float>(instPtrs[idx]->capacity);
                        const float rawSc   = static_cast<float>(records[idx].frameHeader.spawnCount) * (stepDt / baseDt);
                        const float clamped = std::isfinite(rawSc) ? std::clamp(rawSc, 1.f, maxCapF) : 1.f;
                        warmSpawn           = std::clamp(static_cast<uint32_t>(clamped + 0.5f), 1u, instPtrs[idx]->capacity);
                    }
                    d.frame.spawnCount = warmSpawn;
                    stepWave.push_back(idx);
                    const uint32_t groups = (warmSpawn + kWorkgroupSize - 1u) / kWorkgroupSize;
                    for (uint32_t g = 0u; g < groups; ++g)
                        spawnTasks.push_back({idx, g * kWorkgroupSize, warmSpawn, 0u});
                }
                if (stepWave.empty())
                    continue;
                const auto upEm = uploadEmitters(emitterDescs);
                if (const auto *e = std::get_if<aurora::FrameError>(&upEm)) return *e;
                const auto upWi = context.Upload(std::as_bytes(std::span{stepWave}), aurora::BufferUsageFlagBit::STORAGE);
                if (const auto *e = std::get_if<aurora::FrameError>(&upWi)) return *e;
                const auto emRange = std::get<aurora::RasterBufferRange>(upEm);
                const auto wiRange = std::get<aurora::RasterBufferRange>(upWi);
                if (const auto r = dispatchWaveSpawn(emRange, spawnTasks); std::holds_alternative<aurora::FrameError>(r)) return r;
                if (const auto r = dispatchWavePrepareSim(emRange, wiRange, static_cast<uint32_t>(stepWave.size()));
                    std::holds_alternative<aurora::FrameError>(r))
                    return r;
                if (const auto r = dispatchWaveSimulate(emRange); std::holds_alternative<aurora::FrameError>(r)) return r;
                if (const auto r = dispatchWaveBuildDraw(emRange, wiRange, static_cast<uint32_t>(stepWave.size()));
                    std::holds_alternative<aurora::FrameError>(r))
                    return r;
                for (const uint32_t idx : stepWave)
                    simPingPong[idx] ^= 1u;
            }
        }

        // 6. Partition simulating emitters into topological waves via Kahn's algorithm (cycles are broken safely).
        std::vector<std::vector<uint32_t>> dagChildren(N);
        std::vector<uint32_t>              inDegree(N, 0u);
        for (size_t i = 0u; i < N; ++i) {
            if (!willSim[i])
                continue;
            std::vector<uint32_t> seenParents;
            for (const auto &link : records[i].incomingSubEmitters) {
                if (!link.sourceInstanceId)
                    continue;
                const auto pIt = idToRecIdx.find(link.sourceInstanceId);
                if (pIt == idToRecIdx.end() || pIt->second == i || !willSim[pIt->second])
                    continue;
                if (std::find(seenParents.begin(), seenParents.end(), pIt->second) != seenParents.end())
                    continue;
                seenParents.push_back(pIt->second);
                dagChildren[pIt->second].push_back(static_cast<uint32_t>(i));
                ++inDegree[i];
            }
        }

        std::vector<uint32_t> waveDepth(N, 0u);
        std::deque<uint32_t>  topoQueue;
        for (size_t i = 0u; i < N; ++i) {
            if (willSim[i] && inDegree[i] == 0u)
                topoQueue.push_back(static_cast<uint32_t>(i));
        }
        uint32_t maxAcyclicWave = 0u;
        while (!topoQueue.empty()) {
            const uint32_t u = topoQueue.front();
            topoQueue.pop_front();
            maxAcyclicWave = std::max(maxAcyclicWave, waveDepth[u]);
            for (const uint32_t v : dagChildren[u]) {
                waveDepth[v] = std::max(waveDepth[v], waveDepth[u] + 1u);
                if (--inDegree[v] == 0u)
                    topoQueue.push_back(v);
            }
        }
        for (size_t i = 0u; i < N; ++i) {
            if (willSim[i] && inDegree[i] > 0u)
                waveDepth[i] = maxAcyclicWave + 1u;
        }

        uint32_t              maxWave = 0u;
        std::vector<uint32_t> eventResetEmitters;
        bool                  anySimulating = false;
        for (size_t i = 0u; i < N; ++i) {
            if (!willSim[i])
                continue;
            anySimulating = true;
            maxWave       = std::max(maxWave, waveDepth[i]);
            if (records[i].frameHeader.eventTriggerMask != 0u && instPtrs[i]->eventSlice != UINT32_MAX)
                eventResetEmitters.push_back(static_cast<uint32_t>(i));
        }

        std::vector<bool> didSimThisFrame(N, false);
        if (anySimulating) {
            // Reset eventCountOut for all event-emitting emitters in 1 single batched pass.
            if (!eventResetEmitters.empty()) {
                buildEmitterDescs(emitterDescs);
                const auto upEm = uploadEmitters(emitterDescs);
                if (const auto *e = std::get_if<aurora::FrameError>(&upEm)) return *e;
                const auto upWi = context.Upload(std::as_bytes(std::span{eventResetEmitters}), aurora::BufferUsageFlagBit::STORAGE);
                if (const auto *e = std::get_if<aurora::FrameError>(&upWi)) return *e;
                const uint32_t         cnt = static_cast<uint32_t>(eventResetEmitters.size());
                GpuBatchDispatchParams bp{cnt, 0u, waveGroupMapCap, 0u};
                const auto             upBp = context.WriteUniform(0u, 0u, std::as_bytes(std::span{&bp, 1}));
                if (const auto *e = std::get_if<aurora::FrameError>(&upBp)) return *e;
                const auto                  hb = std::get<aurora::RasterUniformBinding>(upBp);
                aurora::FrameComputePass    pass;
                aurora::ComputeBindingDraft draft;
                pass.shader       = beginStepShader;
                pass.profileLabel = "particle.gpu.begin_step_batch";
                pass.sideEffect   = true;
                pass.dispatch     = aurora::CmdDispatch{(cnt + kWorkgroupSize - 1u) / kWorkgroupSize, 1u, 1u};
                draft.buffers.push_back({0, 0, hb.range, hb.dynamicOffset, aurora::FrameAccessMode::READ});
                draft.buffers.push_back({0, 1, std::get<aurora::RasterBufferRange>(upEm), 0, aurora::FrameAccessMode::READ});
                draft.buffers.push_back({0, 2, std::get<aurora::RasterBufferRange>(upWi), 0, aurora::FrameAccessMode::READ});
                draft.buffers.push_back({0, 4, {counterPoolBuf.handle, 0, counterPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                if (const auto r = aurora::SetComputeBindings(pass, std::move(draft)); std::holds_alternative<aurora::FrameError>(r)) return r;
                if (const auto r = context.Compute(std::move(pass)); std::holds_alternative<aurora::FrameError>(r)) return r;
            }

            // Execute each topological wave in O(1) batched dispatches.
            for (uint32_t w = 0u; w <= maxWave; ++w) {
                std::vector<uint32_t> waveIndices;
                float                 maxWaveDt = 0.f;
                for (size_t i = 0u; i < N; ++i) {
                    if (willSim[i] && waveDepth[i] == w) {
                        waveIndices.push_back(static_cast<uint32_t>(i));
                        const float clampedDt = std::min(std::max(0.f, records[i].frameHeader.emitterVelocityDt.w), 0.066f);
                        maxWaveDt             = std::max(maxWaveDt, clampedDt);
                    }
                }
                if (waveIndices.empty())
                    continue;

                const uint32_t substeps = (maxWaveDt > 0.050f) ? 2u : 1u;
                const auto     upWi     = context.Upload(std::as_bytes(std::span{waveIndices}), aurora::BufferUsageFlagBit::STORAGE);
                if (const auto *e = std::get_if<aurora::FrameError>(&upWi)) return *e;
                const auto wiRange = std::get<aurora::RasterBufferRange>(upWi);

                for (uint32_t s = 0u; s < substeps; ++s) {
                    buildEmitterDescs(emitterDescs);
                    std::vector<GpuGroupTask>           spawnTasks;
                    std::vector<GpuBatchSubEmitterLink> subLinks;
                    std::vector<std::byte>              cpuEventsBlob;

                    for (const uint32_t idx : waveIndices) {
                        const auto &rec       = records[idx];
                        const float clampedDt = std::min(std::max(0.f, rec.frameHeader.emitterVelocityDt.w), 0.066f);
                        auto       &d         = emitterDescs[idx];
                        d.frame.emitterVelocityDt.w = clampedDt / static_cast<float>(substeps);
                        d.frame.spawnCount          = (s == 0u) ? rec.frameHeader.spawnCount : 0u;
                        d.frame.frameSeed           = rec.frameHeader.frameSeed ^ (s * 0x9e3779b9u);

                        if (s == 0u && d.frame.spawnCount > 0u) {
                            const uint32_t groups = (d.frame.spawnCount + kWorkgroupSize - 1u) / kWorkgroupSize;
                            for (uint32_t g = 0u; g < groups; ++g)
                                spawnTasks.push_back({idx, g * kWorkgroupSize, d.frame.spawnCount, 0u});
                        }

                        if (s == 0u && !rec.incomingSubEmitters.empty()) {
                            for (const auto &link : rec.incomingSubEmitters) {
                                if (link.sourceInstanceId) {
                                    const auto parentRecIt = idToRecIdx.find(link.sourceInstanceId);
                                    if (parentRecIt == idToRecIdx.end() || parentRecIt->second == idx || !willSim[parentRecIt->second] ||
                                        waveDepth[parentRecIt->second] >= waveDepth[idx])
                                        continue;
                                    const auto &parentInst = *instPtrs[parentRecIt->second];
                                    if ((!parentInst.initialized && !didReset[parentRecIt->second]) || parentInst.eventSlice == UINT32_MAX)
                                        continue;
                                    GpuBatchSubEmitterLink bl;
                                    bl.rule            = link.header;
                                    bl.rule.eventCount = (link.header.eventCount > 0u)
                                                             ? std::min(link.header.eventCount, MAX_PARTICLE_EVENTS_PER_FRAME)
                                                             : MAX_PARTICLE_EVENTS_PER_FRAME;
                                    bl.routing[0]      = idx;
                                    bl.routing[1]      = parentInst.slotId * kCounterStrideUints;
                                    bl.routing[2]      = parentInst.eventSlice * MAX_PARTICLE_EVENTS_PER_FRAME;
                                    bl.routing[3]      = 1u; // GPU parent count from gCounters[srcCounterBase + 3]
                                    bl.extra[0]        = 0u;
                                    bl.extra[1]        = 0u; // Uncapped before trigger/probability filter; shader bounds by waveGroupMapCap
                                    subLinks.push_back(bl);
                                } else if (!link.cpuEventBytes.empty()) {
                                    const uint32_t evCount = static_cast<uint32_t>(link.cpuEventBytes.size() / kEventBytes);
                                    if (evCount == 0u)
                                        continue;
                                    const uint32_t cpuOff = static_cast<uint32_t>(cpuEventsBlob.size() / kEventBytes);
                                    const size_t   start  = cpuEventsBlob.size();
                                    cpuEventsBlob.resize(start + link.cpuEventBytes.size());
                                    std::memcpy(cpuEventsBlob.data() + start, link.cpuEventBytes.data(), link.cpuEventBytes.size());

                                    GpuBatchSubEmitterLink bl;
                                    bl.rule            = link.header;
                                    bl.rule.eventCount = evCount;
                                    bl.routing[0]      = idx;
                                    bl.routing[1]      = 0u;
                                    bl.routing[2]      = 0u;
                                    bl.routing[3]      = 0u; // CPU count
                                    bl.extra[0]        = cpuOff;
                                    bl.extra[1]        = 0u;
                                    subLinks.push_back(bl);
                                }
                            }
                        }
                    }

                    const auto upEm = uploadEmitters(emitterDescs);
                    if (const auto *e = std::get_if<aurora::FrameError>(&upEm)) return *e;
                    const auto emRange = std::get<aurora::RasterBufferRange>(upEm);

                    if (const auto r = dispatchWaveSpawn(emRange, spawnTasks); std::holds_alternative<aurora::FrameError>(r))
                        return r;

                    if (!subLinks.empty()) {
                        const auto upLinks = context.Upload(std::as_bytes(std::span{subLinks}), aurora::BufferUsageFlagBit::STORAGE);
                        if (const auto *e = std::get_if<aurora::FrameError>(&upLinks)) return *e;
                        const auto linksRange = std::get<aurora::RasterBufferRange>(upLinks);

                        aurora::RasterBufferRange cpuEvRange = dummyRange;
                        if (!cpuEventsBlob.empty()) {
                            const auto upCpuEv = context.Upload(cpuEventsBlob, aurora::BufferUsageFlagBit::STORAGE);
                            if (const auto *e = std::get_if<aurora::FrameError>(&upCpuEv)) return *e;
                            cpuEvRange = std::get<aurora::RasterBufferRange>(upCpuEv);
                        }

                        GpuBatchDispatchParams prepBp{static_cast<uint32_t>(subLinks.size()), 0u, waveGroupMapCap, 0u};
                        const auto             upPrepBp = context.WriteUniform(0u, 0u, std::as_bytes(std::span{&prepBp, 1}));
                        if (const auto *e = std::get_if<aurora::FrameError>(&upPrepBp)) return *e;
                        const auto prepHb = std::get<aurora::RasterUniformBinding>(upPrepBp);

                        {
                            aurora::FrameComputePass    prepPass;
                            aurora::ComputeBindingDraft prepDraft;
                            prepPass.shader       = prepareEventSpawnShader;
                            prepPass.profileLabel = "particle.gpu.prepare_sub_spawn_batch";
                            prepPass.sideEffect   = true;
                            prepPass.dispatch     = aurora::CmdDispatch{1u, 1u, 1u};
                            prepDraft.buffers.push_back({0, 0, prepHb.range, prepHb.dynamicOffset, aurora::FrameAccessMode::READ});
                            prepDraft.buffers.push_back({0, 3, linksRange, 0, aurora::FrameAccessMode::READ});
                            prepDraft.buffers.push_back({0, 4, {counterPoolBuf.handle, 0, counterPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                            prepDraft.buffers.push_back({0, 6, {waveDispatchArgsBuf.handle, 0, kSingleIndirectBytes}, 0, aurora::FrameAccessMode::WRITE});
                            prepDraft.buffers.push_back({0, 7, {waveGroupMapBuf.handle, 0, waveGroupMapBytes}, 0, aurora::FrameAccessMode::WRITE});
                            if (const auto r = aurora::SetComputeBindings(prepPass, std::move(prepDraft)); std::holds_alternative<aurora::FrameError>(r))
                                return r;
                            if (const auto r = context.Compute(std::move(prepPass)); std::holds_alternative<aurora::FrameError>(r))
                                return r;
                        }
                        {
                            aurora::FrameComputePass    evPass;
                            aurora::ComputeBindingDraft evDraft;
                            evPass.shader       = spawnFromEventsShader;
                            evPass.profileLabel = "particle.gpu.spawn_from_events_batch";
                            evPass.sideEffect   = true;
                            evPass.dispatch     = aurora::ComputeIndirectDispatch{{waveDispatchArgsBuf.handle, 0u, sizeof(aurora::CmdDispatch)}};
                            evDraft.buffers.push_back({0, 0, prepHb.range, prepHb.dynamicOffset, aurora::FrameAccessMode::READ});
                            evDraft.buffers.push_back({0, 1, emRange, 0, aurora::FrameAccessMode::READ});
                            evDraft.buffers.push_back({0, 2, {waveGroupMapBuf.handle, 0, waveGroupMapBytes}, 0, aurora::FrameAccessMode::READ});
                            evDraft.buffers.push_back({0, 3, {statePoolBuf.handle, 0, statePoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                            evDraft.buffers.push_back({0, 4, {freePoolBuf.handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                            evDraft.buffers.push_back({0, 5, {alivePoolBuf[0].handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                            evDraft.buffers.push_back({0, 6, {alivePoolBuf[1].handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                            evDraft.buffers.push_back({0, 7, {counterPoolBuf.handle, 0, counterPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                            evDraft.buffers.push_back({0, 8, {hOpAtlas, 0, activeOpBytes}, 0, aurora::FrameAccessMode::READ});
                            evDraft.buffers.push_back({0, 9, {hParamAtlas, 0, activeParamBytes}, 0, aurora::FrameAccessMode::READ});
                            evDraft.buffers.push_back({0, 10, dynBatchRange, 0, aurora::FrameAccessMode::READ});
                            evDraft.buffers.push_back({0, 11, {hLutAtlas, 0, activeLutBytes}, 0, aurora::FrameAccessMode::READ});
                            evDraft.buffers.push_back({0, 12, {eventPoolBuf.handle, 0, eventPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                            evDraft.buffers.push_back({0, 13, linksRange, 0, aurora::FrameAccessMode::READ});
                            evDraft.buffers.push_back({0, 14, cpuEvRange, 0, aurora::FrameAccessMode::READ});
                            if (const auto r = aurora::SetComputeBindings(evPass, std::move(evDraft)); std::holds_alternative<aurora::FrameError>(r))
                                return r;
                            if (const auto r = context.Compute(std::move(evPass)); std::holds_alternative<aurora::FrameError>(r))
                                return r;
                        }
                    }

                    if (const auto r = dispatchWavePrepareSim(emRange, wiRange, static_cast<uint32_t>(waveIndices.size()));
                        std::holds_alternative<aurora::FrameError>(r))
                        return r;
                    if (const auto r = dispatchWaveSimulate(emRange); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                    if (const auto r = dispatchWaveBuildDraw(emRange, wiRange, static_cast<uint32_t>(waveIndices.size()));
                        std::holds_alternative<aurora::FrameError>(r))
                        return r;

                    for (const uint32_t idx : waveIndices)
                        simPingPong[idx] ^= 1u;
                }

                for (const uint32_t idx : waveIndices)
                    didSimThisFrame[idx] = true;
            }
        }

        // 6b. Batched per-mesh-renderer indirect draw argument update (1 dispatch when any GPU mesh renderer needs refresh).
        std::vector<GpuGroupTask>    meshDrawTasks;
        std::vector<MeshSlotAlloc *> builtMeshSlots;
        if (meshIndirectPoolBuf.buf) {
            if (const auto r = importAndPreparePool(meshIndirectPoolBuf, "particle.gpu.mesh_indirect_grow_copy");
                std::holds_alternative<aurora::FrameError>(r))
                return r;
            for (size_t i = 0u; i < N; ++i) {
                const auto &rec  = records[i];
                auto       &inst = *instPtrs[i];
                for (size_t rIdx = 0u; rIdx < rec.renderers.size() && rIdx < inst.meshSlots.size(); ++rIdx) {
                    if (rec.renderers[rIdx].type != ParticleRendererType::MESH)
                        continue;
                    auto &mSlot = inst.meshSlots[rIdx];
                    if (mSlot.drawArgsSlot == UINT32_MAX)
                        continue;
                    if (didSimThisFrame[i] || didReset[i] || mSlot.dirty) {
                        meshDrawTasks.push_back({inst.slotId * kCounterStrideUints, mSlot.drawArgsSlot, mSlot.vertexCount, inst.capacity});
                        builtMeshSlots.push_back(&mSlot);
                    }
                }
            }
            if (!meshDrawTasks.empty()) {
                const auto upTasks = context.Upload(std::as_bytes(std::span{meshDrawTasks}), aurora::BufferUsageFlagBit::STORAGE);
                if (const auto *e = std::get_if<aurora::FrameError>(&upTasks)) return *e;
                const uint32_t         cnt = static_cast<uint32_t>(meshDrawTasks.size());
                GpuBatchDispatchParams bp{cnt, 0u, cnt, 0u};
                const auto             upBp = context.WriteUniform(0u, 0u, std::as_bytes(std::span{&bp, 1}));
                if (const auto *e = std::get_if<aurora::FrameError>(&upBp)) return *e;
                const auto                  hb = std::get<aurora::RasterUniformBinding>(upBp);
                aurora::FrameComputePass    pass;
                aurora::ComputeBindingDraft draft;
                pass.shader       = buildMeshDrawShader;
                pass.profileLabel = "particle.gpu.build_mesh_draw_batch";
                pass.sideEffect   = true;
                pass.dispatch     = aurora::CmdDispatch{(cnt + kWorkgroupSize - 1u) / kWorkgroupSize, 1u, 1u};
                draft.buffers.push_back({0, 0, hb.range, hb.dynamicOffset, aurora::FrameAccessMode::READ});
                draft.buffers.push_back({0, 4, {counterPoolBuf.handle, 0, counterPoolBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                draft.buffers.push_back({0, 5, {meshIndirectPoolBuf.handle, 0, meshIndirectPoolBuf.bytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                draft.buffers.push_back({0, 8, std::get<aurora::RasterBufferRange>(upTasks), 0, aurora::FrameAccessMode::READ});
                if (const auto r = aurora::SetComputeBindings(pass, std::move(draft)); std::holds_alternative<aurora::FrameError>(r)) return r;
                if (const auto r = context.Compute(std::move(pass)); std::holds_alternative<aurora::FrameError>(r)) return r;
            }
        }

        // 7. Batched GPU Ribbon Trail Update & Build (2 dispatches total for all GPU ribbon renderers in the frame).
        std::vector<GpuBatchRibbonDesc> ribbonDescs;
        std::vector<GpuGroupTask>       ribbonClearTasks;
        std::vector<RibbonSlotAlloc *>  builtRibbonSlots;

        for (size_t i = 0u; i < N; ++i) {
            const auto &rec  = records[i];
            auto       &inst = *instPtrs[i];
            for (size_t rIdx = 0u; rIdx < rec.renderers.size(); ++rIdx) {
                const auto &r = rec.renderers[rIdx];
                if (r.type != ParticleRendererType::RIBBON || rIdx >= inst.ribbonSlots.size())
                    continue;
                auto &rSlot = inst.ribbonSlots[rIdx];
                if (rSlot.drawArgsSlot == UINT32_MAX || rSlot.builtGraphId == currentGraphId)
                    continue;

                GpuRibbonRenderParams ribbonCfg;
                if (!r.paramBlockBytes.empty())
                    (void)ReadGpuParamBlock(r.paramBlockBytes, 0u, ribbonCfg);

                const float        minSeg = std::max(1e-4f, ribbonCfg.motionEmissive.x);
                GpuBatchRibbonDesc rd;
                rd.emitterToWorld = rec.frameHeader.emitterToWorld;
                rd.cfg0           = {std::max(0.002f, ribbonCfg.widthTessFace.x * 0.5f), minSeg * minSeg, ribbonCfg.uvAndTaper.z,
                                     ribbonCfg.uvAndTaper.w};
                rd.cfg1           = {ribbonCfg.widthTessFace.w, std::max(0.01f, ribbonCfg.uvAndTaper.x),
                                     ribbonCfg.uvAndTaper.y * rec.frameHeader.timing.y, std::max(0.f, ribbonCfg.motionEmissive.y)};
                rd.counts[0]      = inst.capacity;
                rd.counts[1]      = rSlot.maxPoints;
                rd.counts[2]      = (static_cast<ParticleSimSpace>(rec.frameHeader.simSpace) == ParticleSimSpace::LOCAL) ? 1u : 0u;
                rd.counts[3]      = (didSimThisFrame[i] || didReset[i] || !rSlot.initialized) ? 1u : 0u;
                rd.pool[0]        = inst.particleBase;
                rd.pool[1]        = inst.particleBase;
                rd.pool[2]        = inst.slotId * kCounterStrideUints;
                rd.pool[3]        = simPingPong[i];
                rd.ribbonPool[0]  = rSlot.metaBase;
                rd.ribbonPool[1]  = rSlot.pointsBase;
                rd.ribbonPool[2]  = rSlot.segmentsBase;
                rd.ribbonPool[3]  = rSlot.drawArgsSlot;

                const uint32_t rbIdx = static_cast<uint32_t>(ribbonDescs.size());
                ribbonDescs.push_back(rd);
                builtRibbonSlots.push_back(&rSlot);
                if (!rSlot.initialized || didReset[i]) {
                    const uint32_t groups = (inst.capacity + kWorkgroupSize - 1u) / kWorkgroupSize;
                    for (uint32_t g = 0u; g < groups; ++g)
                        ribbonClearTasks.push_back({rbIdx, g * kWorkgroupSize, inst.capacity, 0u});
                }
            }
        }

        if (ribbonMetaPoolBuf.buf != nullptr) {
            if (const auto r = importAndPreparePool(ribbonMetaPoolBuf, "particle.gpu.ribbon_meta_grow_copy");
                std::holds_alternative<aurora::FrameError>(r))
                return r;
            if (const auto r = importAndPreparePool(ribbonPointsPoolBuf, "particle.gpu.ribbon_pts_grow_copy");
                std::holds_alternative<aurora::FrameError>(r))
                return r;
            if (const auto r = importAndPreparePool(ribbonSegmentsPoolBuf, "particle.gpu.ribbon_seg_grow_copy");
                std::holds_alternative<aurora::FrameError>(r))
                return r;
            if (const auto r = importAndPreparePool(ribbonDrawArgsPoolBuf, "particle.gpu.ribbon_draw_grow_copy");
                std::holds_alternative<aurora::FrameError>(r))
                return r;
            if (const auto r = importScratch(ribbonDispatchArgsBuf); std::holds_alternative<aurora::FrameError>(r)) return r;
            if (const auto r = importScratch(ribbonGroupMapBuf); std::holds_alternative<aurora::FrameError>(r)) return r;

            const uint64_t ribMetaBytes   = ribbonMetaPoolBuf.bytes;
            const uint64_t ribPtsBytes    = ribbonPointsPoolBuf.bytes;
            const uint64_t ribSegsBytes   = ribbonSegmentsPoolBuf.bytes;
            const uint64_t ribDrawBytes   = ribbonDrawArgsPoolBuf.bytes;
            const uint64_t ribGrpMapBytes = ribbonGroupMapBuf.bytes;

            if (!ribbonDescs.empty()) {
                const auto upRib = context.Upload(std::as_bytes(std::span{ribbonDescs}), aurora::BufferUsageFlagBit::STORAGE);
                if (const auto *e = std::get_if<aurora::FrameError>(&upRib)) return *e;
                const auto ribRange = std::get<aurora::RasterBufferRange>(upRib);

                if (!ribbonClearTasks.empty()) {
                    const auto upClrMap = context.Upload(std::as_bytes(std::span{ribbonClearTasks}), aurora::BufferUsageFlagBit::STORAGE);
                    if (const auto *e = std::get_if<aurora::FrameError>(&upClrMap)) return *e;
                    GpuBatchDispatchParams clrBp{static_cast<uint32_t>(ribbonClearTasks.size()), 0u, static_cast<uint32_t>(ribbonClearTasks.size()), 0u};
                    const auto             upClrBp = context.WriteUniform(0u, 0u, std::as_bytes(std::span{&clrBp, 1}));
                    if (const auto *e = std::get_if<aurora::FrameError>(&upClrBp)) return *e;
                    const auto                  clrHb = std::get<aurora::RasterUniformBinding>(upClrBp);
                    aurora::FrameComputePass    clrPass;
                    aurora::ComputeBindingDraft clrDraft;
                    clrPass.shader       = clearTrailsShader;
                    clrPass.profileLabel = "particle.gpu.ribbon_clear_batch";
                    clrPass.sideEffect   = true;
                    clrPass.dispatch     = aurora::CmdDispatch{static_cast<uint32_t>(ribbonClearTasks.size()), 1u, 1u};
                    clrDraft.buffers.push_back({0, 0, clrHb.range, clrHb.dynamicOffset, aurora::FrameAccessMode::READ});
                    clrDraft.buffers.push_back({0, 1, ribRange, 0, aurora::FrameAccessMode::READ});
                    clrDraft.buffers.push_back({0, 6, {ribbonMetaPoolBuf.handle, 0, ribMetaBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                    clrDraft.buffers.push_back({0, 7, {ribbonPointsPoolBuf.handle, 0, ribPtsBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                    clrDraft.buffers.push_back({0, 9, {ribbonDrawArgsPoolBuf.handle, 0, ribDrawBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                    clrDraft.buffers.push_back({0, 12, std::get<aurora::RasterBufferRange>(upClrMap), 0, aurora::FrameAccessMode::READ});
                    if (const auto r = aurora::SetComputeBindings(clrPass, std::move(clrDraft)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                    if (const auto r = context.Compute(std::move(clrPass)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                }

                GpuBatchDispatchParams ribBp{static_cast<uint32_t>(ribbonDescs.size()), 0u, ribbonGroupMapCap, 0u};
                const auto             upRibBp = context.WriteUniform(0u, 0u, std::as_bytes(std::span{&ribBp, 1}));
                if (const auto *e = std::get_if<aurora::FrameError>(&upRibBp)) return *e;
                const auto ribHb = std::get<aurora::RasterUniformBinding>(upRibBp);

                {
                    aurora::FrameComputePass    prepPass;
                    aurora::ComputeBindingDraft prepDraft;
                    prepPass.shader       = prepareRibbonShader;
                    prepPass.profileLabel = "particle.gpu.ribbon_prepare_batch";
                    prepPass.sideEffect   = true;
                    prepPass.dispatch     = aurora::CmdDispatch{1u, 1u, 1u};
                    prepDraft.buffers.push_back({0, 0, ribHb.range, ribHb.dynamicOffset, aurora::FrameAccessMode::READ});
                    prepDraft.buffers.push_back({0, 1, ribRange, 0, aurora::FrameAccessMode::READ});
                    prepDraft.buffers.push_back({0, 5, {counterPoolBuf.handle, 0, counterPoolBytes}, 0, aurora::FrameAccessMode::READ});
                    prepDraft.buffers.push_back({0, 9, {ribbonDrawArgsPoolBuf.handle, 0, ribDrawBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                    prepDraft.buffers.push_back({0, 10, {ribbonDispatchArgsBuf.handle, 0, kSingleIndirectBytes}, 0, aurora::FrameAccessMode::WRITE});
                    prepDraft.buffers.push_back({0, 11, {ribbonGroupMapBuf.handle, 0, ribGrpMapBytes}, 0, aurora::FrameAccessMode::WRITE});
                    if (const auto r = aurora::SetComputeBindings(prepPass, std::move(prepDraft)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                    if (const auto r = context.Compute(std::move(prepPass)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                }
                {
                    aurora::FrameComputePass    updPass;
                    aurora::ComputeBindingDraft updDraft;
                    updPass.shader       = updateAndBuildRibbonShader;
                    updPass.profileLabel = "particle.gpu.ribbon_build_batch";
                    updPass.sideEffect   = true;
                    updPass.dispatch     = aurora::ComputeIndirectDispatch{{ribbonDispatchArgsBuf.handle, 0u, sizeof(aurora::CmdDispatch)}};
                    updDraft.buffers.push_back({0, 0, ribHb.range, ribHb.dynamicOffset, aurora::FrameAccessMode::READ});
                    updDraft.buffers.push_back({0, 1, ribRange, 0, aurora::FrameAccessMode::READ});
                    updDraft.buffers.push_back({0, 2, {statePoolBuf.handle, 0, statePoolBytes}, 0, aurora::FrameAccessMode::READ});
                    updDraft.buffers.push_back({0, 3, {alivePoolBuf[0].handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ});
                    updDraft.buffers.push_back({0, 4, {alivePoolBuf[1].handle, 0, indexPoolBytes}, 0, aurora::FrameAccessMode::READ});
                    updDraft.buffers.push_back({0, 6, {ribbonMetaPoolBuf.handle, 0, ribMetaBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                    updDraft.buffers.push_back({0, 7, {ribbonPointsPoolBuf.handle, 0, ribPtsBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                    updDraft.buffers.push_back({0, 8, {ribbonSegmentsPoolBuf.handle, 0, ribSegsBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                    updDraft.buffers.push_back({0, 9, {ribbonDrawArgsPoolBuf.handle, 0, ribDrawBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                    updDraft.buffers.push_back({0, 12, {ribbonGroupMapBuf.handle, 0, ribGrpMapBytes}, 0, aurora::FrameAccessMode::READ});
                    if (const auto r = aurora::SetComputeBindings(updPass, std::move(updDraft)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                    if (const auto r = context.Compute(std::move(updPass)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                }
            }
        }

        // 8. Build per-emitter ParticleRenderDataBindings (256B-aligned sub-ranges into global pools).
        std::vector<ParticleRenderDataBinding> builtBindings(N);
        for (size_t i = 0u; i < N; ++i) {
            const auto &rec  = records[i];
            const auto &inst = *instPtrs[i];
            if (rec.frameHeader.simSpace >= static_cast<uint32_t>(ParticleSimSpace::END))
                return aurora::FrameError{aurora::FrameErrorCode::INVALID_ARGUMENT, "Invalid GPU particle simSpace"};

            const auto     hActiveAlive = (simPingPong[i] == 0u) ? alivePoolBuf[0].handle : alivePoolBuf[1].handle;
            const uint64_t stateOff     = static_cast<uint64_t>(inst.particleBase) * sizeof(ParticleState);
            const uint64_t stateSz      = static_cast<uint64_t>(inst.capacity) * sizeof(ParticleState);
            const uint64_t indexOff     = static_cast<uint64_t>(inst.particleBase) * sizeof(uint32_t);
            const uint64_t indexSz      = std::max<uint64_t>(static_cast<uint64_t>(inst.capacity) * sizeof(uint32_t), 16u);
            const uint64_t indSlotBase  = static_cast<uint64_t>(inst.slotId) * kIndirectStrideBytes;

            auto &binding            = builtBindings[i];
            binding.instanceId       = rec.instanceId;
            binding.worldRevision    = rec.worldRevision;
            binding.elapsedTime      = rec.frameHeader.timing.y;
            binding.capacity         = inst.capacity;
            binding.stateBuffer      = {statePoolBuf.handle, stateOff, stateSz};
            binding.aliveIndexBuffer = {hActiveAlive, indexOff, indexSz};
            binding.useIndirection   = true;
            binding.indirectDraw     = aurora::RasterIndirectDraw{{indirectPoolBuf.handle, indSlotBase + 16u, sizeof(aurora::CmdDrawLinear)}, 1u, 0u};
            binding.emitterToWorld   = rec.frameHeader.emitterToWorld;
            binding.simSpace         = static_cast<ParticleSimSpace>(rec.frameHeader.simSpace);
            binding.subUvColumns     = std::max(1u, rec.frameHeader.subUvCols);
            binding.subUvRows        = std::max(1u, rec.frameHeader.subUvRows);

            binding.gpuRibbonDraws.resize(rec.renderers.size());
            binding.gpuMeshIndirectDraws.resize(rec.renderers.size());
            for (size_t rIdx = 0u; rIdx < rec.renderers.size(); ++rIdx) {
                const auto &r = rec.renderers[rIdx];
                if (r.type == ParticleRendererType::RIBBON && rIdx < inst.ribbonSlots.size() &&
                    inst.ribbonSlots[rIdx].drawArgsSlot != UINT32_MAX && ribbonSegmentsPoolBuf.handle.graph != 0u) {
                    const auto &rs               = inst.ribbonSlots[rIdx];
                    binding.gpuRibbonDraws[rIdx] = ParticleGpuRibbonDraw{
                        .segments     = {ribbonSegmentsPoolBuf.handle, static_cast<uint64_t>(rs.segmentsBase) * 96u,
                                         static_cast<uint64_t>(rs.segmentsCount) * 96u},
                        .indirectDraw = aurora::RasterIndirectDraw{
                            {ribbonDrawArgsPoolBuf.handle, static_cast<uint64_t>(rs.drawArgsSlot) * kRibbonDrawSlotBytes, sizeof(aurora::CmdDrawLinear)},
                            1u, 0u},
                    };
                } else if (r.type == ParticleRendererType::MESH && rIdx < inst.meshSlots.size() &&
                           inst.meshSlots[rIdx].drawArgsSlot != UINT32_MAX && meshIndirectPoolBuf.handle.graph != 0u) {
                    const uint64_t meshSlotOff         = static_cast<uint64_t>(inst.meshSlots[rIdx].drawArgsSlot) * kMeshDrawSlotBytes;
                    binding.gpuMeshIndirectDraws[rIdx] = aurora::RasterIndirectDraw{
                        {meshIndirectPoolBuf.handle, meshSlotOff, sizeof(aurora::CmdDrawLinear)}, 1u, 0u};
                }
            }
        }

        // 9. Commit persistent state only after all GPU passes and bindings succeeded cleanly.
        for (auto *pb : pendingInitCommit) {
            pb->initialized  = true;
            pb->migrateSrc   = nullptr;
            pb->migrateBytes = 0u;
        }
        if (uploadedProgramAtlas) {
            opAtlasUploaded    = activeOpBytes;
            paramAtlasUploaded = activeParamBytes;
            lutAtlasUploaded   = activeLutBytes;
            programAtlasDirty  = false;
        }
        for (size_t i = 0u; i < N; ++i) {
            auto &inst    = *instPtrs[i];
            inst.pingPong = simPingPong[i];
            if (didReset[i]) {
                inst.initialized      = true;
                inst.lastResetGraphId = currentGraphId;
                if (!didSimThisFrame[i])
                    inst.lastSimulatedRevision = std::nullopt;
            }
            if (didSimThisFrame[i]) {
                inst.lastSimulatedGraphId = currentGraphId;
                if (records[i].worldRevision != 0u)
                    inst.lastSimulatedRevision = records[i].worldRevision;
            }
        }
        for (auto *mSlot : builtMeshSlots)
            mSlot->dirty = false;
        for (auto *rSlot : builtRibbonSlots) {
            rSlot->initialized  = true;
            rSlot->builtGraphId = currentGraphId;
        }

        outBindings = std::move(builtBindings);
        return aurora::FrameOperationComplete{};
    }

    void GpuParticleSimulator::OnRetired()
    {
        zeroBufferShader           = nullptr;
        initFreeListShader         = nullptr;
        beginStepShader            = nullptr;
        prepareSimShader           = nullptr;
        buildDrawShader            = nullptr;
        buildMeshDrawShader        = nullptr;
        prepareEventSpawnShader    = nullptr;
        spawnShader                = nullptr;
        spawnFromEventsShader      = nullptr;
        simulateShader             = nullptr;
        clearTrailsShader          = nullptr;
        prepareRibbonShader        = nullptr;
        updateAndBuildRibbonShader = nullptr;

        particleAlloc.Reset();
        slotAlloc.Reset();
        eventSliceAlloc.Reset();
        statePoolBuf.Reset();
        freePoolBuf.Reset();
        alivePoolBuf[0].Reset();
        alivePoolBuf[1].Reset();
        counterPoolBuf.Reset();
        indirectPoolBuf.Reset();
        eventPoolBuf.Reset();
        waveDispatchArgsBuf.Reset();
        waveGroupMapBuf.Reset();
        waveGroupMapCap = 0u;

        meshDrawSlotAlloc.Reset();
        meshIndirectPoolBuf.Reset();

        ribbonMetaAlloc.Reset();
        ribbonPointsAlloc.Reset();
        ribbonSegmentsAlloc.Reset();
        ribbonDrawSlotAlloc.Reset();
        ribbonMetaPoolBuf.Reset();
        ribbonPointsPoolBuf.Reset();
        ribbonSegmentsPoolBuf.Reset();
        ribbonDrawArgsPoolBuf.Reset();
        ribbonDispatchArgsBuf.Reset();
        ribbonGroupMapBuf.Reset();
        ribbonGroupMapCap = 0u;

        programAtlas.clear();
        opAtlasCpu.clear();
        paramAtlasCpu.clear();
        lutAtlasCpu.clear();
        opAtlasBuf           = nullptr;
        paramAtlasBuf        = nullptr;
        lutAtlasBuf          = nullptr;
        opAtlasBufCap        = 0u;
        paramAtlasBufCap     = 0u;
        lutAtlasBufCap       = 0u;
        opAtlasUploaded      = 0u;
        paramAtlasUploaded   = 0u;
        lutAtlasUploaded     = 0u;
        programAtlasDirty    = false;
        programCachedGraphId = 0u;
        hOpAtlas             = {};
        hParamAtlas          = {};
        hLutAtlas            = {};

        instances.clear();
        shaderBackend = aurora::API::DEFAULT;
        shaderEpoch   = 0u;
    }

} // namespace sky::particle
