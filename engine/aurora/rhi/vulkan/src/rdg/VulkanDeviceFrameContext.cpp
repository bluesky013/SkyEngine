
#include <rdg/VulkanDeviceFrameContext.h>

#include "VulkanDeviceCapabilities.h"
#include "VulkanFrameCompiler.h"
#include "VulkanFramebufferCache.h"
#include "VulkanGraphResources.h"
#include "VulkanRenderPassCache.h"
#include <VulkanCommandPool.h>
#include <VulkanDevice.h>
#include <VulkanInstance.h>
#include <VulkanShader.h>
#include <algorithm>
#include <common/FrameEncodingDispatcher.h>
#include <core/logger/Logger.h>
#include <core/profile/Profiler.h>

namespace sky::aurora {
    namespace {
        struct VulkanQuerySlot {
            VkQueryPool pool     = VK_NULL_HANDLE;
            uint32_t    capacity = 0;
        };
        class VulkanProfile final : public FrameGpuProfileReader {
        public:
            explicit VulkanProfile(VulkanDevice &device) : device(device)
            {
            }
            // Pool is owned by the per-slot VulkanQuerySlot and outlives submission retirement.
            std::optional<FrameError> Init(VulkanQuerySlot &slot, uint64_t cachedMask, double cachedPeriod, const VulkanCompiledFrame &plan)
            {
                const auto &fn = device.GetDeviceFn();
                if (!fn.vkCreateQueryPool || !fn.vkDestroyQueryPool || !fn.vkCmdResetQueryPool || !fn.vkCmdWriteTimestamp ||
                    !fn.vkGetQueryPoolResults)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Vulkan timestamp entry points unavailable"};
                if (!cachedMask)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Graphics queue has no timestamp support"};
                mask               = cachedMask;
                period             = cachedPeriod;
                const auto &passes = plan.graph->GetData().passes;
                if (passes.size() > 4096)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Profiling supports at most 4096 graph passes"};
                querySlots.assign(passes.size(), UINT32_MAX);
                for (const auto pass : plan.livePasses) {
                    std::string label;
                    if (const auto *raster = std::get_if<FrameRasterPass>(&passes[pass]))
                        label = raster->profileLabel.empty() ? "raster" : raster->profileLabel;
                    else if (const auto *copy = std::get_if<BufferCopyPass>(&passes[pass]); copy && !copy->profileLabel.empty())
                        label = copy->profileLabel;
                    else if (const auto *imgCopy = std::get_if<BufferImageCopyPass>(&passes[pass]); imgCopy && !imgCopy->profileLabel.empty())
                        label = imgCopy->profileLabel;
                    else if (const auto *clear = std::get_if<ClearImagePass>(&passes[pass]); clear && !clear->profileLabel.empty())
                        label = clear->profileLabel;
                    else if (const auto *compute = std::get_if<FrameComputePass>(&passes[pass]); compute && !compute->profileLabel.empty())
                        label = compute->profileLabel;
                    else if (const auto *custom = std::get_if<FrameCustomPass>(&passes[pass]); custom && !custom->profileLabel.empty())
                        label = custom->profileLabel;
                    else
                        continue;
                    const uint32_t denseSlot = 2 + 2 * static_cast<uint32_t>(profile.intervals.size());
                    querySlots[pass]         = denseSlot;
                    profile.intervals.push_back({pass, std::move(label), 0});
                }
                queryCount = 2 + 2 * static_cast<uint32_t>(profile.intervals.size());
                if (!slot.pool || slot.capacity < queryCount) {
                    if (slot.pool) {
                        fn.vkDestroyQueryPool(device.GetNativeHandle(), slot.pool, nullptr);
                        slot.pool     = VK_NULL_HANDLE;
                        slot.capacity = 0;
                    }
                    const uint32_t        allocated = std::max<uint32_t>(queryCount, 64u);
                    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                    info.queryType     = VK_QUERY_TYPE_TIMESTAMP;
                    info.queryCount    = allocated;
                    const auto created = fn.vkCreateQueryPool(device.GetNativeHandle(), &info, nullptr, &slot.pool);
                    if (created != VK_SUCCESS)
                        return VulkanFrameError(created, FrameErrorCode::OUT_OF_MEMORY);
                    slot.capacity = allocated;
                }
                pool                       = slot.pool;
                profile.transientPoolBytes = device.GetTransientPool().GetStats().bytes;
                profile.queryBytes         = uint64_t(slot.capacity) * sizeof(uint64_t);
                return {};
            }
            FrameGpuProfileResult Read() const override
            {
                auto                  result = profile;
                std::vector<uint64_t> timestamps(queryCount, 0);
                // Dense [0, queryCount) slots are all written on the GPU, allowing a single batched readback call.
                const auto status = device.GetDeviceFn().vkGetQueryPoolResults(
                    device.GetNativeHandle(), pool, 0, queryCount, timestamps.size() * sizeof(uint64_t), timestamps.data(), sizeof(uint64_t),
                    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
                if (status != VK_SUCCESS)
                    return VulkanFrameError(status, FrameErrorCode::INVALID_STATE);
                result.totalMilliseconds = double((timestamps[1] - timestamps[0]) & mask) * period * 1.e-6;
                for (size_t i = 0; i < result.intervals.size(); ++i) {
                    const size_t base          = 2 + 2 * i;
                    result.intervals[i].milliseconds = double((timestamps[base + 1] - timestamps[base]) & mask) * period * 1.e-6;
                }
                return result;
            }
            VkQueryPool           pool       = VK_NULL_HANDLE;
            uint32_t              queryCount = 0;
            std::vector<uint32_t> querySlots;

        private:
            VulkanDevice   &device;
            uint64_t        mask   = 0;
            double          period = 0;
            FrameGpuProfile profile;
        };
    } // namespace
    struct VulkanDeviceFrameContext::EncodingSession : FrameEncodingBatch<VulkanCompiledFrame, VkCommandBuffer, VulkanProfile> {};
    struct VulkanDeviceFrameContext::State {
        struct Descriptors {
            VkDescriptorPool             pool      = VK_NULL_HANDLE;
            uint32_t                     resources = 0, samplers = 0, sets = 0;
            std::vector<VkDescriptorSet> allocated;
        };
        struct CompileCheckpoint {
            uint32_t resources = 0, samplers = 0, sets = 0;
            size_t   allocated = 0;
        };
        FrameAllocationLimits                                                      limits;
        std::vector<Descriptors>                                                   descriptors;
        std::vector<VulkanQuerySlot>                                               querySlots;
        uint64_t                                                                   timestampMask   = 0;
        double                                                                     timestampPeriod = 0;
        CompileCheckpoint                                                          checkpoint;
        std::vector<std::vector<WorkerPartition<VulkanCommandPool, VkCommandBuffer>>> partitions;
        std::unique_ptr<ThreadPool>                                                pool;
        std::unique_ptr<EncodingSession>                                           session;
        uint32_t                                                                   maxRecordings = 0;
        bool                                                                       gpuProfiling  = false;

        bool Encode(VulkanDevice &device, EncodingSession &batch, uint32_t taskIndex, uint32_t worker)
        {
            SKY_PROFILE_NAME("VkEncode::EncodeFragment")
            if (batch.cancelled.load(std::memory_order_acquire))
                return true;
            const auto &lease     = batch.ticket.frame.lease;
            auto       &partition = partitions[lease.slot][worker];
            const auto &fn        = device.GetDeviceFn();
            auto        fail      = [&](VkResult status) {
                batch.errors[taskIndex] = VulkanFrameError(status, FrameErrorCode::ENCODE_FAILED);
                return false;
            };
            // Each encoding session gets a monotonic sessionId so same-lease retries reset worker pools cleanly.
            if (partition.sessionId != batch.ticket.sessionId) {
                const auto reset = fn.vkResetCommandPool(device.GetNativeHandle(), partition.pool->GetNativeHandle(), 0);
                if (reset != VK_SUCCESS)
                    return fail(reset);
                partition.sessionId = batch.ticket.sessionId;
                partition.issued    = 0;
            }
            const auto ordinal = partition.issued++;
            if (ordinal == partition.commands.size()) {
                VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                allocation.commandPool        = partition.pool->GetNativeHandle();
                allocation.level              = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
                allocation.commandBufferCount = 1;
                VkCommandBuffer command       = VK_NULL_HANDLE;
                const auto      status        = fn.vkAllocateCommandBuffers(device.GetNativeHandle(), &allocation, &command);
                if (status != VK_SUCCESS) {
                    --partition.issued;
                    return fail(status);
                }
                partition.commands.push_back(command);
            }
            const auto                              command = partition.commands[ordinal];
            const auto                             &task    = batch.plan->encodeTasks[taskIndex];
            const auto                             &pass    = batch.plan->rasterPasses[task.rasterPass];
            VkCommandBufferInheritanceInfo          inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
            VkCommandBufferInheritanceRenderingInfo rendering{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO};
            if (const auto *traditional = std::get_if<VulkanRenderPassInheritance>(&pass.inheritance))
                inheritance = traditional->GetInfo();
            else {
                rendering         = std::get<VulkanRenderingInheritance>(pass.inheritance).GetInfo();
                inheritance.pNext = &rendering;
            }
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags            = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
            begin.pInheritanceInfo = &inheritance;
            const auto begun       = fn.vkBeginCommandBuffer(command, &begin);
            if (begun != VK_SUCCESS)
                return fail(begun);
            batch.plan->encoder->EncodeFragment(fn, command, pass, task);
            const auto ended = fn.vkEndCommandBuffer(command);
            if (ended != VK_SUCCESS)
                return fail(ended);
            batch.fragments[taskIndex] = command;
            return true;
        }
    };

    VulkanDeviceFrameContext::VulkanDeviceFrameContext(VulkanDevice *device) : device(device), state(std::make_unique<State>())
    {
    }
    VulkanDeviceFrameContext::~VulkanDeviceFrameContext()
    {
        if (state->pool) {
            if (state->session)
                state->session->cancelled.store(true, std::memory_order_release);
            state->pool->WaitIdle();
            state->session.reset();
        }
        // Native slot resources must outlive submitted work, including serial recording.
        if (!state->descriptors.empty())
            device->GetQueue(QueueType::GRAPHICS)->WaitIdle();
        for (auto &query : state->querySlots)
            if (query.pool)
                device->GetDeviceFn().vkDestroyQueryPool(device->GetNativeHandle(), query.pool, nullptr);
        for (auto &partition : state->descriptors)
            if (partition.pool)
                device->GetDeviceFn().vkDestroyDescriptorPool(device->GetNativeHandle(), partition.pool, nullptr);
    }
    bool VulkanDeviceFrameContext::InitBackend(const DeviceFrameContextInitInfo &info)
    {
        state->gpuProfiling = info.gpuProfiling;
        state->limits       = info.allocations;
        state->descriptors.resize(info.inflightNum);
        state->querySlots.resize(info.inflightNum);
        {
            const auto &instFn = device->GetVulkanInstance().GetInstanceFn();
            uint32_t    count  = 0;
            instFn.vkGetPhysicalDeviceQueueFamilyProperties(device->GetGpuHandle(), &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            instFn.vkGetPhysicalDeviceQueueFamilyProperties(device->GetGpuHandle(), &count, families.data());
            const auto family = device->GetQueueFamilyIndex(QueueType::GRAPHICS);
            if (family < count && families[family].timestampValidBits && families[family].timestampValidBits <= 64) {
                const auto bits        = families[family].timestampValidBits;
                state->timestampMask   = bits == 64 ? UINT64_MAX : (uint64_t{1} << bits) - 1;
                state->timestampPeriod = device->GetLimits().timestampPeriod;
            }
        }
        const auto &fn = device->GetDeviceFn();
        if (!device->IsDynamicRenderingEnabled()) {
            if (!fn.vkCreateRenderPass2 || !fn.vkDestroyRenderPass || !fn.vkCreateFramebuffer || !fn.vkDestroyFramebuffer ||
                !fn.vkCmdBeginRenderPass2 || !fn.vkCmdNextSubpass2 || !fn.vkCmdEndRenderPass2)
                return false;
            compiler = std::make_unique<VulkanRenderPassCompiler>(*device);
        } else {
            if (!fn.vkCmdBeginRendering || !fn.vkCmdEndRendering)
                return false;
            compiler = std::make_unique<VulkanDynamicRenderingCompiler>(*device);
        }
        state->maxRecordings = info.maxRecordingsPerSlot;
        if (info.parallelNum > 1) {
            if (!fn.vkCmdExecuteCommands)
                return false;
            state->partitions.resize(info.inflightNum);
            for (auto &slot : state->partitions) {
                slot.resize(info.parallelNum);
                for (auto &partition : slot) {
                    partition.pool = std::make_unique<VulkanCommandPool>(*device, device->GetQueueFamilyIndex(QueueType::GRAPHICS),
                                                                         VK_COMMAND_BUFFER_LEVEL_SECONDARY, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT);
                    if (!partition.pool->Init())
                        return false;
                }
            }
            state->pool = std::make_unique<ThreadPool>(info.parallelNum, [](uint32_t index) { return new FrameEncodeWorker(index); });
        }
        return true;
    }
    uint32_t VulkanDeviceFrameContext::GetParallelWorkerCount() const noexcept
    {
        return state->pool ? state->pool->GetThreadCount() : 1u;
    }
    uint32_t VulkanDeviceFrameContext::GetMaxRecordings() const noexcept
    {
        return state->maxRecordings;
    }
    bool VulkanDeviceFrameContext::SetGpuProfilingEnabled(bool enabled)
    {
        if (enabled && !state->timestampMask)
            return false;
        state->gpuProfiling = enabled;
        return true;
    }
    bool VulkanDeviceFrameContext::IsGpuProfilingEnabled() const
    {
        return state->gpuProfiling;
    }
    FrameBufferStorageResult VulkanDeviceFrameContext::CreateFrameBuffer(const Buffer::Descriptor &desc)
    {
        CounterPtr<VulkanBuffer> buffer(new VulkanBuffer(*device));
        if (!buffer->Init(desc))
            return VulkanFrameError(buffer->GetCreateResult(), FrameErrorCode::OUT_OF_MEMORY);
        uint8_t *mapped = nullptr;
        if (desc.memory != MemoryType::GPU_ONLY) {
            if (!buffer->IsHostCoherent())
                return FrameError{FrameErrorCode::UNSUPPORTED, "Frame buffers require host-coherent memory"};
            mapped = buffer->Map();
            if (!mapped)
                return VulkanFrameError(buffer->GetMapResult(), FrameErrorCode::INVALID_STATE);
        }
        return FrameBufferStorage{std::move(buffer), mapped};
    }
    FrameOperationResult VulkanDeviceFrameContext::ResetLeaseResources(uint32_t slot) noexcept
    {
        auto &partition = state->descriptors[slot];
        if (partition.pool) {
            const auto status = device->GetDeviceFn().vkResetDescriptorPool(device->GetNativeHandle(), partition.pool, 0);
            if (status != VK_SUCCESS)
                return VulkanFrameError(status, FrameErrorCode::INVALID_STATE);
        }
        partition.resources = partition.samplers = partition.sets = 0;
        partition.allocated.clear();
        return FrameOperationComplete{};
    }
    std::variant<FrameError, VkDescriptorSet>
    VulkanDeviceFrameContext::AllocateDescriptorSet(const DeviceFrameLease &lease, const Shader &shader, uint32_t set)
    {
        auto valid = ValidateCompileLease(lease);
        if (auto *error = std::get_if<FrameError>(&valid))
            return std::move(*error);
        if (shader.GetDevice() != device)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT};
        const auto &native = static_cast<const VulkanShader &>(shader);
        const auto  layout = native.GetDescriptorSetLayout(set);
        if (!layout)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT};
        uint64_t   resources = 0, samplers = 0;
        const auto found = native.GetBindingPlan().sets.find(set);
        if (found == native.GetBindingPlan().sets.end())
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Physical descriptor set is absent from target binding plan"};
        for (const auto &binding : found->second.bindings)
            (binding.type == ShaderResourceType::SAMPLER ? samplers : resources) += binding.count;
        auto       &partition = state->descriptors[lease.slot];
        const auto &limits    = state->limits;
        if (resources > limits.resourceDescriptors - partition.resources || samplers > limits.samplerDescriptors - partition.samplers ||
            partition.sets == limits.descriptorSets)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Vulkan descriptor budget exhausted (resources=" + std::to_string(partition.resources) +
                                                                 ", samplers=" + std::to_string(partition.samplers) +
                                                                 ", sets=" + std::to_string(partition.sets) + ")"};
        const auto &fn   = device->GetDeviceFn();
        auto        fail = [&](VkResult status) {
            auto error = VulkanFrameError(status, FrameErrorCode::COMPILE_FAILED);
            ObserveFailure(error);
            return error;
        };
        if (!partition.pool) {
            std::vector<VkDescriptorPoolSize> sizes;
            if (limits.samplerDescriptors)
                sizes.push_back({VK_DESCRIPTOR_TYPE_SAMPLER, limits.samplerDescriptors});
            if (limits.resourceDescriptors)
                for (auto type : {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
                                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT})
                    sizes.push_back({type, limits.resourceDescriptors});
            VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            info.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
            info.maxSets       = limits.descriptorSets;
            info.poolSizeCount = static_cast<uint32_t>(sizes.size());
            info.pPoolSizes    = sizes.data();
            const auto status  = fn.vkCreateDescriptorPool(device->GetNativeHandle(), &info, nullptr, &partition.pool);
            if (status != VK_SUCCESS)
                return fail(status);
        }
        VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        info.descriptorPool     = partition.pool;
        info.descriptorSetCount = 1;
        info.pSetLayouts        = &layout;
        VkDescriptorSet result  = VK_NULL_HANDLE;
        const auto      status  = fn.vkAllocateDescriptorSets(device->GetNativeHandle(), &info, &result);
        if (status != VK_SUCCESS)
            return fail(status);
        partition.resources += static_cast<uint32_t>(resources);
        partition.samplers += static_cast<uint32_t>(samplers);
        ++partition.sets;
        partition.allocated.push_back(result);
        return result;
    }

    void VulkanDeviceFrameContext::BeginCompileTransaction(const DeviceFrameLease &lease) noexcept
    {
        const auto &partition = state->descriptors[lease.slot];
        state->checkpoint     = {partition.resources, partition.samplers, partition.sets, partition.allocated.size()};
    }
    std::optional<FrameError> VulkanDeviceFrameContext::RollbackCompileTransaction(const DeviceFrameLease &lease) noexcept
    {
        auto &partition = state->descriptors[lease.slot];
        if (partition.allocated.size() > state->checkpoint.allocated) {
            const auto status = device->GetDeviceFn().vkFreeDescriptorSets(
                device->GetNativeHandle(), partition.pool, static_cast<uint32_t>(partition.allocated.size() - state->checkpoint.allocated),
                partition.allocated.data() + state->checkpoint.allocated);
            if (status != VK_SUCCESS) {
                auto error = VulkanFrameError(status, FrameErrorCode::COMPILE_FAILED);
                ObserveFailure(error);
                return error;
            }
        }
        partition.allocated.resize(state->checkpoint.allocated);
        partition.resources = state->checkpoint.resources;
        partition.samplers  = state->checkpoint.samplers;
        partition.sets      = state->checkpoint.sets;
        return {};
    }
    BackendCompileResult VulkanDeviceFrameContext::CompileGraph(const DeviceFrameLease &lease, std::shared_ptr<const FrozenFrameGraph> graph)
    {
        auto result = compiler->Compile(std::move(graph), *this, lease);
        if (auto *error = std::get_if<FrameError>(&result))
            return std::move(*error);
        if (std::holds_alternative<FrameNoWork>(result))
            return FrameNoWork{};
        auto plan      = std::move(std::get<std::unique_ptr<VulkanCompiledFrame>>(result));
        auto *raw      = plan.get();
        return BackendCompilePlan{std::move(plan), raw->graph.get(), &raw->resources, raw->finalImageContents, &raw->reservation};
    }
    FrameRecordResult VulkanDeviceFrameContext::RecordPrimary(EncodingSession &session)
    {
        SKY_PROFILE_NAME("VkEncode::RecordPrimary")
        auto &plan       = *session.plan;
        auto &profile    = session.profile;
        auto  allocation = AllocatePlanCommand(plan.reservation, 0);
        if (auto *error = std::get_if<FrameError>(&allocation))
            return std::move(*error);
        auto                    *rhi    = std::get<CommandBuffer *>(allocation);
        const auto               native = static_cast<VulkanCommandBuffer *>(rhi)->GetNativeHandle();
        const auto              &fn     = device->GetDeviceFn();
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags      = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        const auto begun = fn.vkBeginCommandBuffer(native, &begin);
        if (begun != VK_SUCCESS)
            return VulkanFrameError(begun, FrameErrorCode::ENCODE_FAILED);
        if (profile) {
            fn.vkCmdResetQueryPool(native, profile->pool, 0, profile->queryCount);
            fn.vkCmdWriteTimestamp(native, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profile->pool, 0);
        }
        plan.encoder->Encode(fn, native, *rhi, session.fragments);
        if (profile)
            fn.vkCmdWriteTimestamp(native, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, profile->pool, 1);
        const auto ended = fn.vkEndCommandBuffer(native);
        if (ended == VK_ERROR_DEVICE_LOST)
            return VulkanFrameError(ended, FrameErrorCode::ENCODE_FAILED);
        if (plan.encoder->encodeError)
            return std::move(*plan.encoder->encodeError);
        if (ended != VK_SUCCESS)
            return VulkanFrameError(ended, FrameErrorCode::ENCODE_FAILED);
        FrameRecordingInputs inputs;
        inputs.profile = std::move(profile);
        {
            const auto  poolStats = device->GetTransientPool().GetStats();
            const auto  gfxPso    = device->GetFramePipelineCache().GetStats();
            const auto  cmpPso    = device->GetFrameComputePipelineCache().GetStats();
            const auto  rpStats   = device->GetRenderPassCache().GetStats();
            const auto  fbStats   = device->GetFramebufferCache().GetStats();
            const auto &descSlot  = state->descriptors[plan.reservation.identity.lease.slot];
            PopulateCommonFrameGraphTelemetry(*plan.graph, plan.livePasses, plan.resources, poolStats, inputs.telemetry);
            inputs.telemetry.barriers                = plan.encoder->totalBarrierCount;
            inputs.telemetry.encodeWorkers           = GetParallelWorkerCount();
            inputs.telemetry.encodeTasks             = static_cast<uint32_t>(plan.encodeTasks.size());
            inputs.telemetry.encodeBatches           = std::max<uint32_t>(1u, static_cast<uint32_t>(plan.encodeTasks.size()));
            inputs.telemetry.encodeSerialFallback    = inputs.telemetry.encodeWorkers > 1u && plan.encodeTasks.size() <= 1u;
            inputs.telemetry.psoHits                 = gfxPso.hits + cmpPso.hits;
            inputs.telemetry.psoMisses               = gfxPso.misses + cmpPso.misses;
            inputs.telemetry.renderPassHits          = rpStats.hits;
            inputs.telemetry.renderPassMisses        = rpStats.misses;
            inputs.telemetry.framebufferHits         = fbStats.hits;
            inputs.telemetry.framebufferMisses       = fbStats.misses;
            inputs.telemetry.framebufferEntries      = static_cast<uint32_t>(fbStats.entries);
            inputs.telemetry.resourceDescriptorsUsed = descSlot.resources;
            inputs.telemetry.samplerDescriptorsUsed  = descSlot.samplers;
            inputs.telemetry.descriptorSetsUsed      = descSlot.sets;
            inputs.telemetry.mergedRenderPasses      = plan.mergedRenderPasses;
            inputs.telemetry.mergedSubpasses         = plan.mergedSubpasses;
            inputs.telemetry.memorylessImages        = plan.memorylessImages;
            inputs.telemetry.memorylessSavedBytes    = plan.memorylessSavedBytes;
            inputs.telemetry.elidedStoreOps          = plan.elidedStoreOps;
        }
        inputs.payload = std::make_shared<FrameGpuPayload<VulkanFrameEncoder>>(
            FrameGpuPayload<VulkanFrameEncoder>{std::move(plan.resources), std::move(plan.encoder)});
        inputs.receipt = {std::move(plan.graph), std::move(plan.livePasses)};
        return FinishPlanRecording(plan.reservation, std::move(inputs));
    }
    FrameDispatchResult VulkanDeviceFrameContext::Dispatch(std::unique_ptr<BackendCompiledFrame> &compiled)
    {
        if (!MatchesIssuedPlan(compiled))
            return FrameError{FrameErrorCode::WRONG_CONTEXT};
        auto *plan    = static_cast<VulkanCompiledFrame *>(compiled.get());
        auto  started = BeginEncoding(plan->reservation);
        if (std::holds_alternative<FrameError>(started))
            return started;
        auto batch    = std::make_unique<EncodingSession>();
        batch->ticket = std::get<EncodingTicket>(started);
        batch->plan.reset(static_cast<VulkanCompiledFrame *>(compiled.release()));
        ClearIssuedPlan();
        const auto ticket = batch->ticket;
        if (state->gpuProfiling) {
            batch->profile = std::make_shared<VulkanProfile>(*device);
            if (auto error = batch->profile->Init(state->querySlots[ticket.frame.lease.slot], state->timestampMask, state->timestampPeriod, *plan)) {
                PublishEncoding(ticket, *error);
                return ticket;
            }
            plan->encoder->profilePool       = batch->profile->pool;
            plan->encoder->profileQuerySlots = batch->profile->querySlots;
        }
        if (!state->pool || plan->encodeTasks.size() <= 1) {
            PublishEncoding(ticket, RecordPrimary(*batch));
            return ticket;
        }
        if (auto error = DispatchParallelBatch(*state->pool, state->maxRecordings, batch, plan->encodeTasks.size(), GetEncodingWakeup(),
                                               "Vulkan encode task/recording budget exceeded", "Vulkan dispatcher rejected the batch",
                                               [this](EncodingSession &session, uint32_t task, uint32_t worker) {
                                                   return state->Encode(*device, session, task, worker);
                                               })) {
            PublishEncoding(ticket, std::move(*error));
            return ticket;
        }
        state->session = std::move(batch);
        return ticket;
    }
    FrameCollectResult VulkanDeviceFrameContext::TryCollect(const EncodingTicket &ticket)
    {
        if (PollParallelBatch(
                state->session, ticket, [this](EncodingSession &session) { return RecordPrimary(session); },
                [this](const EncodingTicket &t, FrameRecordResult r) { PublishEncoding(t, std::move(r)); },
                [this](const EncodingTicket &t) { PublishCancelledEncoding(t); }))
            return FramePending{};
        return BackendFrameContext::TryCollect(ticket);
    }
    FrameOperationResult VulkanDeviceFrameContext::Cancel(const EncodingTicket &ticket)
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
