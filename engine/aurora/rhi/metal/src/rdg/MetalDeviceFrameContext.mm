#include <rdg/MetalDeviceFrameContext.h>

#include "MetalFrameCompiler.h"
#include <Metal/Metal.h>
#include <MetalBuffer.h>
#include <MetalCommandPool.h>
#include <MetalDevice.h>

namespace sky::aurora {
    namespace {
        FrameError MakeError(FrameErrorCode code, const char *message = nullptr)
        {
            return FrameError{code, message ? message : std::string{}};
        }
    } // namespace

    FrameBufferStorageResult MetalDeviceFrameContext::CreateFrameBuffer(const Buffer::Descriptor &desc)
    {
        auto buffer = std::make_unique<MetalBuffer>(*device);
        if (!buffer->Init(desc))
            return MakeError(FrameErrorCode::OUT_OF_MEMORY, "Metal frame buffer allocation failed");
        uint8_t *mapped = nullptr;
        if (desc.memory != MemoryType::GPU_ONLY) {
            mapped = buffer->Map();
            if (!mapped)
                return MakeError(FrameErrorCode::UNSUPPORTED, "Metal frame buffer is not host-visible");
        }
        return FrameBufferStorage{BufferPtr(buffer.release()), mapped};
    }

    BackendCompileResult MetalDeviceFrameContext::CompileGraph(const DeviceFrameLease &lease, std::shared_ptr<const FrozenFrameGraph> graph)
    {
        @autoreleasepool {
            MetalFrameCompiler compiler(*device);
            auto               result = compiler.Compile(std::move(graph), lease.context.deviceEpoch);
            if (auto *error = std::get_if<FrameError>(&result))
                return *error;
            if (std::holds_alternative<FrameNoWork>(result))
                return FrameNoWork{};
            auto  plan = std::move(std::get<std::unique_ptr<MetalCompiledFrame>>(result));
            auto *raw  = plan.get();
            return BackendCompilePlan{std::move(plan), raw->graph.get(), &raw->resources, raw->finalImageContents, &raw->reservation};
        }
    }

    FrameDispatchResult MetalDeviceFrameContext::Dispatch(std::unique_ptr<BackendCompiledFrame> &compiled)
    {
        @autoreleasepool {
            if (!MatchesIssuedPlan(compiled))
                return MakeError(FrameErrorCode::WRONG_CONTEXT);
            auto *plan = static_cast<MetalCompiledFrame *>(compiled.get());

            auto started = BeginEncoding(plan->reservation);
            if (auto *error = std::get_if<FrameError>(&started))
                return *error;
            const auto                          ticket = std::get<EncodingTicket>(started);
            std::unique_ptr<MetalCompiledFrame> encoding(static_cast<MetalCompiledFrame *>(compiled.release()));
            ClearIssuedPlan();

            auto allocation = AllocatePlanCommand(plan->reservation, 0);
            if (auto *error = std::get_if<FrameError>(&allocation)) {
                PublishEncoding(ticket, *error);
                return ticket;
            }
            auto *command = static_cast<MetalCommandBuffer *>(std::get<CommandBuffer *>(allocation));
            command->Begin();
            auto encodeError = plan->encoder->Encode(*device, *command);
            command->End();
            if (const auto error = command->GetRecordingError();
                error.code != GpuErrorCode::NONE && (!encodeError || error.code == GpuErrorCode::DEVICE_LOST))
                encodeError = FrameError{FrameErrorCode::ENCODE_FAILED, "Metal native recording failed", error};
            if (encodeError) {
                PublishEncoding(ticket, std::move(*encodeError));
                return ticket;
            }

            FrameRecordingInputs inputs;
            {
                const auto poolStats = device->GetTransientPool().GetStats();
                const auto gfxPso    = device->GetFramePipelineCache().GetStats();
                const auto cmpPso    = device->GetFrameComputePipelineCache().GetStats();
                PopulateCommonFrameGraphTelemetry(*plan->graph, plan->livePasses, plan->resources, poolStats, inputs.telemetry);
                inputs.telemetry.barriers      = plan->encoder->aliasFenceCount;
                inputs.telemetry.encodeWorkers = 1;
                inputs.telemetry.encodeTasks   = static_cast<uint32_t>(plan->encoder->steps.size());
                inputs.telemetry.encodeBatches = 1;
                inputs.telemetry.psoHits              = gfxPso.hits + cmpPso.hits;
                inputs.telemetry.psoMisses            = gfxPso.misses + cmpPso.misses;
                inputs.telemetry.mergedRenderPasses   = plan->mergedRenderPasses;
                inputs.telemetry.mergedSubpasses      = plan->mergedSubpasses;
                inputs.telemetry.memorylessImages     = plan->memorylessImages;
                inputs.telemetry.memorylessSavedBytes = plan->memorylessSavedBytes;
                inputs.telemetry.elidedStoreOps       = plan->elidedStoreOps;
            }
            inputs.receipt = {plan->graph, plan->livePasses};
            inputs.payload =
                std::make_shared<FrameGpuPayload<MetalFrameEncoder>>(FrameGpuPayload<MetalFrameEncoder>{std::move(plan->resources), std::move(plan->encoder)});
            PublishEncoding(ticket, FinishPlanRecording(plan->reservation, std::move(inputs)));
            return ticket;
        }
    }

} // namespace sky::aurora
