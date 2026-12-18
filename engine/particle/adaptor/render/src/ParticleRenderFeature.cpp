#include <particle/render/ParticleRenderFeature.h>

#include "GpuParticleSimulator.h"
#include "MeshRendererBackend.h"
#include "RibbonRendererBackend.h"
#include "SpriteRendererBackend.h"
#include <particle/ParticleState.h>
#include <particle/render/ParticleRenderPayload.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <variant>

namespace sky::particle {

    ParticleRenderFeature::ParticleRenderFeature(aurora::ShaderResources resources)
        : files(std::move(resources)), gpuSimulator(std::make_unique<GpuParticleSimulator>())
    {
        backends[static_cast<size_t>(ParticleRendererType::SPRITE)] = std::make_unique<SpriteRendererBackend>();
        backends[static_cast<size_t>(ParticleRendererType::RIBBON)] = std::make_unique<RibbonRendererBackend>();
        backends[static_cast<size_t>(ParticleRendererType::MESH)]   = std::make_unique<MeshRendererBackend>();
    }

    ParticleRenderFeature::~ParticleRenderFeature() = default;

    std::optional<aurora::RendererError> ParticleRenderFeature::Validate(const aurora::FrameExtensionPayload &payload) const
    {
        if (payload.feature != GetName())
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_PACKET, "Invalid particle render payload"};
        return ValidateParticleRenderPayload(payload, true);
    }

    aurora::FrameOperationResult ParticleRenderFeature::Prepare(aurora::FrameFeaturePrepareContext &context)
    {
        const bool needReactive = context.HasTemporalResponseDemand();

        for (auto &backend : backends) {
            if (!backend)
                continue;
            if (const auto r = backend->Prepare(context, files, needReactive); std::holds_alternative<aurora::FrameError>(r))
                return r;
        }

        // Gather all GPU emitter records in this frame's payloads to allocate persistent RHI buffers during Prepare.
        std::vector<DecodedGpuEmitterRecord> gpuRecords;
        if (const auto &prepared = context.GetInputs().prepared) {
            for (const auto &ext : prepared->extensions) {
                if (ext.feature != GetName())
                    continue;
                ParticleRenderPayloadReader reader(std::as_bytes(std::span{ext.bytes}));
                DecodedCpuEmitterRecord     cpuSkip;
                while (reader.NextCpu(cpuSkip)) {
                }
                DecodedGpuEmitterRecord gpuRec;
                while (reader.NextGpu(gpuRec))
                    gpuRecords.push_back(std::move(gpuRec));
            }
        }

        if (gpuSimulator) {
            if (const auto r = gpuSimulator->Prepare(context, files, gpuRecords); std::holds_alternative<aurora::FrameError>(r))
                return r;
        }
        return aurora::FrameOperationComplete{};
    }

    aurora::FrameOperationResult ParticleRenderFeature::Build(aurora::FrameGraphBuildContext        &context,
                                                              const aurora::SceneRenderStageContext &stage,
                                                              const aurora::FrameExtensionPayload   &payload)
    {
        const auto target = context.GetOutput(stage.view.view.output);
        if (!target || !stage.depth.graph)
            return aurora::FrameError{aurora::FrameErrorCode::INVALID_ARGUMENT, "Particle scene attachments are unavailable"};

        aurora::FrameRasterPass colorPass;
        colorPass.profileLabel = "particle.render";
        colorPass.color        = stage.color;
        colorPass.load         = aurora::LoadOp::LOAD;
        colorPass.store        = aurora::StoreOp::STORE;
        colorPass.depth        = aurora::RasterDepthAttachment{
            .image = stage.depth, .load = aurora::LoadOp::LOAD, .store = aurora::StoreOp::STORE, .clear = 1.f, .readOnly = true};

        aurora::FrameRasterPass reactivePass;
        reactivePass.color        = stage.temporalResponse;
        reactivePass.load         = aurora::LoadOp::LOAD;
        reactivePass.depth        = colorPass.depth;
        reactivePass.profileLabel = "particle.tsaa.reactive";

        // Shared 4-byte dummy alive-index buffer for CPU emitters (useIndirection == false).
        std::optional<aurora::RasterBufferRange> dummyIndexRange;
        const auto                               ensureDummyIndex = [&]() -> std::variant<aurora::FrameError, aurora::RasterBufferRange> {
            if (!dummyIndexRange) {
                static constexpr uint32_t kZero = 0u;
                const auto up = context.Upload(std::as_bytes(std::span{&kZero, 1}), aurora::BufferUsageFlagBit::STORAGE);
                if (const auto *e = std::get_if<aurora::FrameError>(&up))
                    return *e;
                dummyIndexRange = std::get<aurora::RasterBufferRange>(up);
            }
            return *dummyIndexRange;
        };

        const auto dispatchRenderers = [&](const ParticleRenderDataBinding &binding, const std::vector<ParticleDecodedRenderer> &renderers)
            -> aurora::FrameOperationResult {
            for (const auto &r : renderers) {
                const size_t idx = static_cast<size_t>(r.type);
                if (idx >= backends.size() || !backends[idx])
                    continue;
                if (const auto res = backends[idx]->EncodeDraw(context, stage, payload, binding, r, colorPass, reactivePass);
                    std::holds_alternative<aurora::FrameError>(res))
                    return res;
            }
            return aurora::FrameOperationComplete{};
        };

        ParticleRenderPayloadReader reader(std::as_bytes(std::span{payload.bytes}));

        // 1. CPU-simulated emitters: upload dense ParticleState[] SSBO directly into unified ParticleRenderDataBinding.
        std::vector<ParticleState> cpuStateCopy;
        DecodedCpuEmitterRecord    cpuRec;
        while (reader.NextCpu(cpuRec)) {
            if (cpuRec.stateCount == 0u || cpuRec.renderers.empty())
                continue;
            const auto uploadedStates = context.Upload(cpuRec.stateBytes, aurora::BufferUsageFlagBit::STORAGE);
            if (const auto *e = std::get_if<aurora::FrameError>(&uploadedStates))
                return *e;
            const auto dummyIdx = ensureDummyIndex();
            if (const auto *e = std::get_if<aurora::FrameError>(&dummyIdx))
                return *e;

            const bool needsCpuStates = std::any_of(cpuRec.renderers.begin(), cpuRec.renderers.end(),
                                                    [](const auto &r) { return r.type == ParticleRendererType::RIBBON; });
            cpuStateCopy.clear();
            if (needsCpuStates) {
                cpuStateCopy.resize(cpuRec.stateCount);
                std::memcpy(cpuStateCopy.data(), cpuRec.stateBytes.data(), static_cast<size_t>(cpuRec.stateCount) * sizeof(ParticleState));
            }

            ParticleRenderDataBinding binding;
            binding.instanceId       = cpuRec.instanceId;
            binding.worldRevision    = reader.WorldRevision();
            binding.elapsedTime      = cpuRec.elapsedTime;
            binding.stateBuffer      = std::get<aurora::RasterBufferRange>(uploadedStates);
            binding.aliveIndexBuffer = std::get<aurora::RasterBufferRange>(dummyIdx);
            binding.cpuStates        = cpuStateCopy;
            binding.useIndirection   = false;
            binding.directCount      = cpuRec.stateCount;
            binding.emitterToWorld   = cpuRec.emitterToWorld;
            binding.simSpace         = cpuRec.simSpace;
            binding.subUvColumns     = cpuRec.subUvColumns;
            binding.subUvRows        = cpuRec.subUvRows;

            if (const auto res = dispatchRenderers(binding, cpuRec.renderers); std::holds_alternative<aurora::FrameError>(res))
                return res;
        }

        // 2. GPU-simulated emitters: run wave-batched Global GPU Pool Compute passes and bind sub-ranges into unified renderer backends.
        std::vector<DecodedGpuEmitterRecord> gpuRecords;
        DecodedGpuEmitterRecord              gpuRec;
        while (reader.NextGpu(gpuRec)) {
            if (gpuRec.renderers.empty() && gpuRec.frameHeader.eventTriggerMask == 0u)
                continue;
            gpuRecords.push_back(std::move(gpuRec));
        }
        if (gpuSimulator && !gpuRecords.empty()) {
            std::vector<ParticleRenderDataBinding> gpuBindings;
            if (const auto simRes = gpuSimulator->SimulateAndBindBatch(context, gpuRecords, gpuBindings);
                std::holds_alternative<aurora::FrameError>(simRes))
                return simRes;
            for (size_t i = 0u; i < gpuRecords.size() && i < gpuBindings.size(); ++i) {
                if (!gpuRecords[i].renderers.empty()) {
                    if (const auto res = dispatchRenderers(gpuBindings[i], gpuRecords[i].renderers);
                        std::holds_alternative<aurora::FrameError>(res))
                        return res;
                }
            }
        }

        if (colorPass.draws.empty())
            return aurora::FrameOperationComplete{};
        if (const auto rendered = context.Raster(std::move(colorPass)); std::holds_alternative<aurora::FrameError>(rendered))
            return rendered;
        return stage.temporalResponse.graph ? context.Raster(std::move(reactivePass))
                                            : aurora::FrameOperationResult{aurora::FrameOperationComplete{}};
    }

    void ParticleRenderFeature::OnRetired()
    {
        for (auto &backend : backends) {
            if (backend)
                backend->OnRetired();
        }
        if (gpuSimulator)
            gpuSimulator->OnRetired();
    }

} // namespace sky::particle
