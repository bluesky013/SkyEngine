
#include <rdg/D3D12DeviceFrameContext.h>

#include "D3D12FrameCompiler.h"
#include <D3D12Device.h>
#include <algorithm>
#include <array>
#include <common/FrameEncodingDispatcher.h>

namespace sky::aurora {
    namespace {
        struct D3D12QuerySlot {
            ComPtr<ID3D12QueryHeap> heap;
            ComPtr<ID3D12Resource>  readback;
            uint32_t                capacity = 0;
        };
        class D3D12Profile final : public FrameGpuProfileReader {
        public:
            std::optional<FrameError> Init(D3D12Device &device, D3D12QuerySlot &slot, uint64_t &cachedFrequency, D3D12CompiledFrame &plan)
            {
                if (!cachedFrequency) {
                    auto *queue = device.GetQueue(QueueType::GRAPHICS);
                    if (!queue)
                        return FrameError{FrameErrorCode::INVALID_STATE, "Profiling requires a graphics queue"};
                    const auto status = queue->GetNativeHandle()->GetTimestampFrequency(&cachedFrequency);
                    if (FAILED(status) || !cachedFrequency)
                        return FrameError{FrameErrorCode::UNSUPPORTED, "Graphics timestamp frequency unavailable", D3D12Error(status)};
                }
                frequency          = cachedFrequency;
                const auto &passes = plan.graph->GetData().passes;
                if (passes.size() > 4096)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Profiling supports at most 4096 graph passes"};
                const UINT count = 2 + 2 * static_cast<UINT>(passes.size());
                if (!slot.heap || !slot.readback || slot.capacity < count) {
                    const UINT                  allocated = std::max<UINT>(count, 64u);
                    const D3D12_QUERY_HEAP_DESC query{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, allocated, 0};
                    ComPtr<ID3D12QueryHeap>     newHeap;
                    auto                        status = device.GetNativeHandle()->CreateQueryHeap(&query, IID_PPV_ARGS(&newHeap));
                    if (FAILED(status))
                        return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Timestamp heap creation failed", D3D12Error(status)};
                    D3D12_HEAP_PROPERTIES memory{};
                    memory.Type = D3D12_HEAP_TYPE_READBACK;
                    D3D12_RESOURCE_DESC buffer{};
                    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                    buffer.Width     = uint64_t(allocated) * sizeof(uint64_t);
                    buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
                    buffer.SampleDesc.Count                                    = 1;
                    buffer.Layout                                              = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                    ComPtr<ID3D12Resource> newReadback;
                    status = device.GetNativeHandle()->CreateCommittedResource(&memory, D3D12_HEAP_FLAG_NONE, &buffer,
                                                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&newReadback));
                    if (FAILED(status))
                        return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Timestamp readback creation failed", D3D12Error(status)};
                    slot.heap     = std::move(newHeap);
                    slot.readback = std::move(newReadback);
                    slot.capacity = allocated;
                }
                heap     = slot.heap;
                readback = slot.readback;
                for (const auto pass : plan.livePasses) {
                    if (const auto *raster = std::get_if<FrameRasterPass>(&passes[pass])) {
                        profile.intervals.push_back({pass, raster->profileLabel.empty() ? "raster" : raster->profileLabel, 0});
                        plan.encoder->profilePasses.push_back(pass);
                    } else if (const auto *copy = std::get_if<BufferCopyPass>(&passes[pass]); copy && !copy->profileLabel.empty()) {
                        profile.intervals.push_back({pass, copy->profileLabel, 0});
                        plan.encoder->profilePasses.push_back(pass);
                    } else if (const auto *imgCopy = std::get_if<BufferImageCopyPass>(&passes[pass]); imgCopy && !imgCopy->profileLabel.empty()) {
                        profile.intervals.push_back({pass, imgCopy->profileLabel, 0});
                        plan.encoder->profilePasses.push_back(pass);
                    } else if (const auto *clear = std::get_if<ClearImagePass>(&passes[pass]); clear && !clear->profileLabel.empty()) {
                        profile.intervals.push_back({pass, clear->profileLabel, 0});
                        plan.encoder->profilePasses.push_back(pass);
                    } else if (const auto *compute = std::get_if<FrameComputePass>(&passes[pass]); compute && !compute->profileLabel.empty()) {
                        profile.intervals.push_back({pass, compute->profileLabel, 0});
                        plan.encoder->profilePasses.push_back(pass);
                    } else if (const auto *custom = std::get_if<FrameCustomPass>(&passes[pass]); custom && !custom->profileLabel.empty()) {
                        profile.intervals.push_back({pass, custom->profileLabel, 0});
                        plan.encoder->profilePasses.push_back(pass);
                    }
                }
                const uint64_t bufferWidth    = uint64_t(slot.capacity) * sizeof(uint64_t);
                profile.transientPoolBytes    = device.GetTransientPool().GetStats().bytes;
                profile.queryBytes            = 2 * bufferWidth;
                readbackBytes                 = uint64_t(count) * sizeof(uint64_t);
                plan.encoder->profileHeap     = heap.Get();
                plan.encoder->profileReadback = readback.Get();
                return {};
            }
            FrameGpuProfileResult Read() const override
            {
                void             *data = nullptr;
                const D3D12_RANGE range{0, static_cast<SIZE_T>(readbackBytes)};
                const auto        status = readback->Map(0, &range, &data);
                if (FAILED(status) || !data)
                    return FrameError{FrameErrorCode::INVALID_STATE, "Timestamp readback mapping failed", D3D12Error(status)};
                const auto *timestamps   = static_cast<const uint64_t *>(data);
                const auto  duration     = [&](uint32_t first) { return double(timestamps[first + 1] - timestamps[first]) * 1000.0 / frequency; };
                auto        result       = profile;
                result.totalMilliseconds = duration(0);
                for (auto &interval : result.intervals)
                    interval.milliseconds = duration(2 + 2 * interval.pass);
                const D3D12_RANGE written{0, 0};
                readback->Unmap(0, &written);
                return result;
            }

        private:
            ComPtr<ID3D12QueryHeap> heap;
            ComPtr<ID3D12Resource>  readback;
            uint64_t                frequency = 0, readbackBytes = 0;
            FrameGpuProfile         profile;
        };
    } // namespace
    struct D3D12DeviceFrameContext::EncodingSession : FrameEncodingBatch<D3D12CompiledFrame, CommandBuffer *, D3D12Profile> {};
    struct D3D12DeviceFrameContext::State {
        struct Descriptors {
            ComPtr<ID3D12DescriptorHeap> heap;
            uint32_t                     cursor = 0;
        };
        struct CompileCheckpoint {
            uint64_t                scratch = 0;
            std::array<uint32_t, 4> descriptors{};
        };
        FrameAllocationLimits                                                      limits;
        std::vector<std::array<Descriptors, 4>>                                    descriptors;
        std::vector<D3D12QuerySlot>                                                querySlots;
        uint64_t                                                                   timestampFrequency = 0;
        CompileCheckpoint                                                          checkpoint;
        std::vector<std::vector<WorkerPartition<D3D12CommandPool, D3D12CommandBuffer *>>> partitions;
        std::vector<WorkerPartition<D3D12CommandPool, D3D12CommandBuffer *>>              coordinatorPartitions;
        std::unique_ptr<ThreadPool>                                                       pool;
        std::unique_ptr<EncodingSession>                                                  session;
        uint32_t                                                                          maxRecordings = 0;
        bool                                                                              gpuProfiling  = false;
        bool Encode(D3D12Device &device, EncodingSession &batch, uint32_t batchIndex, uint32_t worker, bool serial = false)
        {
            if (batch.cancelled.load(std::memory_order_acquire))
                return true;
            const auto &lease     = batch.ticket.frame.lease;
            auto       &partition = serial ? coordinatorPartitions[lease.slot] : partitions[lease.slot][worker];
            auto        fail      = [&](GpuError error) {
                batch.errors[batchIndex] = FrameError{FrameErrorCode::ENCODE_FAILED, {}, error};
                return false;
            };
            // Each encoding session gets a monotonic sessionId so same-lease retries reset worker pools cleanly.
            if (partition.sessionId != batch.ticket.sessionId) {
                const auto reset = partition.pool->TryReset();
                if (!reset.Succeeded())
                    return fail(reset.error);
                partition.sessionId = batch.ticket.sessionId;
                partition.issued    = 0;
            }
            const auto &encoder = *batch.plan->encoder;
            const auto  ordinal = partition.issued;
            if (ordinal == partition.commands.size()) {
                auto allocation = partition.pool->AllocateChecked(encoder.requiresDepthResolve);
                if (const auto *error = std::get_if<GpuError>(&allocation))
                    return fail(*error);
                partition.commands.push_back(std::get<D3D12CommandBuffer *>(allocation));
            }
            ++partition.issued;
            auto      *command = partition.commands[ordinal];
            const auto begun   = command->BeginAfterPoolReset(encoder.requiresDepthResolve);
            if (FAILED(begun))
                return fail(D3D12Error(begun));
            std::optional<FrameError> customError;
            if (serial)
                customError = encoder.EncodeCoordinatorBatch(device.GetFunctions(), *command, command->GetNativeHandle(),
                                                             command->GetNativeHandle1(), encoder.batches[batchIndex]);
            else
                encoder.EncodeParallelBatch(device.GetFunctions(), command->GetNativeHandle(), command->GetNativeHandle1(),
                                            encoder.batches[batchIndex]);
            const auto ended = command->EndChecked();
            if (customError && (SUCCEEDED(ended) || customError->code == FrameErrorCode::DEVICE_LOST ||
                                customError->cause.code == GpuErrorCode::DEVICE_LOST)) {
                batch.errors[batchIndex] = std::move(*customError);
                return false;
            }
            if (FAILED(ended))
                return fail(D3D12Error(ended));
            batch.fragments[batchIndex] = command;
            return true;
        }
    };
    D3D12DeviceFrameContext::D3D12DeviceFrameContext(D3D12Device *device) : state(std::make_unique<State>()), device(device)
    {
    }
    D3D12DeviceFrameContext::~D3D12DeviceFrameContext()
    {
        if (state->session)
            state->session->cancelled.store(true, std::memory_order_release);
        if (state->pool)
            state->pool->WaitIdle();
        state->session.reset();
        // Worker command storage outlives every CPU borrower and submitted GPU use.
        if (!state->partitions.empty() || !state->coordinatorPartitions.empty())
            device->GetQueue(QueueType::GRAPHICS)->WaitIdle();
    }
    bool D3D12DeviceFrameContext::InitBackend(const DeviceFrameContextInitInfo &info)
    {
        state->gpuProfiling = info.gpuProfiling;
        state->limits       = info.allocations;
        if (info.allocations.samplerDescriptors > D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE ||
            info.allocations.resourceDescriptors > D3D12_MAX_SHADER_VISIBLE_DESCRIPTOR_HEAP_SIZE_TIER_1)
            return false;
        state->descriptors.resize(info.inflightNum);
        state->querySlots.resize(info.inflightNum);
        state->maxRecordings = info.maxRecordingsPerSlot;
        state->coordinatorPartitions.resize(info.inflightNum);
        for (auto &partition : state->coordinatorPartitions) {
            partition.pool = std::make_unique<D3D12CommandPool>(*device, D3D12_COMMAND_LIST_TYPE_DIRECT, true);
            if (!partition.pool->Init())
                return false;
        }
        if (info.parallelNum > 1) {
            state->partitions.resize(info.inflightNum);
            for (auto &slot : state->partitions) {
                slot.resize(info.parallelNum);
                for (auto &partition : slot) {
                    partition.pool = std::make_unique<D3D12CommandPool>(*device, D3D12_COMMAND_LIST_TYPE_DIRECT, true);
                    if (!partition.pool->Init())
                        return false;
                }
            }
            state->pool = std::make_unique<ThreadPool>(info.parallelNum, [](uint32_t index) { return new FrameEncodeWorker(index); });
        }
        return true;
    }
    uint32_t D3D12DeviceFrameContext::GetParallelWorkerCount() const noexcept
    {
        return state->pool ? state->pool->GetThreadCount() : 1u;
    }
    uint32_t D3D12DeviceFrameContext::GetMaxRecordings() const noexcept
    {
        return state->maxRecordings;
    }
    bool D3D12DeviceFrameContext::SetGpuProfilingEnabled(bool enabled)
    {
        state->gpuProfiling = enabled;
        return true;
    }
    bool D3D12DeviceFrameContext::IsGpuProfilingEnabled() const
    {
        return state->gpuProfiling;
    }
    FrameBufferStorageResult D3D12DeviceFrameContext::CreateFrameBuffer(const Buffer::Descriptor &desc)
    {
        CounterPtr<D3D12Buffer> buffer(new D3D12Buffer(*device));
        if (!buffer->Init(desc))
            return FrameError{FrameErrorCode::OUT_OF_MEMORY, {}, D3D12Error(buffer->GetCreateResult())};
        uint8_t *mapped = nullptr;
        if (desc.memory != MemoryType::GPU_ONLY) {
            mapped = buffer->Map();
            if (!mapped)
                return FrameError{FrameErrorCode::INVALID_STATE, {}, D3D12Error(buffer->GetMapResult())};
        }
        return FrameBufferStorage{std::move(buffer), mapped};
    }
    FrameOperationResult D3D12DeviceFrameContext::ResetLeaseResources(uint32_t slot) noexcept
    {
        for (auto &partition : state->descriptors[slot])
            partition.cursor = 0;
        return FrameOperationComplete{};
    }
    FrameBufferAllocation D3D12DeviceFrameContext::AllocateCopyScratch(const DeviceFrameLease &lease, uint64_t size)
    {
        auto allocation = AllocateScratch(lease, size, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
        if (auto *error = std::get_if<FrameError>(&allocation); error && error->code == FrameErrorCode::OUT_OF_MEMORY && error->message.empty())
            error->message = "DX12 image copy scratch allocation failed (requested=" + std::to_string(size) +
                             ", used=" + std::to_string(GetScratchCursor(lease)) + ", budget=" + std::to_string(state->limits.scratchBytes) + ")";
        return allocation;
    }
    D3D12DescriptorAllocation
    D3D12DeviceFrameContext::AllocateDescriptors(const DeviceFrameLease &lease, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t count)
    {
        auto valid = ValidateCompileLease(lease);
        if (auto *error = std::get_if<FrameError>(&valid))
            return std::move(*error);
        if (type < D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || type >= D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES || !count)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT};
        const uint32_t capacities[] = {state->limits.resourceDescriptors, state->limits.samplerDescriptors, state->limits.renderTargets,
                                       state->limits.renderTargets};
        auto          &partition    = state->descriptors[lease.slot][type];
        if (count > capacities[type] - partition.cursor)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY};
        const bool visible = type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
        if (!partition.heap) {
            const D3D12_DESCRIPTOR_HEAP_DESC desc{type, capacities[type],
                                                  visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
            const auto status = device->GetFunctions().createDescriptorHeap(device->GetNativeHandle(), &desc, partition.heap.GetAddressOf());
            if (FAILED(status)) {
                FrameError error{FrameErrorCode::COMPILE_FAILED, {}, D3D12Error(status)};
                ObserveFailure(error);
                return error;
            }
        }
        D3D12FrameDescriptors result;
        result.heap       = partition.heap;
        const auto offset = uint64_t{partition.cursor} * device->GetNativeHandle()->GetDescriptorHandleIncrementSize(type);
        result.cpu        = partition.heap->GetCPUDescriptorHandleForHeapStart();
        result.cpu.ptr += static_cast<SIZE_T>(offset);
        if (visible) {
            result.gpu = partition.heap->GetGPUDescriptorHandleForHeapStart();
            result.gpu.ptr += offset;
        }
        partition.cursor += count;
        return result;
    }

    void D3D12DeviceFrameContext::BeginCompileTransaction(const DeviceFrameLease &lease) noexcept
    {
        state->checkpoint.scratch = GetScratchCursor(lease);
        for (uint32_t i = 0; i < state->checkpoint.descriptors.size(); ++i)
            state->checkpoint.descriptors[i] = state->descriptors[lease.slot][i].cursor;
    }
    std::optional<FrameError> D3D12DeviceFrameContext::RollbackCompileTransaction(const DeviceFrameLease &lease) noexcept
    {
        RestoreScratchCursor(lease, state->checkpoint.scratch);
        for (uint32_t i = 0; i < state->checkpoint.descriptors.size(); ++i)
            state->descriptors[lease.slot][i].cursor = state->checkpoint.descriptors[i];
        return {};
    }
    BackendCompileResult D3D12DeviceFrameContext::CompileGraph(const DeviceFrameLease &lease, std::shared_ptr<const FrozenFrameGraph> graph)
    {
        D3D12FrameCompiler compiler(*device, *this, lease);
        auto               result = compiler.Compile(std::move(graph));
        if (auto *error = std::get_if<FrameError>(&result))
            return std::move(*error);
        if (std::holds_alternative<FrameNoWork>(result))
            return FrameNoWork{};
        auto  plan = std::move(std::get<std::unique_ptr<D3D12CompiledFrame>>(result));
        auto *raw  = plan.get();
        return BackendCompilePlan{std::move(plan), raw->graph.get(), &raw->resources, raw->finalImageContents, &raw->reservation};
    }
    FrameRecordResult D3D12DeviceFrameContext::Finish(EncodingSession &batch)
    {
        FrameRecordingInputs inputs;
        {
            const auto poolStats = device->GetTransientPool().GetStats();
            const auto gfxPso    = device->GetFramePipelineCache().GetStats();
            const auto cmpPso    = device->GetFrameComputePipelineCache().GetStats();
            const auto slot      = batch.plan->reservation.identity.lease.slot;
            PopulateCommonFrameGraphTelemetry(*batch.plan->graph, batch.plan->livePasses, batch.plan->resources, poolStats, inputs.telemetry);
            uint32_t barriers = 0;
            for (const auto &task : batch.plan->encoder->tasks)
                barriers += static_cast<uint32_t>(task.beforeAliasing.size() + task.before.size() + task.after.size() + task.initializeImages.size());
            uint32_t parallelBatches = 0;
            for (const auto &b : batch.plan->encoder->batches)
                if (!b.coordinatorOnly)
                    ++parallelBatches;
            inputs.telemetry.barriers                = barriers;
            inputs.telemetry.encodeWorkers           = GetParallelWorkerCount();
            inputs.telemetry.encodeTasks             = static_cast<uint32_t>(batch.plan->encoder->tasks.size());
            inputs.telemetry.encodeBatches           = static_cast<uint32_t>(batch.plan->encoder->batches.size());
            inputs.telemetry.encodeSerialFallback    = inputs.telemetry.encodeWorkers > 1u && parallelBatches <= 1u;
            inputs.telemetry.psoHits                 = gfxPso.hits + cmpPso.hits;
            inputs.telemetry.psoMisses               = gfxPso.misses + cmpPso.misses;
            inputs.telemetry.resourceDescriptorsUsed = state->descriptors[slot][D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV].cursor;
            inputs.telemetry.elidedStoreOps          = batch.plan->elidedStoreOps;
            inputs.telemetry.samplerDescriptorsUsed  = state->descriptors[slot][D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER].cursor;
        }
        auto payload    = std::make_shared<FrameGpuPayload<D3D12FrameEncoder>>(std::move(batch.plan->resources), std::move(batch.plan->encoder));
        inputs.profile  = std::move(batch.profile);
        inputs.commands = std::move(batch.fragments);
        inputs.onAccepted      = [payload]() { payload->resources.CommitNativeStates(); };
        inputs.onIndeterminate = [payload]() { payload->resources.InvalidateNativeStates(); };
        inputs.payload    = std::move(payload);
        inputs.receipt  = {std::move(batch.plan->graph), std::move(batch.plan->livePasses)};
        return FinishPlanRecording(batch.plan->reservation, std::move(inputs));
    }
    FrameDispatchResult D3D12DeviceFrameContext::Dispatch(std::unique_ptr<BackendCompiledFrame> &compiled)
    {
        if (!MatchesIssuedPlan(compiled))
            return FrameError{FrameErrorCode::WRONG_CONTEXT};
        auto *plan    = static_cast<D3D12CompiledFrame *>(compiled.get());
        auto  started = BeginEncoding(plan->reservation);
        if (std::holds_alternative<FrameError>(started))
            return started;
        auto batch    = std::make_unique<EncodingSession>();
        batch->ticket = std::get<EncodingTicket>(started);
        batch->plan.reset(static_cast<D3D12CompiledFrame *>(compiled.release()));
        ClearIssuedPlan();
        const auto ticket = batch->ticket;
        if (state->gpuProfiling) {
            batch->profile = std::make_shared<D3D12Profile>();
            if (auto error = batch->profile->Init(*device, state->querySlots[ticket.frame.lease.slot], state->timestampFrequency, *batch->plan)) {
                PublishEncoding(ticket, *error);
                return ticket;
            }
        }
        const auto &batches     = batch->plan->encoder->batches;
        uint32_t    parallelCnt = 0;
        for (const auto &b : batches)
            if (!b.coordinatorOnly)
                ++parallelCnt;
        const bool serial = !state->pool || plan->coordinatorOnly || parallelCnt <= 1;
        if (serial) {
            if (batches.size() > state->maxRecordings) {
                PublishEncoding(ticket, FrameError{FrameErrorCode::OUT_OF_MEMORY, "DX12 encode task/recording budget exceeded"});
                return ticket;
            }
            batch->fragments.resize(batches.size());
            batch->errors.resize(batches.size());
            for (uint32_t i = 0; i < batches.size(); ++i) {
                if (!state->Encode(*device, *batch, i, 0, true)) {
                    PublishEncoding(ticket, std::move(*batch->errors[i]));
                    return ticket;
                }
            }
            PublishEncoding(ticket, Finish(*batch));
            return ticket;
        }
        if (batches.size() > state->maxRecordings) {
            PublishEncoding(ticket, FrameError{FrameErrorCode::OUT_OF_MEMORY, "DX12 encode task/recording budget exceeded"});
            return ticket;
        }
        batch->fragments.resize(batches.size());
        batch->errors.resize(batches.size());
        for (uint32_t i = 0; i < batches.size(); ++i) {
            if (batches[i].coordinatorOnly) {
                if (!state->Encode(*device, *batch, i, 0, true)) {
                    PublishEncoding(ticket, std::move(*batch->errors[i]));
                    return ticket;
                }
            }
        }
        if (auto error = DispatchParallelBatch(*state->pool, state->maxRecordings, batch, batches.size(), GetEncodingWakeup(),
                                               "DX12 encode task/recording budget exceeded", "DX12 dispatcher rejected the batch",
                                               [this](EncodingSession &session, uint32_t batchIndex, uint32_t worker) {
                                                   if (session.plan->encoder->batches[batchIndex].coordinatorOnly)
                                                       return true;
                                                   return state->Encode(*device, session, batchIndex, worker, false);
                                               })) {
            PublishEncoding(ticket, std::move(*error));
            return ticket;
        }
        state->session = std::move(batch);
        return ticket;
    }
    FrameCollectResult D3D12DeviceFrameContext::TryCollect(const EncodingTicket &ticket)
    {
        if (PollParallelBatch(
                state->session, ticket, [this](EncodingSession &session) { return Finish(session); },
                [this](const EncodingTicket &t, FrameRecordResult r) { PublishEncoding(t, std::move(r)); },
                [this](const EncodingTicket &t) { PublishCancelledEncoding(t); }))
            return FramePending{};
        return BackendFrameContext::TryCollect(ticket);
    }
    FrameOperationResult D3D12DeviceFrameContext::Cancel(const EncodingTicket &ticket)
    {
        if (auto valid = ValidateCancelTicket(ticket); std::holds_alternative<FrameError>(valid))
            return valid;
        if (state->session && state->session->ticket == ticket) {
            state->session->cancelled.store(true, std::memory_order_release);
            return FrameOperationComplete{};
        }
        return BackendFrameContext::Cancel(ticket);
    }
} // namespace sky::aurora
