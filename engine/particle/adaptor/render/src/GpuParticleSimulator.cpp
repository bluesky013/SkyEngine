#include "GpuParticleSimulator.h"

#include <aurora/rdg/FrameBindings.h>
#include <aurora/shader/ShaderTechnique.h>
#include <particle/ParticleState.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>
#include <variant>

namespace sky::particle {
    namespace {
        constexpr uint32_t kWorkgroupSize         = 64u;
        constexpr uint64_t kCounterBufferBytes    = 32u;
        constexpr uint64_t kIndirectArgsBytes     = 32u;

        aurora::Buffer::Descriptor MakeGpuStorageDesc(uint64_t size, aurora::BufferUsageFlags extra = {})
        {
            aurora::Buffer::Descriptor desc;
            desc.size   = std::max<uint64_t>(size, 16u);
            desc.memory = aurora::MemoryType::GPU_ONLY;
            desc.usage  = aurora::BufferUsageFlagBit::STORAGE | aurora::BufferUsageFlagBit::TRANSFER_DST | extra;
            return desc;
        }

        std::variant<aurora::FrameError, aurora::ShaderPtr> CompileCompute(aurora::FrameFeaturePrepareContext &context,
                                                                           const aurora::ShaderResources      &files,
                                                                           const char                         *path,
                                                                           const char                         *entry)
        {
            aurora::ShaderTechnique tech;
            tech.compute = {.relativePath = path, .entry = entry};
            const auto compiled = aurora::CompileShaderTechnique(files, context.GetRendererInfo().backend, tech);
            if (const auto *err = std::get_if<aurora::RendererError>(&compiled))
                return aurora::FrameError{aurora::FrameErrorCode::COMPILE_FAILED, err->message};
            return context.CreateShader(std::get<aurora::RenderTechniqueData>(compiled));
        }

        aurora::FrameOperationResult UploadIntoPersistent(aurora::FrameGraphBuildContext &context,
                                                          aurora::GraphBufferHandle       dst,
                                                          std::span<const std::byte>      srcBytes)
        {
            static constexpr std::array<std::byte, 16> kZero16{};
            const auto                                 span = srcBytes.empty() ? std::span<const std::byte>{kZero16} : srcBytes;
            const auto                                 up   = context.Upload(span, aurora::BufferUsageFlagBit::STORAGE);
            if (const auto *err = std::get_if<aurora::FrameError>(&up))
                return *err;
            const auto &range = std::get<aurora::RasterBufferRange>(up);
            return context.Copy(aurora::BufferCopyPass{range.buffer, dst, range.offset, 0u, range.size, true, "particle.gpu.upload"});
        }
    } // namespace

    aurora::FrameOperationResult GpuParticleSimulator::EnsureShaders(aurora::FrameFeaturePrepareContext &context,
                                                                     const aurora::ShaderResources      &files)
    {
        const auto info       = context.GetRendererInfo();
        const bool sameDevice = (shaderBackend == info.backend && shaderEpoch == info.deviceEpoch);
        if (sameDevice && initFreeListShader && spawnShader && prepareSimShader && simulateShader && buildDrawShader)
            return aurora::FrameOperationComplete{};
        if (files.mode == aurora::ShaderResourceMode::DEVELOPMENT && !files.sources)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "Particle compute shader sources unavailable"};

        if (!sameDevice) {
            programCaches.clear();
            instances.clear();
        }

        auto sInit = CompileCompute(context, files, "particle/ParticleInitFreeList.slang", "CSMain");
        if (const auto *e = std::get_if<aurora::FrameError>(&sInit))
            return *e;
        auto sSpawn = CompileCompute(context, files, "particle/ParticleSpawn.slang", "CSMain");
        if (const auto *e = std::get_if<aurora::FrameError>(&sSpawn))
            return *e;
        auto sPrep = CompileCompute(context, files, "particle/ParticlePrepareArgs.slang", "CSPrepareSim");
        if (const auto *e = std::get_if<aurora::FrameError>(&sPrep))
            return *e;
        auto sSim = CompileCompute(context, files, "particle/ParticleSimulate.slang", "CSMain");
        if (const auto *e = std::get_if<aurora::FrameError>(&sSim))
            return *e;
        auto sDraw = CompileCompute(context, files, "particle/ParticlePrepareArgs.slang", "CSBuildDraw");
        if (const auto *e = std::get_if<aurora::FrameError>(&sDraw))
            return *e;

        initFreeListShader = std::get<aurora::ShaderPtr>(std::move(sInit));
        spawnShader        = std::get<aurora::ShaderPtr>(std::move(sSpawn));
        prepareSimShader   = std::get<aurora::ShaderPtr>(std::move(sPrep));
        simulateShader     = std::get<aurora::ShaderPtr>(std::move(sSim));
        buildDrawShader    = std::get<aurora::ShaderPtr>(std::move(sDraw));
        shaderBackend      = info.backend;
        shaderEpoch        = info.deviceEpoch;
        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult GpuParticleSimulator::EnsureProgramCache(aurora::FrameFeaturePrepareContext &context,
                                                                          const DecodedGpuEmitterRecord      &rec)
    {
        if (programCaches.contains(rec.programHash))
            return aurora::FrameOperationComplete{};
        if (!rec.program.present)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "GPU particle program cache miss without inline program bytes"};

        ProgramGpuCache entry;
        entry.opStreamBytes   = std::max<uint64_t>(rec.program.opStreamBytes.size(), 16u);
        entry.paramArenaBytes = std::max<uint64_t>(rec.program.paramArenaBytes.size(), 16u);
        entry.lutAtlasBytes   = std::max<uint64_t>(rec.program.lutTexelBytes.size(), 16u);

        auto opBuf = context.CreatePersistentBuffer(MakeGpuStorageDesc(entry.opStreamBytes));
        if (const auto *e = std::get_if<aurora::FrameError>(&opBuf))
            return *e;
        auto paramBuf = context.CreatePersistentBuffer(MakeGpuStorageDesc(entry.paramArenaBytes));
        if (const auto *e = std::get_if<aurora::FrameError>(&paramBuf))
            return *e;
        auto lutBuf = context.CreatePersistentBuffer(MakeGpuStorageDesc(entry.lutAtlasBytes));
        if (const auto *e = std::get_if<aurora::FrameError>(&lutBuf))
            return *e;

        entry.opStreamBuf   = std::get<aurora::BufferPtr>(std::move(opBuf));
        entry.paramArenaBuf = std::get<aurora::BufferPtr>(std::move(paramBuf));
        entry.lutAtlasBuf   = std::get<aurora::BufferPtr>(std::move(lutBuf));
        entry.pendingOpStream.assign(rec.program.opStreamBytes.begin(), rec.program.opStreamBytes.end());
        entry.pendingParamArena.assign(rec.program.paramArenaBytes.begin(), rec.program.paramArenaBytes.end());
        entry.pendingLutAtlas.assign(rec.program.lutTexelBytes.begin(), rec.program.lutTexelBytes.end());
        programCaches.emplace(rec.programHash, std::move(entry));
        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult GpuParticleSimulator::EnsureInstanceBuffers(aurora::FrameFeaturePrepareContext &context,
                                                                             const DecodedGpuEmitterRecord      &rec)
    {
        auto &inst         = instances[rec.instanceId];
        inst.lastSeenFrame = frameCounter;
        const uint32_t cap = std::max(1u, rec.frameHeader.capacity);
        if (inst.stateBuf && inst.capacity == cap)
            return aurora::FrameOperationComplete{};

        const uint64_t stateSize = static_cast<uint64_t>(cap) * sizeof(ParticleState);
        const uint64_t indexSize = std::max<uint64_t>(static_cast<uint64_t>(cap) * sizeof(uint32_t), 16u);

        auto sBuf = context.CreatePersistentBuffer(MakeGpuStorageDesc(stateSize));
        if (const auto *e = std::get_if<aurora::FrameError>(&sBuf))
            return *e;
        auto fBuf = context.CreatePersistentBuffer(MakeGpuStorageDesc(indexSize));
        if (const auto *e = std::get_if<aurora::FrameError>(&fBuf))
            return *e;
        auto a0Buf = context.CreatePersistentBuffer(MakeGpuStorageDesc(indexSize));
        if (const auto *e = std::get_if<aurora::FrameError>(&a0Buf))
            return *e;
        auto a1Buf = context.CreatePersistentBuffer(MakeGpuStorageDesc(indexSize));
        if (const auto *e = std::get_if<aurora::FrameError>(&a1Buf))
            return *e;
        auto cBuf = context.CreatePersistentBuffer(MakeGpuStorageDesc(kCounterBufferBytes));
        if (const auto *e = std::get_if<aurora::FrameError>(&cBuf))
            return *e;
        auto iBuf = context.CreatePersistentBuffer(MakeGpuStorageDesc(kIndirectArgsBytes, aurora::BufferUsageFlagBit::INDIRECT));
        if (const auto *e = std::get_if<aurora::FrameError>(&iBuf))
            return *e;

        inst.stateBuf              = std::get<aurora::BufferPtr>(std::move(sBuf));
        inst.freeListBuf           = std::get<aurora::BufferPtr>(std::move(fBuf));
        inst.aliveBuf[0]           = std::get<aurora::BufferPtr>(std::move(a0Buf));
        inst.aliveBuf[1]           = std::get<aurora::BufferPtr>(std::move(a1Buf));
        inst.counterBuf            = std::get<aurora::BufferPtr>(std::move(cBuf));
        inst.indirectArgsBuf       = std::get<aurora::BufferPtr>(std::move(iBuf));
        inst.capacity              = cap;
        inst.pingPong              = 0u;
        inst.lastSimulatedRevision = 0u;
        inst.initialized           = false;
        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult GpuParticleSimulator::Prepare(aurora::FrameFeaturePrepareContext      &context,
                                                               const aurora::ShaderResources           &files,
                                                               std::span<const DecodedGpuEmitterRecord> gpuRecords)
    {
        ++frameCounter;
        if (gpuRecords.empty()) {
            std::erase_if(instances, [&](const auto &kv) { return frameCounter - kv.second.lastSeenFrame > 120u; });
            return aurora::FrameOperationComplete{};
        }
        if (const auto r = EnsureShaders(context, files); std::holds_alternative<aurora::FrameError>(r))
            return r;
        for (const auto &rec : gpuRecords) {
            if (const auto r = EnsureProgramCache(context, rec); std::holds_alternative<aurora::FrameError>(r))
                return r;
            if (const auto r = EnsureInstanceBuffers(context, rec); std::holds_alternative<aurora::FrameError>(r))
                return r;
        }
        std::erase_if(instances, [&](const auto &kv) { return frameCounter - kv.second.lastSeenFrame > 120u; });
        return aurora::FrameOperationComplete{};
    }

    std::variant<aurora::FrameError, ParticleRenderDataBinding>
    GpuParticleSimulator::SimulateAndBind(aurora::FrameGraphBuildContext &context, const DecodedGpuEmitterRecord &rec)
    {
        const auto progIt = programCaches.find(rec.programHash);
        const auto instIt = instances.find(rec.instanceId);
        if (progIt == programCaches.end() || instIt == instances.end())
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_STATE, "GPU particle buffers were not prepared"};

        auto          &prog = progIt->second;
        auto          &inst = instIt->second;
        const uint64_t stateSize = static_cast<uint64_t>(inst.capacity) * sizeof(ParticleState);
        const uint64_t indexSize = std::max<uint64_t>(static_cast<uint64_t>(inst.capacity) * sizeof(uint32_t), 16u);

        const auto impState = context.ImportBuffer(inst.stateBuf, aurora::CopyBufferState::COMMON, aurora::CopyBufferState::COMMON, inst.initialized);
        if (const auto *e = std::get_if<aurora::FrameError>(&impState))
            return *e;
        const auto impFree = context.ImportBuffer(inst.freeListBuf, aurora::CopyBufferState::COMMON, aurora::CopyBufferState::COMMON, inst.initialized);
        if (const auto *e = std::get_if<aurora::FrameError>(&impFree))
            return *e;
        const auto impAlive0 = context.ImportBuffer(inst.aliveBuf[0], aurora::CopyBufferState::COMMON, aurora::CopyBufferState::COMMON, inst.initialized);
        if (const auto *e = std::get_if<aurora::FrameError>(&impAlive0))
            return *e;
        const auto impAlive1 = context.ImportBuffer(inst.aliveBuf[1], aurora::CopyBufferState::COMMON, aurora::CopyBufferState::COMMON, inst.initialized);
        if (const auto *e = std::get_if<aurora::FrameError>(&impAlive1))
            return *e;
        const auto impCounter = context.ImportBuffer(inst.counterBuf, aurora::CopyBufferState::COMMON, aurora::CopyBufferState::COMMON, inst.initialized);
        if (const auto *e = std::get_if<aurora::FrameError>(&impCounter))
            return *e;
        const auto impIndirect =
            context.ImportBuffer(inst.indirectArgsBuf, aurora::CopyBufferState::COMMON, aurora::CopyBufferState::COMMON, inst.initialized);
        if (const auto *e = std::get_if<aurora::FrameError>(&impIndirect))
            return *e;

        const auto hState    = std::get<aurora::GraphBufferHandle>(impState);
        const auto hFree     = std::get<aurora::GraphBufferHandle>(impFree);
        const auto hAlive0   = std::get<aurora::GraphBufferHandle>(impAlive0);
        const auto hAlive1   = std::get<aurora::GraphBufferHandle>(impAlive1);
        const auto hCounter  = std::get<aurora::GraphBufferHandle>(impCounter);
        const auto hIndirect = std::get<aurora::GraphBufferHandle>(impIndirect);

        const bool alreadySimmedThisRev = (inst.initialized && !rec.resetRequested && inst.lastSimulatedRevision == rec.worldRevision);
        const bool needCompute          = (!inst.initialized || rec.resetRequested || (rec.simulateThisFrame && !alreadySimmedThisRev));

        if (needCompute) {
            const auto impOps = context.ImportBuffer(prog.opStreamBuf, aurora::CopyBufferState::COMMON, aurora::CopyBufferState::SHADER_READ, prog.uploaded);
            if (const auto *e = std::get_if<aurora::FrameError>(&impOps))
                return *e;
            const auto impParams =
                context.ImportBuffer(prog.paramArenaBuf, aurora::CopyBufferState::COMMON, aurora::CopyBufferState::SHADER_READ, prog.uploaded);
            if (const auto *e = std::get_if<aurora::FrameError>(&impParams))
                return *e;
            const auto impLut = context.ImportBuffer(prog.lutAtlasBuf, aurora::CopyBufferState::COMMON, aurora::CopyBufferState::SHADER_READ, prog.uploaded);
            if (const auto *e = std::get_if<aurora::FrameError>(&impLut))
                return *e;

            const auto hOps    = std::get<aurora::GraphBufferHandle>(impOps);
            const auto hParams = std::get<aurora::GraphBufferHandle>(impParams);
            const auto hLut    = std::get<aurora::GraphBufferHandle>(impLut);

            if (!prog.uploaded) {
                if (const auto r = UploadIntoPersistent(context, hOps, prog.pendingOpStream); std::holds_alternative<aurora::FrameError>(r))
                    return std::get<aurora::FrameError>(r);
                if (const auto r = UploadIntoPersistent(context, hParams, prog.pendingParamArena); std::holds_alternative<aurora::FrameError>(r))
                    return std::get<aurora::FrameError>(r);
                if (const auto r = UploadIntoPersistent(context, hLut, prog.pendingLutAtlas); std::holds_alternative<aurora::FrameError>(r))
                    return std::get<aurora::FrameError>(r);
                prog.pendingOpStream.clear();
                prog.pendingParamArena.clear();
                prog.pendingLutAtlas.clear();
                prog.uploaded = true;
            }

            static constexpr std::array<std::byte, 16> kDummyDyn{};
            const auto dynSpan = rec.dynamicArenaBytes.empty() ? std::span<const std::byte>{kDummyDyn} : rec.dynamicArenaBytes;
            const auto upDyn   = context.Upload(dynSpan, aurora::BufferUsageFlagBit::STORAGE);
            if (const auto *e = std::get_if<aurora::FrameError>(&upDyn))
                return *e;
            const auto dynRange = std::get<aurora::RasterBufferRange>(upDyn);

            // Pass 0: InitFreeList (initial allocation or explicit reset).
            const bool didReset = (!inst.initialized || rec.resetRequested);
            if (didReset) {
                const auto initHeaderBytes = std::as_bytes(std::span{&rec.frameHeader, 1});
                const auto upInitHeader    = context.WriteUniform(0u, 0u, initHeaderBytes);
                if (const auto *e = std::get_if<aurora::FrameError>(&upInitHeader))
                    return *e;
                const auto initHeader = std::get<aurora::RasterUniformBinding>(upInitHeader);

                aurora::FrameComputePass    pass;
                aurora::ComputeBindingDraft draft;
                pass.shader       = initFreeListShader;
                pass.profileLabel = "particle.gpu.init";
                pass.sideEffect   = true;
                pass.dispatch     = aurora::CmdDispatch{(inst.capacity + kWorkgroupSize - 1u) / kWorkgroupSize, 1u, 1u};
                draft.buffers.push_back({0, 0, initHeader.range, initHeader.dynamicOffset, aurora::FrameAccessMode::READ});
                draft.buffers.push_back({0, 1, {hState, 0, stateSize}, 0, aurora::FrameAccessMode::WRITE});
                draft.buffers.push_back({0, 2, {hFree, 0, indexSize}, 0, aurora::FrameAccessMode::WRITE});
                draft.buffers.push_back({0, 3, {hAlive0, 0, indexSize}, 0, aurora::FrameAccessMode::WRITE});
                draft.buffers.push_back({0, 4, {hAlive1, 0, indexSize}, 0, aurora::FrameAccessMode::WRITE});
                draft.buffers.push_back({0, 5, {hCounter, 0, kCounterBufferBytes}, 0, aurora::FrameAccessMode::WRITE});
                draft.buffers.push_back({0, 6, {hIndirect, 0, kIndirectArgsBytes}, 0, aurora::FrameAccessMode::WRITE});
                if (const auto r = aurora::SetComputeBindings(pass, std::move(draft)); std::holds_alternative<aurora::FrameError>(r))
                    return std::get<aurora::FrameError>(r);
                if (const auto r = context.Compute(std::move(pass)); std::holds_alternative<aurora::FrameError>(r))
                    return std::get<aurora::FrameError>(r);
                inst.pingPong    = 0u;
                inst.initialized = true;
            }

            const auto runSimStep = [&](const GpuEmitterFrameHeader &stepHeader) -> aurora::FrameOperationResult {
                const auto headerBytes = std::as_bytes(std::span{&stepHeader, 1});
                const auto upHeader    = context.WriteUniform(0u, 0u, headerBytes);
                if (const auto *e = std::get_if<aurora::FrameError>(&upHeader))
                    return *e;
                const auto headerBinding = std::get<aurora::RasterUniformBinding>(upHeader);

                const auto hAliveIn  = (inst.pingPong == 0u) ? hAlive0 : hAlive1;
                const auto hAliveOut = (inst.pingPong == 0u) ? hAlive1 : hAlive0;

                // Pass 1: SpawnCS (if spawnCount > 0).
                if (stepHeader.spawnCount > 0u) {
                    aurora::FrameComputePass    pass;
                    aurora::ComputeBindingDraft draft;
                    pass.shader       = spawnShader;
                    pass.profileLabel = "particle.gpu.spawn";
                    pass.sideEffect   = true;
                    pass.dispatch     = aurora::CmdDispatch{(stepHeader.spawnCount + kWorkgroupSize - 1u) / kWorkgroupSize, 1u, 1u};
                    draft.buffers.push_back({0, 0, headerBinding.range, headerBinding.dynamicOffset, aurora::FrameAccessMode::READ});
                    draft.buffers.push_back({0, 1, {hState, 0, stateSize}, 0, aurora::FrameAccessMode::READ_WRITE});
                    draft.buffers.push_back({0, 2, {hFree, 0, indexSize}, 0, aurora::FrameAccessMode::READ_WRITE});
                    draft.buffers.push_back({0, 3, {hAliveIn, 0, indexSize}, 0, aurora::FrameAccessMode::READ_WRITE});
                    draft.buffers.push_back({0, 5, {hCounter, 0, kCounterBufferBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                    draft.buffers.push_back({0, 6, {hOps, 0, prog.opStreamBytes}, 0, aurora::FrameAccessMode::READ});
                    draft.buffers.push_back({0, 7, {hParams, 0, prog.paramArenaBytes}, 0, aurora::FrameAccessMode::READ});
                    draft.buffers.push_back({0, 8, dynRange, 0, aurora::FrameAccessMode::READ});
                    draft.buffers.push_back({0, 9, {hLut, 0, prog.lutAtlasBytes}, 0, aurora::FrameAccessMode::READ});
                    if (const auto r = aurora::SetComputeBindings(pass, std::move(draft)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                    if (const auto r = context.Compute(std::move(pass)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                }

                // Pass 2: PrepareSimArgsCS.
                {
                    aurora::FrameComputePass    pass;
                    aurora::ComputeBindingDraft draft;
                    pass.shader       = prepareSimShader;
                    pass.profileLabel = "particle.gpu.prepare_sim";
                    pass.sideEffect   = true;
                    pass.dispatch     = aurora::CmdDispatch{1u, 1u, 1u};
                    draft.buffers.push_back({0, 0, headerBinding.range, headerBinding.dynamicOffset, aurora::FrameAccessMode::READ});
                    draft.buffers.push_back({0, 5, {hCounter, 0, kCounterBufferBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                    draft.buffers.push_back({0, 6, {hIndirect, 0, kIndirectArgsBytes}, 0, aurora::FrameAccessMode::WRITE});
                    if (const auto r = aurora::SetComputeBindings(pass, std::move(draft)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                    if (const auto r = context.Compute(std::move(pass)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                }

                // Pass 3: SimulateCS (indirect dispatch via indirectArgsBuf offset 0; gCounters bound separately).
                {
                    aurora::FrameComputePass    pass;
                    aurora::ComputeBindingDraft draft;
                    pass.shader       = simulateShader;
                    pass.profileLabel = "particle.gpu.simulate";
                    pass.sideEffect   = true;
                    pass.dispatch     = aurora::ComputeIndirectDispatch{{hIndirect, 0u, sizeof(aurora::CmdDispatch)}};
                    draft.buffers.push_back({0, 0, headerBinding.range, headerBinding.dynamicOffset, aurora::FrameAccessMode::READ});
                    draft.buffers.push_back({0, 1, {hState, 0, stateSize}, 0, aurora::FrameAccessMode::READ_WRITE});
                    draft.buffers.push_back({0, 2, {hFree, 0, indexSize}, 0, aurora::FrameAccessMode::READ_WRITE});
                    draft.buffers.push_back({0, 3, {hAliveIn, 0, indexSize}, 0, aurora::FrameAccessMode::READ});
                    draft.buffers.push_back({0, 4, {hAliveOut, 0, indexSize}, 0, aurora::FrameAccessMode::WRITE});
                    draft.buffers.push_back({0, 5, {hCounter, 0, kCounterBufferBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                    draft.buffers.push_back({0, 6, {hOps, 0, prog.opStreamBytes}, 0, aurora::FrameAccessMode::READ});
                    draft.buffers.push_back({0, 7, {hParams, 0, prog.paramArenaBytes}, 0, aurora::FrameAccessMode::READ});
                    draft.buffers.push_back({0, 8, dynRange, 0, aurora::FrameAccessMode::READ});
                    draft.buffers.push_back({0, 9, {hLut, 0, prog.lutAtlasBytes}, 0, aurora::FrameAccessMode::READ});
                    if (const auto r = aurora::SetComputeBindings(pass, std::move(draft)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                    if (const auto r = context.Compute(std::move(pass)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                }

                // Pass 4: BuildDrawArgsCS (writes CmdDrawLinear into indirectArgsBuf at offset 16).
                {
                    aurora::FrameComputePass    pass;
                    aurora::ComputeBindingDraft draft;
                    pass.shader       = buildDrawShader;
                    pass.profileLabel = "particle.gpu.build_draw";
                    pass.sideEffect   = true;
                    pass.dispatch     = aurora::CmdDispatch{1u, 1u, 1u};
                    draft.buffers.push_back({0, 0, headerBinding.range, headerBinding.dynamicOffset, aurora::FrameAccessMode::READ});
                    draft.buffers.push_back({0, 5, {hCounter, 0, kCounterBufferBytes}, 0, aurora::FrameAccessMode::READ_WRITE});
                    draft.buffers.push_back({0, 6, {hIndirect, 0, kIndirectArgsBytes}, 0, aurora::FrameAccessMode::WRITE});
                    if (const auto r = aurora::SetComputeBindings(pass, std::move(draft)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                    if (const auto r = context.Compute(std::move(pass)); std::holds_alternative<aurora::FrameError>(r))
                        return r;
                }

                inst.pingPong ^= 1u;
                return aurora::FrameOperationComplete{};
            };

            if (didReset && rec.warmupSubsteps > 0u && rec.warmupSubDt > 0.f) {
                const uint32_t steps = std::min(rec.warmupSubsteps, 32u);
                const float    baseDt = rec.frameHeader.emitterVelocityDt.w > 1e-5f ? rec.frameHeader.emitterVelocityDt.w : rec.warmupSubDt;
                for (uint32_t s = 0u; s < steps; ++s) {
                    GpuEmitterFrameHeader warmHeader = rec.frameHeader;
                    warmHeader.emitterVelocityDt.w   = rec.warmupSubDt;
                    warmHeader.frameSeed             = rec.frameHeader.frameSeed ^ ((s + 1u) * 0x9e3779b9u);
                    if (rec.frameHeader.spawnCount > 0u) {
                        const float scaled = static_cast<float>(rec.frameHeader.spawnCount) * (rec.warmupSubDt / baseDt);
                        warmHeader.spawnCount = std::max(1u, std::min(inst.capacity, static_cast<uint32_t>(scaled + 0.5f)));
                    }
                    if (const auto r = runSimStep(warmHeader); std::holds_alternative<aurora::FrameError>(r))
                        return std::get<aurora::FrameError>(r);
                }
            }

            if (rec.simulateThisFrame) {
                const float    totalDt  = rec.frameHeader.emitterVelocityDt.w;
                const uint32_t substeps = (totalDt > 0.034f) ? std::clamp(static_cast<uint32_t>(std::ceil(totalDt / 0.017f)), 1u, 8u) : 1u;
                const float    subDt    = totalDt / static_cast<float>(substeps);
                for (uint32_t s = 0u; s < substeps; ++s) {
                    GpuEmitterFrameHeader stepHeader = rec.frameHeader;
                    stepHeader.emitterVelocityDt.w   = subDt;
                    stepHeader.spawnCount            = (s == 0u) ? rec.frameHeader.spawnCount : 0u;
                    stepHeader.frameSeed             = rec.frameHeader.frameSeed ^ (s * 0x9e3779b9u);
                    if (const auto r = runSimStep(stepHeader); std::holds_alternative<aurora::FrameError>(r))
                        return std::get<aurora::FrameError>(r);
                }
                inst.lastSimulatedRevision = rec.worldRevision;
            }
        }

        // After flip, `inst.pingPong` indexes the active alive buffer containing this frame's alive particle slots!
        const auto                hActiveAlive = (inst.pingPong == 0u) ? hAlive0 : hAlive1;
        ParticleRenderDataBinding binding;
        binding.instanceId       = rec.instanceId;
        binding.worldRevision    = rec.worldRevision;
        binding.stateBuffer      = {hState, 0u, stateSize};
        binding.aliveIndexBuffer = {hActiveAlive, 0u, indexSize};
        binding.useIndirection   = true;
        binding.indirectDraw     = aurora::RasterIndirectDraw{{hIndirect, 16u, sizeof(aurora::CmdDrawLinear)}, 1u, 0u};
        binding.emitterToWorld   = rec.frameHeader.emitterToWorld;
        if (rec.frameHeader.simSpace >= static_cast<uint32_t>(ParticleSimSpace::END))
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_ARGUMENT, "Invalid GPU particle simSpace"};
        binding.simSpace = static_cast<ParticleSimSpace>(rec.frameHeader.simSpace);
        binding.subUvColumns     = std::max(1u, rec.frameHeader.subUvCols);
        binding.subUvRows        = std::max(1u, rec.frameHeader.subUvRows);
        return binding;
    }

    void GpuParticleSimulator::OnRetired()
    {
        initFreeListShader = nullptr;
        spawnShader        = nullptr;
        prepareSimShader   = nullptr;
        simulateShader     = nullptr;
        buildDrawShader    = nullptr;
        programCaches.clear();
        instances.clear();
        shaderBackend = aurora::API::DEFAULT;
        shaderEpoch   = 0u;
    }

} // namespace sky::particle
