
#include <common/FrameContext.h>
#include <common/FrameTransientPool.h>
#include <common/FrameTransientPool.h>

#include <algorithm>
#include <array>
#include <aurora/rhi/Semaphore.h>
#include <core/environment/Singleton.h>
#include <cstring>
#include <map>
#include <mutex>

namespace sky::aurora {

    class FrameContextIds : public Singleton<FrameContextIds> {
    public:
        uint64_t Next()
        {
            std::lock_guard lock(mutex);
            return last == UINT64_MAX ? 0 : ++last;
        }

    private:
        std::mutex mutex;
        uint64_t   last = 0;
    };

    class FrameResourceTracking final {};

    struct FrameStateChanges {
        struct Change {
            const RefObject           *resource;
            FrameResourceBoundaryState final;
            ImageContentSnapshot       imageContents;
        };
        std::vector<Change> entries;
    };

    namespace {
        const RefObject *ResourceIdentity(const FrameResource &resource)
        {
            return std::visit([](const auto &value) -> const RefObject * { return value.Get(); }, resource);
        }
        bool IsDeviceLost(const FrameError &error) noexcept
        {
            return error.code == FrameErrorCode::DEVICE_LOST || error.cause.code == GpuErrorCode::DEVICE_LOST;
        }
        FrameError Error(FrameErrorCode code, GpuError cause = {}) noexcept
        {
            return {code, {}, cause};
        }
        class SlotRecording final : public RecordedFrame {
        public:
            const FrameGraphReceipt *GetGraphReceipt() const noexcept override
            {
                return &receipt;
            }
            CompiledFrameIdentity GetIdentity() const noexcept override
            {
                return identity;
            }
            CompiledFrameIdentity                        identity;
            FrameGraphReceipt                            receipt;
            SubmitInfo                                   submission;
            std::vector<CounterPtr<RefObject>>           resources;
            std::shared_ptr<const void>                  payload;
            std::shared_ptr<const FrameGpuProfileReader> profile;
            FrameGraphTelemetry                          telemetry;
            std::shared_ptr<const void>                  synchronizationOwner;
            std::shared_ptr<const uint8_t>               borrower;
            std::shared_ptr<const FrameStateChanges>     states;
            std::function<void()>                        onAccepted;
            std::function<void()>                        onIndeterminate;
        };
        enum class SlotPhase { IDLE, RECORDING, SUBMITTED, QUARANTINED };

        class RingDirectFrameContext final : public DirectFrameContext {
        public:
            RingDirectFrameContext(Queue *queue, std::vector<FencePtr> fences, std::function<void(uint32_t)> onBeginSlot)
                : queue(queue), fences(std::move(fences)), onBeginSlot(std::move(onBeginSlot))
            {
            }
            ~RingDirectFrameContext() override
            {
                if (queue)
                    queue->WaitIdle();
            }
            DirectFrameBeginResult TryBeginFrame() noexcept override
            {
                auto *fence = GetFrameFence();
                if (!fence || recording)
                    return Error(FrameErrorCode::INVALID_STATE);
                const auto queried = fence->Query();
                if (queried.status == FenceStatus::PENDING)
                    return FrameBusy{};
                if (queried.status != FenceStatus::SIGNALED) {
                    terminal = true;
                    return Error(queried.error.code == GpuErrorCode::DEVICE_LOST ? FrameErrorCode::DEVICE_LOST : FrameErrorCode::INVALID_STATE,
                                 queried.error);
                }
                const auto reset = fence->TryReset();
                if (!reset.Succeeded()) {
                    terminal = true;
                    return Error(reset.error.code == GpuErrorCode::DEVICE_LOST ? FrameErrorCode::DEVICE_LOST : FrameErrorCode::INVALID_STATE,
                                 reset.error);
                }
                if (onBeginSlot)
                    onBeginSlot(slot);
                recording = true;
                return FrameOperationComplete{};
            }
            FrameOperationResult EndFrame() noexcept override
            {
                if (terminal || !recording || fences.empty())
                    return Error(FrameErrorCode::INVALID_STATE);
                recording = false;
                slot      = (slot + 1) % static_cast<uint32_t>(fences.size());
                return FrameOperationComplete{};
            }
            Fence *GetFrameFence() const noexcept override
            {
                if (terminal || fences.empty())
                    return nullptr;
                return fences[slot].Get();
            }

        private:
            Queue                        *queue = nullptr;
            std::vector<FencePtr>         fences;
            std::function<void(uint32_t)> onBeginSlot;
            uint32_t                      slot      = 0;
            bool                          recording = false;
            bool                          terminal  = false;
        };
    } // namespace

    DirectFrameContext *CreateRingDirectFrameContext(Device                           *device,
                                                     const DeviceFrameContextInitInfo &info,
                                                     std::function<void(uint32_t)>     onBeginSlot) noexcept
    {
        if (!device || !info.inflightNum)
            return nullptr;
        Queue *queue = device->GetQueue(QueueType::GRAPHICS);
        if (!queue)
            return nullptr;
        std::vector<FencePtr> fences;
        fences.reserve(info.inflightNum);
        for (uint32_t i = 0; i < info.inflightNum; ++i) {
            auto fence = device->CreateFence({true});
            if (!fence)
                return nullptr;
            fences.push_back(std::move(fence));
        }
        return new RingDirectFrameContext(queue, std::move(fences), std::move(onBeginSlot));
    }

    void PopulateCommonFrameGraphTelemetry(const FrozenFrameGraph        &graph,
                                           std::span<const uint32_t>      livePasses,
                                           const FrameResourceBindings   &bindings,
                                           const FrameTransientPoolStats &poolStats,
                                           FrameGraphTelemetry           &out) noexcept
    {
        const auto &passes  = graph.GetData().passes;
        out.totalPasses     = static_cast<uint32_t>(passes.size());
        out.livePasses      = static_cast<uint32_t>(livePasses.size());
        out.culledPasses    = out.totalPasses >= out.livePasses ? out.totalPasses - out.livePasses : 0u;
        for (const auto index : livePasses) {
            if (index >= passes.size())
                continue;
            const auto &pass = passes[index];
            if (const auto *raster = std::get_if<FrameRasterPass>(&pass)) {
                ++out.rasterPasses;
                out.drawCalls += static_cast<uint32_t>(raster->draws.size());
            } else if (std::holds_alternative<FrameComputePass>(pass)) {
                ++out.computePasses;
                ++out.computeDispatches;
            } else if (std::holds_alternative<BufferCopyPass>(pass) || std::holds_alternative<BufferImageCopyPass>(pass)) {
                ++out.copyPasses;
            } else if (std::holds_alternative<ClearImagePass>(pass)) {
                ++out.clearPasses;
            } else if (std::holds_alternative<FrameCustomPass>(pass)) {
                ++out.customPasses;
            }
        }
        out.aliasingMode           = bindings.aliasingMode;
        out.transientLogicalBytes  = bindings.transientLogicalBytes;
        out.transientPhysicalBytes = bindings.transientPhysicalBytes;
        out.transientHeapBlocks    = bindings.transientHeapBlocks;
        out.transientObjectAliases = bindings.transientObjectAliases;
        out.transientHeapAliases   = bindings.transientHeapAliases;
        out.transientEvictions     = poolStats.evictions;
    }

    FrameError *FindEncodingFailure(std::span<std::optional<FrameError>> errors) noexcept
    {
        FrameError *first = nullptr;
        // A later device loss must close the context even when an earlier task failed recoverably.
        for (auto &error : errors) {
            if (!error)
                continue;
            if (IsDeviceLost(*error))
                return &*error;
            if (!first)
                first = &*error;
        }
        return first;
    }

    std::optional<uint64_t> FrameRangeOffset(uint64_t cursor, uint64_t capacity, uint64_t size, uint64_t alignment) noexcept
    {
        if (!size || !alignment || (alignment & (alignment - 1)) || cursor > capacity)
            return {};
        const auto padding = (alignment - (cursor & (alignment - 1))) & (alignment - 1);
        if (padding > capacity - cursor || size > capacity - cursor - padding)
            return {};
        return cursor + padding;
    }

    struct BackendFrameContext::State {
        struct Arena {
            FrameBufferStorage storage;
            uint64_t           cursor = 0;
        };
        struct Slot {
            std::array<Arena, 4>           arenas;
            std::unique_ptr<CommandPool>   pool;
            std::vector<CommandBuffer *>   commands;
            FencePtr                       fence;
            uint64_t                       generation = 0;
            uint32_t                       issued     = 0;
            SlotPhase                      phase      = SlotPhase::IDLE;
            SubmissionToken                token;
            std::weak_ptr<const uint8_t>   borrower;
            std::unique_ptr<RecordedFrame> retained;
            const RecordedFrame           *issuedRecording = nullptr;
            std::optional<EncodingTicket>  ticket;
            FrameCollectResult             encoded        = FramePending{};
            bool                           reported       = false;
            bool                           usedForPlan    = false;
            bool                           needsPoolReset = false;
        };
        std::optional<FrameError> Validate(const DeviceFrameLease &lease) const noexcept
        {
            if (lease.context != identity)
                return Error(FrameErrorCode::WRONG_CONTEXT);
            if (lease.slot >= slots.size() || lease.generation == 0 || slots[lease.slot].generation != lease.generation)
                return Error(FrameErrorCode::STALE_LEASE);
            if (active != lease.slot || slots[lease.slot].phase != SlotPhase::RECORDING)
                return Error(FrameErrorCode::INVALID_STATE);
            return {};
        }
        struct TrackedResource {
            FrameResource                              pin;
            FrameResourceStateSnapshot                 state;
            uint32_t                                   pending           = 0;
            uint32_t                                   imageSubresources = 0;
            bool                                       owned             = false;
            std::weak_ptr<const FrameResourceTracking> owner;
        };
        bool CanChangeTracking() const noexcept
        {
            if (terminal)
                return false;
            if (active == UINT32_MAX)
                return true;
            const auto &slot = slots[active];
            return (!slot.issued || slot.usedForPlan) && !slot.ticket && slot.borrower.expired();
        }
        void RetireOwnedResources()
        {
            if (!CanChangeTracking())
                return;
            std::erase_if(tracked, [&](const auto &entry) {
                const auto &resource = entry.second;
                if (!resource.owned || !resource.owner.expired() || resource.pending)
                    return false;
                trackedImageSubresources -= resource.imageSubresources;
                return true;
            });
        }
        std::map<const RefObject *, TrackedResource> tracked;
        Device                                      *device               = nullptr;
        uint32_t                                     maxTracked           = 0;
        uint32_t                                     maxImageSubresources = 0, trackedImageSubresources = 0;
        FrameAllocationLimits                        limits;
        uint64_t                                     uniformAlignment = 1;
        uint64_t                                     storageAlignment = 1;
        Queue                                       *queue            = nullptr;
        FrameContextIdentity                         identity;
        std::vector<Slot>                            slots;
        uint32_t                                     active          = UINT32_MAX;
        uint32_t                                     cursor          = 0;
        uint64_t                                     serial          = 0;
        uint64_t                                     recording       = 0;
        uint64_t                                     session         = 0;
        uint32_t                                     maxRecordings   = 0;
        bool                                         terminal        = false;
        const BackendCompiledFrame                  *issuedPlan      = nullptr;
        CompiledFrameIdentity                        issuedIdentity;
        std::function<void()>                        encodingWakeup;
    };

    BackendFrameContext::BackendFrameContext() : state(std::make_unique<State>())
    {
    }
    BackendFrameContext::~BackendFrameContext()
    {
        // Quarantined resources never retire merely because an error was reported.
        if (state->queue && std::any_of(state->slots.begin(), state->slots.end(), [](const auto &slot) { return bool(slot.retained); }))
            state->queue->WaitIdle();
    }
    bool BackendFrameContext::Init(Device *device, const DeviceFrameContextInitInfo &info)
    {
        if (!device || !info.inflightNum || !info.parallelNum || !info.deviceEpoch || !info.maxRecordingsPerSlot)
            return false;
        if (info.gpuProfiling && device->GetAPI() != API::VULKAN && device->GetAPI() != API::DX12)
            return false;
        state->device               = device;
        state->maxTracked           = info.trackedResources;
        state->maxImageSubresources = info.trackedImageSubresources;
        state->limits               = info.allocations;
        state->uniformAlignment     = std::max(1u, device->GetCapability().minUniformBufferOffsetAlignment);
        state->storageAlignment     = std::max(1u, device->GetCapability().minStorageBufferOffsetAlignment);
        if ((state->uniformAlignment & (state->uniformAlignment - 1)) || info.allocations.stagingBytes > SIZE_MAX ||
            info.allocations.uniformBytes > SIZE_MAX || info.allocations.storageBytes > SIZE_MAX ||
            (state->storageAlignment & (state->storageAlignment - 1)))
            return false;
        state->maxRecordings = info.maxRecordingsPerSlot;
        state->queue         = device->GetQueue(QueueType::GRAPHICS);
        state->identity      = {device->GetAPI(), info.deviceEpoch, FrameContextIds::Get()->Next()};
        if (!state->queue || !state->identity.contextId)
            return false;
        state->slots.resize(info.inflightNum);
        for (auto &slot : state->slots) {
            slot.fence = device->CreateFence({true});
            if (!slot.fence)
                return false;
        }
        return InitBackend(info);
    }
    FrameContextIdentity BackendFrameContext::GetIdentity() const noexcept
    {
        return state->identity;
    }

    FrameOperationResult BackendFrameContext::TrackResource(FrameResource resource, FrameResourceBoundaryState initial)
    {
        if (!state->CanChangeTracking())
            return Error(FrameErrorCode::INVALID_STATE);
        state->RetireOwnedResources();
        const auto *key = ResourceIdentity(resource);
        if (!key || resource.index() != initial.index() ||
            !std::visit([&](const auto &value) { return value->GetDevice() == state->device; }, resource))
            return Error(FrameErrorCode::INVALID_ARGUMENT);
        uint32_t imageSubresources = 0;
        if (const auto *bufferState = std::get_if<CopyBufferState>(&initial)) {
            if (!IsValidFrameBufferState(*bufferState))
                return Error(FrameErrorCode::INVALID_ARGUMENT);
        } else {
            const auto count = std::get<ImagePtr>(resource)->GetMipLayerCount();
            if (auto error = ValidateImageBoundaryState(std::get<ImageBoundaryState>(initial), count))
                return *error;
            imageSubresources = static_cast<uint32_t>(count);
        }
        if (state->tracked.contains(key))
            return Error(FrameErrorCode::INVALID_STATE);
        if (state->tracked.size() >= state->maxTracked || imageSubresources > state->maxImageSubresources - state->trackedImageSubresources)
            return Error(FrameErrorCode::OUT_OF_MEMORY);
        ImageContentSnapshot contents;
        if (const auto *imageState = std::get_if<ImageBoundaryState>(&initial); imageState && *imageState == ImageLayout::UNDEFINED)
            contents = std::make_shared<const std::vector<ImageContentSpan>>();
        state->tracked.emplace(key,
                               State::TrackedResource{std::move(resource), {{initial, {}, contents}, {initial, {}, contents}}, 0, imageSubresources});
        state->trackedImageSubresources += imageSubresources;
        return FrameOperationComplete{};
    }
    FrameResourceTrackingResult BackendFrameContext::TrackOwnedResource(FrameResource resource, FrameResourceBoundaryState initial)
    {
        const auto *key    = ResourceIdentity(resource);
        auto        result = TrackResource(std::move(resource), initial);
        if (const auto *error = std::get_if<FrameError>(&result))
            return *error;
        auto       owner = std::make_shared<const FrameResourceTracking>();
        const auto found = state->tracked.find(key);
        if (found == state->tracked.end())
            return Error(FrameErrorCode::INVALID_STATE);
        auto &tracked = found->second;
        tracked.owned = true;
        tracked.owner = owner;
        return owner;
    }
    FrameResourceStateResult BackendFrameContext::GetResourceState(const FrameResource &resource) const
    {
        if (state->terminal)
            return Error(FrameErrorCode::INVALID_STATE);
        const auto found = state->tracked.find(ResourceIdentity(resource));
        if (found == state->tracked.end())
            return Error(FrameErrorCode::INVALID_ARGUMENT);
        return found->second.state;
    }
    FrameOperationResult BackendFrameContext::UntrackResource(const FrameResource &resource)
    {
        if (!state->CanChangeTracking())
            return Error(FrameErrorCode::INVALID_STATE);
        const auto found = state->tracked.find(ResourceIdentity(resource));
        if (found == state->tracked.end())
            return Error(FrameErrorCode::INVALID_ARGUMENT);
        const auto &snapshot = found->second.state;
        if (found->second.owned || found->second.pending || snapshot.accepted.submission != snapshot.completed.submission)
            return Error(FrameErrorCode::INVALID_STATE);
        state->trackedImageSubresources -= found->second.imageSubresources;
        state->tracked.erase(found);
        return FrameOperationComplete{};
    }

    BeginSlotResult BackendFrameContext::TryBeginSlot() noexcept
    {
        if (state->terminal)
            return Error(FrameErrorCode::INVALID_STATE);
        state->RetireOwnedResources();
        if (state->active != UINT32_MAX)
            return FrameBusy{};
        for (uint32_t offset = 0; offset < state->slots.size(); ++offset) {
            const auto index = (state->cursor + offset) % state->slots.size();
            auto      &slot  = state->slots[index];
            if (slot.phase != SlotPhase::IDLE || slot.generation == UINT64_MAX)
                continue;
            if (slot.pool) {
                const auto reset = slot.pool->TryReset();
                if (!reset.Succeeded()) {
                    state->terminal = true;
                    return Error(reset.error.code == GpuErrorCode::DEVICE_LOST ? FrameErrorCode::DEVICE_LOST : FrameErrorCode::INVALID_STATE,
                                 reset.error);
                }
            }
            auto resources = ResetLeaseResources(static_cast<uint32_t>(index));
            if (auto *error = std::get_if<FrameError>(&resources)) {
                ObserveFailure(*error);
                return std::move(*error);
            }
            for (auto &arena : slot.arenas)
                arena.cursor = 0;
            ++slot.generation;
            slot.issuedRecording = nullptr;
            ClearIssuedPlan();
            slot.phase           = SlotPhase::RECORDING;
            slot.issued          = 0;
            slot.reported        = false;
            slot.usedForPlan     = false;
            slot.needsPoolReset  = false;
            state->active        = static_cast<uint32_t>(index);
            state->cursor        = (state->active + 1) % static_cast<uint32_t>(state->slots.size());
            return DeviceFrameLease{state->identity, state->active, slot.generation};
        }
        if (std::all_of(state->slots.begin(), state->slots.end(), [](const auto &slot) { return slot.generation == UINT64_MAX; }))
            return Error(FrameErrorCode::INVALID_STATE);
        return FrameBusy{};
    }

    std::variant<FrameError, uint64_t>
    BackendFrameContext::AvailableFrameBufferBytes(const DeviceFrameLease &lease, FrameBufferKind kind, uint64_t alignment) const
    {
        const auto valid = ValidateCompileLease(lease);
        if (const auto *error = std::get_if<FrameError>(&valid))
            return *error;
        if (kind >= FrameBufferKind::END || !alignment || (alignment & (alignment - 1)))
            return Error(FrameErrorCode::INVALID_ARGUMENT);
        const bool uniform  = kind == FrameBufferKind::UNIFORM;
        const auto capacity = uniform                            ? state->limits.uniformBytes
                              : kind == FrameBufferKind::STORAGE ? state->limits.storageBytes
                                                                 : state->limits.stagingBytes;
        if (uniform)
            alignment = std::max(alignment, state->uniformAlignment);
        if (kind == FrameBufferKind::STORAGE) {
            alignment = std::max(alignment, state->storageAlignment);
        }
        const auto arenaIdx  = static_cast<uint32_t>(kind);
        const auto offset    = FrameRangeOffset(state->slots[lease.slot].arenas[arenaIdx].cursor, capacity, 1, alignment);
        const auto remaining = offset ? capacity - *offset : 0;
        return uniform ? remaining - remaining % state->uniformAlignment : remaining;
    }
    FrameBufferAllocation BackendFrameContext::AllocateBuffer(const DeviceFrameLease &lease, uint32_t kind, uint64_t size, uint64_t alignment)
    {
        auto valid = ValidateCompileLease(lease);
        if (auto *error = std::get_if<FrameError>(&valid))
            return std::move(*error);
        if (!size || !alignment || (alignment & (alignment - 1)))
            return Error(FrameErrorCode::INVALID_ARGUMENT);
        // Arena slots: 0=STAGING, 1=UNIFORM, 2=STORAGE, 3=internal scratch.
        const uint64_t capacities[] = {state->limits.stagingBytes, state->limits.uniformBytes, state->limits.storageBytes,
                                       state->limits.scratchBytes};
        auto          &arena        = state->slots[lease.slot].arenas[kind];
        if (kind == static_cast<uint32_t>(FrameBufferKind::STORAGE)) {
            alignment = std::max(alignment, state->storageAlignment);
        }
        if (kind == static_cast<uint32_t>(FrameBufferKind::UNIFORM)) {
            alignment         = std::max(alignment, state->uniformAlignment);
            const auto padded = FrameRangeOffset(size, UINT64_MAX, 1, state->uniformAlignment);
            if (!padded)
                return Error(FrameErrorCode::OUT_OF_MEMORY);
            size = *padded;
        }
        const auto offset = FrameRangeOffset(arena.cursor, capacities[kind], size, alignment);
        if (!offset)
            return Error(FrameErrorCode::OUT_OF_MEMORY);
        if (!arena.storage.buffer) {
            Buffer::Descriptor desc;
            desc.size    = capacities[kind];
            desc.memory  = kind == 3 ? MemoryType::GPU_ONLY : MemoryType::CPU_TO_GPU;
            desc.usage   = kind == static_cast<uint32_t>(FrameBufferKind::UNIFORM)   ? BufferUsageFlagBit::UNIFORM
                           : kind == static_cast<uint32_t>(FrameBufferKind::STORAGE) ? BufferUsageFlagBit::STORAGE
                                                                                     : BufferUsageFlagBit::TRANSFER_SRC | BufferUsageFlagBit::TRANSFER_DST;
            auto created = CreateFrameBuffer(desc);
            if (auto *error = std::get_if<FrameError>(&created)) {
                ObserveFailure(*error);
                return std::move(*error);
            }
            arena.storage = std::move(std::get<FrameBufferStorage>(created));
        }
        arena.cursor = *offset + size;
        return FrameBufferSlice{lease, arena.storage.buffer, *offset, size};
    }
    FrameBufferAllocation
    BackendFrameContext::WriteFrameBuffer(const DeviceFrameLease &lease, FrameBufferKind kind, std::span<const std::byte> bytes, uint64_t alignment)
    {
        if (kind >= FrameBufferKind::END || bytes.empty())
            return Error(FrameErrorCode::INVALID_ARGUMENT);
        const auto arenaIdx = static_cast<uint32_t>(kind);
        auto       result   = AllocateBuffer(lease, arenaIdx, bytes.size(), alignment);
        if (auto *slice = std::get_if<FrameBufferSlice>(&result)) {
            auto *destination = state->slots[lease.slot].arenas[arenaIdx].storage.mapped + slice->offset;
            std::memcpy(destination, bytes.data(), bytes.size());
            std::memset(destination + bytes.size(), 0, static_cast<size_t>(slice->size - bytes.size()));
        }
        return result;
    }
    FrameBufferAllocation BackendFrameContext::AllocateScratch(const DeviceFrameLease &lease, uint64_t size, uint64_t alignment)
    {
        return AllocateBuffer(lease, 3, size, alignment);
    }
    uint64_t BackendFrameContext::GetScratchCursor(const DeviceFrameLease &lease) const noexcept
    {
        return state->slots[lease.slot].arenas[3].cursor;
    }
    void BackendFrameContext::RestoreScratchCursor(const DeviceFrameLease &lease, uint64_t cursor) noexcept
    {
        state->slots[lease.slot].arenas[3].cursor = cursor;
    }

    CommandAllocationResult BackendFrameContext::AllocateCommand(const DeviceFrameLease &lease, uint32_t ordinal) noexcept
    {
        if (auto error = state->Validate(lease))
            return std::move(*error);
        const auto &slot = state->slots[lease.slot];
        if (!state->tracked.empty() || slot.usedForPlan || !slot.borrower.expired() || slot.ticket)
            return Error(FrameErrorCode::INVALID_STATE);
        return Allocate(lease, ordinal);
    }
    CommandAllocationResult BackendFrameContext::Allocate(const DeviceFrameLease &lease, uint32_t ordinal) noexcept
    {
        auto &slot = state->slots[lease.slot];
        if (ordinal != slot.issued || ordinal >= state->maxRecordings || ordinal > slot.commands.size())
            return Error(FrameErrorCode::INVALID_STATE);

        if (!slot.pool) {
            slot.pool.reset(state->device->CreateCommandPool(QueueType::GRAPHICS));
            if (!slot.pool)
                return Error(FrameErrorCode::OUT_OF_MEMORY);
        }
        if (ordinal == slot.commands.size()) {
            slot.commands.reserve(slot.commands.size() + 1);
            auto *command = slot.pool->Allocate();
            if (!command)
                return Error(FrameErrorCode::OUT_OF_MEMORY);
            slot.commands.push_back(command);
        }
        ++slot.issued;
        return slot.commands[ordinal];
    }

    FrameRecordResult BackendFrameContext::FinishRecording(const DeviceFrameLease &lease, FrameRecordingInputs inputs) noexcept
    {
        return Record(lease, std::move(inputs), nullptr);
    }
    FrameRecordResult BackendFrameContext::Record(const DeviceFrameLease &lease, FrameRecordingInputs inputs, const FramePlanLease *plan) noexcept
    {
        if (auto error = state->Validate(lease))
            return std::move(*error);
        auto &slot = state->slots[lease.slot];
        if ((!slot.issued && inputs.commands.empty()) ||
            (inputs.commands.empty() && slot.issued > slot.commands.size()) ||
            (!inputs.commands.empty() &&
             (!plan || slot.issued || inputs.commands.size() > state->maxRecordings ||
              std::any_of(inputs.commands.begin(), inputs.commands.end(), [](const auto *command) { return !command; }))) ||
            (!plan && (slot.usedForPlan || !slot.borrower.expired() || slot.ticket || state->recording == UINT64_MAX)))
            return Error(FrameErrorCode::INVALID_STATE);

        auto frame      = std::make_unique<SlotRecording>();
        frame->identity = plan ? plan->identity : CompiledFrameIdentity{lease, 0, state->recording + 1};
        frame->borrower = plan ? plan->borrower : std::make_shared<const uint8_t>(0);
        frame->states   = plan ? plan->states : nullptr;
        if (inputs.commands.empty())
            frame->submission.commandBuffers.assign(slot.commands.begin(), slot.commands.begin() + slot.issued);
        else {
            frame->submission.commandBuffers = std::move(inputs.commands);
            slot.issued                      = static_cast<uint32_t>(frame->submission.commandBuffers.size());
        }
        frame->submission.waitSemaphores   = std::move(inputs.waits);
        frame->submission.signalSemaphores = std::move(inputs.signals);
        frame->resources                   = std::move(inputs.resources);
        frame->payload                     = std::move(inputs.payload);
        frame->profile                     = std::move(inputs.profile);
        frame->telemetry                   = inputs.telemetry;
        frame->receipt                     = std::move(inputs.receipt);
        frame->onAccepted                  = std::move(inputs.onAccepted);
        frame->onIndeterminate             = std::move(inputs.onIndeterminate);
        for (const auto &wait : frame->submission.waitSemaphores)
            if (wait.semaphore)
                frame->resources.emplace_back(wait.semaphore);
        for (const auto &signal : frame->submission.signalSemaphores)
            if (signal.semaphore)
                frame->resources.emplace_back(signal.semaphore);
        slot.borrower        = frame->borrower;
        slot.issuedRecording = frame.get();
        if (!plan)
            ++state->recording;
        return std::unique_ptr<RecordedFrame>(std::move(frame));
    }

    FrameSubmitResult BackendFrameContext::Submit(std::unique_ptr<RecordedFrame> &recorded) noexcept
    {
        return Submit(recorded, {});
    }
    FrameSubmitResult BackendFrameContext::Submit(std::unique_ptr<RecordedFrame> &recorded, const FrameSubmissionSync &sync) noexcept
    {
        if (!recorded)
            return SubmissionRejected{Error(FrameErrorCode::INVALID_ARGUMENT)};
        if (state->terminal)
            return SubmissionRejected{Error(FrameErrorCode::INVALID_STATE)};
        const auto identity = recorded->GetIdentity();
        if (auto error = state->Validate(identity.lease))
            return SubmissionRejected{std::move(*error)};
        auto &slot = state->slots[identity.lease.slot];
        if (recorded.get() != slot.issuedRecording || slot.borrower.expired() || state->serial == UINT64_MAX)
            return SubmissionRejected{Error(FrameErrorCode::INVALID_STATE)};
        auto *frame = static_cast<SlotRecording *>(recorded.get());
        if (slot.borrower.lock() != frame->borrower)
            return SubmissionRejected{Error(FrameErrorCode::INVALID_STATE)};
        if ((!sync.waits.empty() || !sync.signals.empty()) && !sync.owner)
            return SubmissionRejected{Error(FrameErrorCode::INVALID_ARGUMENT)};
        if (!sync.owner && frame->receipt.graph &&
            std::any_of(frame->receipt.graph->GetData().images.begin(), frame->receipt.graph->GetData().images.end(),
                        [](const auto &image) { return image.image.IsBorrowed(); }))
            return SubmissionRejected{Error(FrameErrorCode::INVALID_ARGUMENT)};
        for (const auto *semaphores : {&sync.waits, &sync.signals})
            for (const auto &entry : *semaphores)
                if (!entry.semaphore || entry.semaphore->GetDevice() != state->device || !entry.stageMask)
                    return SubmissionRejected{Error(FrameErrorCode::INVALID_ARGUMENT)};
        SubmitInfo submission = frame->submission;
        submission.waitSemaphores.insert(submission.waitSemaphores.end(), sync.waits.begin(), sync.waits.end());
        submission.signalSemaphores.insert(submission.signalSemaphores.end(), sync.signals.begin(), sync.signals.end());
        const auto reset = slot.fence->TryReset();
        if (!reset.Succeeded()) {
            state->terminal = reset.error.code == GpuErrorCode::DEVICE_LOST;
            return SubmissionRejected{Error(state->terminal ? FrameErrorCode::DEVICE_LOST : FrameErrorCode::SUBMIT_REJECTED, reset.error)};
        }
        submission.fence  = slot.fence.Get();
        const auto result = state->queue->TrySubmit(submission);
        if (result.status == QueueSubmitStatus::REJECTED) {
            state->terminal = result.error.code == GpuErrorCode::DEVICE_LOST;
            return SubmissionRejected{Error(state->terminal ? FrameErrorCode::DEVICE_LOST : FrameErrorCode::SUBMIT_REJECTED, result.error)};
        }
        frame->synchronizationOwner = sync.owner;
        slot.token                  = {identity.lease, ++state->serial};
        slot.retained               = std::move(recorded);
        frame->receipt              = {};
        state->active               = UINT32_MAX;
        if (result.status == QueueSubmitStatus::INDETERMINATE) {
            if (frame->onIndeterminate) {
                frame->onIndeterminate();
                frame->onIndeterminate = {};
            }
            frame->onAccepted = {};
            slot.phase        = SlotPhase::QUARANTINED;
            state->terminal   = true;
            return SubmissionIndeterminate{slot.token, Error(FrameErrorCode::SUBMIT_UNCERTAIN, result.error)};
        }
        if (frame->states)
            for (const auto &change : frame->states->entries) {
                const auto found = state->tracked.find(change.resource);
                if (found != state->tracked.end()) {
                    found->second.state.accepted = {change.final, slot.token, change.imageContents};
                    ++found->second.pending;
                }
            }
        if (frame->onAccepted) {
            frame->onAccepted();
            frame->onAccepted = {};
        }
        frame->onIndeterminate = {};
        slot.phase             = SlotPhase::SUBMITTED;
        return SubmissionAccepted{slot.token};
    }

    FrameOperationResult BackendFrameContext::DiscardUnsubmitted(const DeviceFrameLease &lease) noexcept
    {
        if (auto error = state->Validate(lease))
            return std::move(*error);
        auto &slot = state->slots[lease.slot];
        if (!slot.borrower.expired() || slot.ticket)
            return Error(FrameErrorCode::INVALID_STATE);
        slot.issuedRecording = nullptr;
        ClearIssuedPlan();
        slot.phase    = SlotPhase::IDLE;
        state->active = UINT32_MAX;
        state->RetireOwnedResources();
        return FrameOperationComplete{};
    }

    size_t BackendFrameContext::PollCompleted(std::span<FrameCompletion> destination) noexcept
    {
        size_t written = 0;
        for (auto &slot : state->slots) {
            if (written == destination.size())
                break;
            if (!slot.retained || slot.reported)
                continue;
            const auto query = slot.fence->Query();
            if (query.status == FenceStatus::PENDING)
                continue;
            auto &completion      = destination[written++];
            completion.token      = slot.token;
            completion.error      = {};
            completion.gpuProfile = {};
            completion.telemetry  = {};
            slot.reported         = true;
            if (query.status == FenceStatus::SIGNALED) {
                completion.status    = FrameCompletionStatus::COMPLETE;
                const auto &frame    = static_cast<const SlotRecording &>(*slot.retained);
                completion.telemetry = frame.telemetry;
                if (frame.profile)
                    completion.gpuProfile = frame.profile->Read();
                if (!state->terminal && frame.states)
                    for (const auto &change : frame.states->entries) {
                        const auto found = state->tracked.find(change.resource);
                        if (found == state->tracked.end())
                            continue;
                        auto &tracked   = found->second;
                        auto &completed = tracked.state.completed;
                        --tracked.pending;
                        if (slot.token.serial > completed.submission.serial)
                            completed = {change.final, slot.token, change.imageContents};
                    }
                slot.retained.reset();
                slot.phase = SlotPhase::IDLE;
            } else {
                completion.status =
                    query.error.code == GpuErrorCode::DEVICE_LOST ? FrameCompletionStatus::DEVICE_LOST : FrameCompletionStatus::FAILED;
                completion.error =
                    Error(query.error.code == GpuErrorCode::DEVICE_LOST ? FrameErrorCode::DEVICE_LOST : FrameErrorCode::INVALID_STATE, query.error);
                slot.phase      = SlotPhase::QUARANTINED;
                state->terminal = true;
            }
        }
        state->RetireOwnedResources();
        return written;
    }

    FrameCompileResult BackendFrameContext::Compile(const DeviceFrameLease &lease, std::shared_ptr<const FrozenFrameGraph> graph)
    {
        auto valid = ValidateCompileLease(lease);
        if (auto *error = std::get_if<FrameError>(&valid))
            return std::move(*error);
        if (!graph)
            return Error(FrameErrorCode::INVALID_ARGUMENT);
        auto &slot = state->slots[lease.slot];
        if (slot.usedForPlan) {
            // Re-compiling on the same lease after cancel/failure/drop resets uncommitted compile/recording state.
            if ((slot.issued || slot.needsPoolReset) && slot.pool) {
                const auto reset = slot.pool->TryReset();
                if (!reset.Succeeded()) {
                    state->terminal = true;
                    return Error(reset.error.code == GpuErrorCode::DEVICE_LOST ? FrameErrorCode::DEVICE_LOST : FrameErrorCode::INVALID_STATE,
                                 reset.error);
                }
            }
            slot.issued           = 0;
            slot.needsPoolReset   = false;
            slot.arenas[3].cursor = 0;
            if (auto reset = ResetLeaseResources(lease.slot); auto *error = std::get_if<FrameError>(&reset)) {
                ObserveFailure(*error);
                return std::move(*error);
            }
            slot.usedForPlan = false;
        }
        BeginCompileTransaction(lease);
        auto result = CompileGraph(lease, std::move(graph));
        if (auto *error = std::get_if<FrameError>(&result)) {
            ObserveFailure(*error);
            if (auto failure = RollbackCompileTransaction(lease); failure && !IsDeviceLost(*error))
                return std::move(*failure);
            return std::move(*error);
        }
        if (std::holds_alternative<FrameNoWork>(result)) {
            if (auto failure = RollbackCompileTransaction(lease))
                return std::move(*failure);
            return FrameNoWork{};
        }
        auto compiled = std::move(std::get<BackendCompilePlan>(result));
        auto reserved = ReservePlan(lease, *compiled.graph, *compiled.resources, compiled.imageContents);
        if (auto *error = std::get_if<FrameError>(&reserved)) {
            if (auto failure = RollbackCompileTransaction(lease))
                return std::move(*failure);
            return std::move(*error);
        }
        *compiled.reservation = std::move(std::get<FramePlanLease>(reserved));
        state->issuedPlan     = compiled.plan.get();
        state->issuedIdentity = compiled.plan->GetIdentity();
        return std::move(compiled.plan);
    }
    bool BackendFrameContext::MatchesIssuedPlan(const std::unique_ptr<BackendCompiledFrame> &compiled) const noexcept
    {
        return compiled && compiled.get() == state->issuedPlan && compiled->GetIdentity() == state->issuedIdentity;
    }
    void BackendFrameContext::ClearIssuedPlan() noexcept
    {
        state->issuedPlan = nullptr;
    }
    FrameDispatchResult BackendFrameContext::Dispatch(std::unique_ptr<BackendCompiledFrame> &)
    {
        return Error(FrameErrorCode::UNSUPPORTED);
    }
    FrameOperationResult BackendFrameContext::ValidateCompileLease(const DeviceFrameLease &lease) const noexcept
    {
        if (auto error = state->Validate(lease))
            return std::move(*error);
        const auto &slot = state->slots[lease.slot];
        if (state->terminal || (slot.issued && !slot.usedForPlan) || slot.ticket || !slot.borrower.expired())
            return Error(FrameErrorCode::INVALID_STATE);
        return FrameOperationComplete{};
    }
    std::variant<FrameError, FramePlanLease> BackendFrameContext::ReservePlan(const DeviceFrameLease               &lease,
                                                                              const FrozenFrameGraph               &graph,
                                                                              const FrameResourceBindings          &bindings,
                                                                              std::span<const ImageContentSnapshot> imageContents) noexcept
    {
        auto valid = ValidateCompileLease(lease);
        if (auto *error = std::get_if<FrameError>(&valid))
            return std::move(*error);
        for (const auto &image : bindings.images)
            if (image && !image.ValidFor(lease))
                return Error(FrameErrorCode::STALE_LEASE);
        if (!graph.GetId() || state->recording == UINT64_MAX)
            return Error(FrameErrorCode::INVALID_STATE);
        auto &slot = state->slots[lease.slot];

        if (imageContents.size() != graph.GetData().images.size())
            return FrameError{FrameErrorCode::INVALID_STATE, "Image content analysis does not match the graph"};
        std::shared_ptr<FrameStateChanges> changes;
        if (!state->tracked.empty()) {
            changes            = std::make_shared<FrameStateChanges>();
            const auto &data   = graph.GetData();
            auto        append = [&](const RefObject *key, FrameResourceBoundaryState initial, FrameResourceBoundaryState final,
                              ImageContentSnapshot contents = {}) {
                const auto found = state->tracked.find(key);
                if (found == state->tracked.end())
                    return true;
                if (found->second.state.accepted.state != initial)
                    return false;
                changes->entries.push_back({key, final, std::move(contents)});
                return true;
            };
            for (size_t i = 0; i < bindings.buffers.size(); ++i)
                if (bindings.buffers[i] && !data.buffers[i].transient &&
                    !append(bindings.buffers[i].Get(), data.buffers[i].initial, data.buffers[i].final))
                    return FrameError{FrameErrorCode::INVALID_STATE, "Buffer initial state differs from the accepted queue state"};
            for (size_t i = 0; i < bindings.images.size(); ++i) {
                if (!bindings.images[i] || data.images[i].transient)
                    continue;
                const auto found = state->tracked.find(bindings.images[i].Get());
                if (found != state->tracked.end() && found->second.state.accepted.imageContents) {
                    const auto requested = ResolveInitializedImageContents(data.images[i]);
                    if (const auto *error = std::get_if<FrameError>(&requested))
                        return *error;
                    const auto &accepted = *found->second.state.accepted.imageContents;
                    for (const auto range : std::get<ResolvedImageContents>(requested).ranges) {
                        const auto containing = std::lower_bound(accepted.begin(), accepted.end(), range.begin,
                                                                 [](const auto span, uint64_t start) { return span.end <= start; });
                        if (containing == accepted.end() || containing->begin > range.begin || containing->end < range.end)
                            return FrameError{FrameErrorCode::INVALID_STATE, "Image contents exceed the accepted queue contents"};
                    }
                }
                if (!imageContents[i] || !append(bindings.images[i].Get(), data.images[i].initial, data.images[i].final, imageContents[i]))
                    return FrameError{FrameErrorCode::INVALID_STATE, "Image initial state differs from the accepted queue state"};
            }
        }
        FramePlanLease plan{{lease, graph.GetId(), state->recording + 1}, std::make_shared<const uint8_t>(0), std::move(changes)};
        slot.issuedRecording = nullptr;
        slot.borrower        = plan.borrower;
        slot.usedForPlan     = true;
        ++state->recording;
        return plan;
    }
    FrameOperationResult BackendFrameContext::ValidatePlan(const FramePlanLease &plan) const noexcept
    {
        if (auto error = state->Validate(plan.identity.lease))
            return std::move(*error);
        if (state->terminal || !plan.borrower || state->slots[plan.identity.lease.slot].borrower.lock() != plan.borrower)
            return Error(FrameErrorCode::INVALID_STATE);
        return FrameOperationComplete{};
    }
    FrameDispatchResult BackendFrameContext::BeginEncoding(const FramePlanLease &plan) noexcept
    {
        auto valid = ValidatePlan(plan);
        if (auto *error = std::get_if<FrameError>(&valid))
            return std::move(*error);
        auto &slot = state->slots[plan.identity.lease.slot];
        if (slot.ticket || slot.issued || state->session == UINT64_MAX)
            return Error(FrameErrorCode::INVALID_STATE);
        EncodingTicket ticket{plan.identity, ++state->session};
        slot.ticket  = ticket;
        slot.encoded = FramePending{};
        return ticket;
    }
    CommandAllocationResult BackendFrameContext::AllocatePlanCommand(const FramePlanLease &plan, uint32_t ordinal) noexcept
    {
        auto valid = ValidatePlan(plan);
        if (auto *error = std::get_if<FrameError>(&valid))
            return std::move(*error);
        return Allocate(plan.identity.lease, ordinal);
    }
    FrameRecordResult BackendFrameContext::FinishPlanRecording(const FramePlanLease &plan, FrameRecordingInputs inputs) noexcept
    {
        auto valid = ValidatePlan(plan);
        if (auto *error = std::get_if<FrameError>(&valid))
            return std::move(*error);
        return Record(plan.identity.lease, std::move(inputs), &plan);
    }
    void BackendFrameContext::ObserveFailure(const FrameError &error) noexcept
    {
        if (IsDeviceLost(error))
            state->terminal = true;
    }
    void BackendFrameContext::SetEncodingWakeup(std::function<void()> wakeup)
    {
        state->encodingWakeup = std::move(wakeup);
    }
    std::function<void()> BackendFrameContext::GetEncodingWakeup() const
    {
        return state->encodingWakeup;
    }
    void BackendFrameContext::PublishEncoding(const EncodingTicket &ticket, FrameRecordResult result) noexcept
    {
        auto &slot = state->slots[ticket.frame.lease.slot];
        if (auto *error = std::get_if<FrameError>(&result)) {
            ObserveFailure(*error);
            slot.encoded = EncodingFailed{std::move(*error)};
        } else
            slot.encoded = std::move(std::get<std::unique_ptr<RecordedFrame>>(result));
    }
    void BackendFrameContext::PublishCancelledEncoding(const EncodingTicket &ticket) noexcept
    {
        state->slots[ticket.frame.lease.slot].encoded = EncodingCancelled{};
    }
    FrameCollectResult BackendFrameContext::TryCollect(const EncodingTicket &ticket)
    {
        if (auto error = state->Validate(ticket.frame.lease))
            return std::move(*error);
        auto &slot = state->slots[ticket.frame.lease.slot];
        if (!slot.ticket || *slot.ticket != ticket)
            return Error(FrameErrorCode::INVALID_STATE);
        if (std::holds_alternative<FramePending>(slot.encoded))
            return FramePending{};
        auto result  = std::move(slot.encoded);
        slot.encoded = FramePending{};
        slot.ticket.reset();
        if (!std::holds_alternative<std::unique_ptr<RecordedFrame>>(result) && slot.issued) {
            slot.needsPoolReset = true;
            slot.issued         = 0;
        }
        return result;
    }
    FrameOperationResult BackendFrameContext::ValidateCancelTicket(const EncodingTicket &ticket) const noexcept
    {
        if (state->terminal)
            return Error(FrameErrorCode::INVALID_STATE);
        if (auto error = state->Validate(ticket.frame.lease))
            return std::move(*error);
        const auto &slot = state->slots[ticket.frame.lease.slot];
        if (!slot.ticket || *slot.ticket != ticket)
            return Error(FrameErrorCode::INVALID_STATE);
        return FrameOperationComplete{};
    }
    FrameOperationResult BackendFrameContext::Cancel(const EncodingTicket &ticket)
    {
        auto valid = ValidateCancelTicket(ticket);
        if (auto *error = std::get_if<FrameError>(&valid))
            return std::move(*error);
        auto &slot = state->slots[ticket.frame.lease.slot];
        if (std::holds_alternative<FramePending>(slot.encoded))
            return Error(FrameErrorCode::INVALID_STATE);
        if (!std::holds_alternative<EncodingFailed>(slot.encoded)) {
            slot.issuedRecording = nullptr;
            slot.encoded         = EncodingCancelled{};
        }
        return FrameOperationComplete{};
    }

} // namespace sky::aurora
