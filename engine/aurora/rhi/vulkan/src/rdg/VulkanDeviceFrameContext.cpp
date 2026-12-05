
#include <rdg/VulkanDeviceFrameContext.h>

#include "VulkanDeviceCapabilities.h"
#include "VulkanFrameCompiler.h"
#include "VulkanGraphResources.h"
#include <VulkanCommandPool.h>
#include <VulkanDevice.h>
#include <VulkanInstance.h>
#include <VulkanShader.h>
#include <algorithm>
#include <core/async/TaskDispatcher.h>
#include <core/logger/Logger.h>

namespace sky::aurora {
    namespace {
        struct VulkanEncodeWorker final : ThreadContext {
            explicit VulkanEncodeWorker(uint32_t index) : index(index)
            {
            }
            uint32_t index;
        };
        struct WorkerPartition {
            std::unique_ptr<VulkanCommandPool> pool;
            std::vector<VkCommandBuffer>       commands;
            uint64_t                           generation = 0;
            uint32_t                           issued     = 0;
        };
        class VulkanProfile final : public FrameGpuProfileReader {
        public:
            explicit VulkanProfile(VulkanDevice &device) : device(device)
            {
            }
            ~VulkanProfile() override
            {
                if (pool)
                    device.GetDeviceFn().vkDestroyQueryPool(device.GetNativeHandle(), pool, nullptr);
            }
            std::optional<FrameError> Init(const VulkanCompiledFrame &plan)
            {
                const auto &fn = device.GetDeviceFn();
                if (!fn.vkCreateQueryPool || !fn.vkDestroyQueryPool || !fn.vkCmdResetQueryPool || !fn.vkCmdWriteTimestamp ||
                    !fn.vkGetQueryPoolResults)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Vulkan timestamp entry points unavailable"};
                const auto &instance = device.GetVulkanInstance().GetInstanceFn();
                uint32_t    count    = 0;
                instance.vkGetPhysicalDeviceQueueFamilyProperties(device.GetGpuHandle(), &count, nullptr);
                std::vector<VkQueueFamilyProperties> families(count);
                instance.vkGetPhysicalDeviceQueueFamilyProperties(device.GetGpuHandle(), &count, families.data());
                const auto family = device.GetQueueFamilyIndex(QueueType::GRAPHICS);
                if (family >= count || !families[family].timestampValidBits || families[family].timestampValidBits > 64)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Graphics queue has no timestamp support"};
                const auto bits    = families[family].timestampValidBits;
                mask               = bits == 64 ? UINT64_MAX : (uint64_t{1} << bits) - 1;
                period             = device.GetLimits().timestampPeriod;
                const auto &passes = plan.graph->GetData().passes;
                if (passes.size() > 4096)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Profiling supports at most 4096 graph passes"};
                queryCount = 2 + 2 * static_cast<uint32_t>(passes.size());
                VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                info.queryType     = VK_QUERY_TYPE_TIMESTAMP;
                info.queryCount    = queryCount;
                const auto created = fn.vkCreateQueryPool(device.GetNativeHandle(), &info, nullptr, &pool);
                if (created != VK_SUCCESS)
                    return VulkanFrameError(created, FrameErrorCode::OUT_OF_MEMORY);
                for (const auto pass : plan.livePasses) {
                    if (const auto *raster = std::get_if<FrameRasterPass>(&passes[pass]))
                        profile.intervals.push_back({pass, raster->profileLabel.empty() ? "raster" : raster->profileLabel, 0});
                    else if (const auto *copy = std::get_if<BufferCopyPass>(&passes[pass]); copy && !copy->profileLabel.empty())
                        profile.intervals.push_back({pass, copy->profileLabel, 0});
                }
                profile.transientPoolBytes = device.GetTransientPool().GetStats().bytes;
                profile.queryBytes         = uint64_t(queryCount) * sizeof(uint64_t);
                return {};
            }
            FrameGpuProfileResult Read() const override
            {
                auto       result = profile;
                const auto read   = [&](uint32_t first, double &milliseconds) -> std::optional<FrameError> {
                    uint64_t   timestamps[2]{};
                    const auto status = device.GetDeviceFn().vkGetQueryPoolResults(device.GetNativeHandle(), pool, first, 2, sizeof(timestamps),
                                                                                     timestamps, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
                    if (status != VK_SUCCESS)
                        return VulkanFrameError(status, FrameErrorCode::INVALID_STATE);
                    milliseconds = double((timestamps[1] - timestamps[0]) & mask) * period * 1.e-6;
                    return {};
                };
                if (auto error = read(0, result.totalMilliseconds))
                    return *error;
                for (auto &interval : result.intervals)
                    if (auto error = read(2 + 2 * interval.pass, interval.milliseconds))
                        return *error;
                return result;
            }
            VkQueryPool pool       = VK_NULL_HANDLE;
            uint32_t    queryCount = 0;

        private:
            VulkanDevice   &device;
            uint64_t        mask   = 0;
            double          period = 0;
            FrameGpuProfile profile;
        };
    } // namespace
    struct VulkanDeviceFrameContext::EncodingSession {
        std::shared_ptr<VulkanProfile>         profile;
        EncodingTicket                         ticket;
        std::shared_ptr<VulkanCompiledFrame>   plan;
        TaskDispatcher                         dispatcher;
        std::future<DispatchState>             completion;
        std::vector<VkCommandBuffer>           fragments;
        std::vector<std::optional<FrameError>> errors;
        std::atomic_bool                       cancelled{false};
    };
    struct VulkanDeviceFrameContext::State {
        struct Descriptors {
            VkDescriptorPool             pool      = VK_NULL_HANDLE;
            uint32_t                     resources = 0, samplers = 0, sets = 0;
            std::vector<VkDescriptorSet> allocated;
        };
        FrameAllocationLimits                     limits;
        std::vector<Descriptors>                  descriptors;
        std::vector<std::vector<WorkerPartition>> partitions;
        std::unique_ptr<ThreadPool>               pool;
        std::unique_ptr<EncodingSession>          session;
        uint32_t                                  maxRecordings = 0;
        bool                                      gpuProfiling  = false;
        const BackendCompiledFrame               *issuedPlan    = nullptr;
        CompiledFrameIdentity                     issuedIdentity;

        bool Encode(VulkanDevice &device, EncodingSession &batch, uint32_t taskIndex, uint32_t worker)
        {
            if (batch.cancelled.load(std::memory_order_acquire))
                return true;
            const auto &lease     = batch.ticket.frame.lease;
            auto       &partition = partitions[lease.slot][worker];
            const auto &fn        = device.GetDeviceFn();
            auto        fail      = [&](VkResult status) {
                batch.errors[taskIndex] = VulkanFrameError(status, FrameErrorCode::ENCODE_FAILED);
                return false;
            };
            // Only this actual worker touches its partition; a new lease means the old GPU use retired.
            if (partition.generation != lease.generation) {
                const auto reset = fn.vkResetCommandPool(device.GetNativeHandle(), partition.pool->GetNativeHandle(), 0);
                if (reset != VK_SUCCESS)
                    return fail(reset);
                partition.generation = lease.generation;
                partition.issued     = 0;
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
        for (auto &partition : state->descriptors)
            if (partition.pool)
                device->GetDeviceFn().vkDestroyDescriptorPool(device->GetNativeHandle(), partition.pool, nullptr);
    }
    bool VulkanDeviceFrameContext::InitBackend(const DeviceFrameContextInitInfo &info)
    {
        state->gpuProfiling = info.gpuProfiling;
        state->limits       = info.allocations;
        state->descriptors.resize(info.inflightNum);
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
                                                                         VK_COMMAND_BUFFER_LEVEL_SECONDARY);
                    if (!partition.pool->Init())
                        return false;
                }
            }
            state->pool = std::make_unique<ThreadPool>(info.parallelNum, [](uint32_t index) { return new VulkanEncodeWorker(index); });
        }
        return true;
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

    FrameCompileResult VulkanDeviceFrameContext::Compile(const DeviceFrameLease &lease, std::shared_ptr<const FrozenFrameGraph> graph)
    {
        auto valid = ValidateCompileLease(lease);
        if (auto *error = std::get_if<FrameError>(&valid))
            return std::move(*error);
        if (!graph)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT};
        auto      &partition = state->descriptors[lease.slot];
        const auto resources = partition.resources, samplers = partition.samplers, sets = partition.sets;
        const auto cursor   = partition.allocated.size();
        auto       rollback = [&]() -> std::optional<FrameError> {
            if (partition.allocated.size() > cursor) {
                const auto status = device->GetDeviceFn().vkFreeDescriptorSets(device->GetNativeHandle(), partition.pool,
                                                                                     static_cast<uint32_t>(partition.allocated.size() - cursor),
                                                                                     partition.allocated.data() + cursor);
                if (status != VK_SUCCESS) {
                    auto error = VulkanFrameError(status, FrameErrorCode::COMPILE_FAILED);
                    ObserveFailure(error);
                    return error;
                }
            }
            partition.allocated.resize(cursor);
            partition.resources = resources;
            partition.samplers  = samplers;
            partition.sets      = sets;
            return {};
        };
        auto result = compiler->Compile(std::move(graph), *this, lease);
        if (auto *error = std::get_if<FrameError>(&result)) {
            ObserveFailure(*error);
            if (auto failure = rollback(); failure && error->cause.code != GpuErrorCode::DEVICE_LOST)
                return std::move(*failure);
            return std::move(*error);
        }
        if (std::holds_alternative<FrameNoWork>(result)) {
            if (auto failure = rollback())
                return std::move(*failure);
            return FrameNoWork{};
        }
        auto plan     = std::move(std::get<std::unique_ptr<VulkanCompiledFrame>>(result));
        auto reserved = ReservePlan(lease, *plan->graph, plan->resources, plan->finalImageContents);
        if (auto *error = std::get_if<FrameError>(&reserved)) {
            if (auto failure = rollback())
                return std::move(*failure);
            return std::move(*error);
        }
        plan->reservation     = std::move(std::get<FramePlanLease>(reserved));
        state->issuedPlan     = plan.get();
        state->issuedIdentity = plan->GetIdentity();
        return std::unique_ptr<BackendCompiledFrame>(std::move(plan));
    }
    FrameRecordResult VulkanDeviceFrameContext::RecordPrimary(EncodingSession &session)
    {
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
        inputs.payload = std::make_shared<FrameGpuPayload<VulkanFrameEncoder>>(
            FrameGpuPayload<VulkanFrameEncoder>{std::move(plan.resources), std::move(plan.encoder)});
        inputs.receipt = {std::move(plan.graph), std::move(plan.livePasses)};
        return FinishPlanRecording(plan.reservation, std::move(inputs));
    }
    FrameDispatchResult VulkanDeviceFrameContext::Dispatch(std::unique_ptr<BackendCompiledFrame> &compiled)
    {
        if (!compiled || compiled.get() != state->issuedPlan || compiled->GetIdentity() != state->issuedIdentity)
            return FrameError{FrameErrorCode::WRONG_CONTEXT};
        auto *plan    = static_cast<VulkanCompiledFrame *>(compiled.get());
        auto  started = BeginEncoding(plan->reservation);
        if (std::holds_alternative<FrameError>(started))
            return started;
        auto batch    = std::make_unique<EncodingSession>();
        batch->ticket = std::get<EncodingTicket>(started);
        batch->plan.reset(static_cast<VulkanCompiledFrame *>(compiled.release()));
        state->issuedPlan = nullptr;
        const auto ticket = batch->ticket;
        if (state->gpuProfiling) {
            batch->profile = std::make_shared<VulkanProfile>(*device);
            if (auto error = batch->profile->Init(*plan)) {
                PublishEncoding(ticket, *error);
                return ticket;
            }
            plan->encoder->profilePool = batch->profile->pool;
        }
        if (!state->pool || plan->encodeTasks.empty()) {
            PublishEncoding(ticket, RecordPrimary(*batch));
            return ticket;
        }
        // Bound total fragments so a worker stealing the entire batch cannot exhaust its ordinal budget.
        const auto budget = std::min<uint64_t>(state->maxRecordings, uint64_t{state->pool->GetThreadCount()} * ThreadPool::GetLocalQueueCapacity());
        if (plan->encodeTasks.size() > budget) {
            PublishEncoding(ticket, FrameError{FrameErrorCode::OUT_OF_MEMORY, "Vulkan encode task/recording budget exceeded"});
            return ticket;
        }
        batch->fragments.resize(plan->encodeTasks.size(), VK_NULL_HANDLE);
        batch->errors.resize(plan->encodeTasks.size());
        for (uint32_t i = 0; i < plan->encodeTasks.size(); ++i) {
            batch->dispatcher.CreateCheckedTask([this, ptr = batch.get(), i](ThreadContext &thread) {
                return state->Encode(*device, *ptr, i, static_cast<VulkanEncodeWorker &>(thread).index);
            });
        }
        auto dispatch = batch->dispatcher.Submit(*state->pool);
        if (!dispatch.Accepted()) {
            PublishEncoding(ticket, FrameError{FrameErrorCode::ENCODE_FAILED, "Vulkan dispatcher rejected the batch"});
            return ticket;
        }
        batch->completion = std::move(dispatch.completion);
        state->session    = std::move(batch);
        return ticket;
    }
    FrameCollectResult VulkanDeviceFrameContext::TryCollect(const EncodingTicket &ticket)
    {
        if (state->session && state->session->ticket == ticket) {
            if (state->session->completion.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return FramePending{};
            auto       session   = std::move(state->session);
            const auto completed = session->completion.get();
            if (auto *error = FindEncodingFailure(session->errors))
                PublishEncoding(ticket, std::move(*error));
            else if (completed != DispatchState::SUCCEEDED)
                PublishEncoding(ticket, FrameError{FrameErrorCode::ENCODE_FAILED});
            else if (session->cancelled.load(std::memory_order_acquire))
                PublishCancelledEncoding(ticket);
            else
                PublishEncoding(ticket, RecordPrimary(*session));
        }
        return BackendFrameContext::TryCollect(ticket);
    }
    FrameOperationResult VulkanDeviceFrameContext::Cancel(const EncodingTicket &ticket)
    {
        if (state->session && state->session->ticket == ticket) {
            state->session->cancelled.store(true, std::memory_order_release);
            return FrameOperationComplete{};
        }
        return BackendFrameContext::Cancel(ticket);
    }
} // namespace sky::aurora
