//
// Created by blues on 2026/3/29.
//

#include <D3D12Device.h>

#include <D3D12BlitHelper.h>
#include <D3D12CommandPool.h>
#include <D3D12Conversion.h>
#include <D3D12DescriptorHeap.h>
#include <D3D12Fence.h>
#include <D3D12Instance.h>
#include <D3D12PipelineState.h>
#include <D3D12Queue.h>
#include <D3D12ResourceGroup.h>
#include <D3D12Semaphore.h>
#include <D3D12ShaderFunction.h>
#include <D3D12SwapChain.h>
#include <common/FrameTransientPool.h>
#include <core/logger/Logger.h>
#include <rdg/D3D12DeviceFrameContext.h>

static const char    *TAG  = "AuroraDX12";
static const wchar_t *TAGW = L"AuroraDX12";

namespace sky::aurora {

    D3D12Device::D3D12Device(D3D12Instance &inst) : instance(inst)
    {
    }

    D3D12Device::~D3D12Device()
    {
        pipelineCache.Clear();
        computePipelineCache.Clear();
        indirectSignatures.Clear();
        transientPool.reset();
        for (auto &q : queues) {
            q.reset();
        }
        allocator.Reset();
        device.Reset();
        adapter.Reset();
    }

    bool D3D12Device::OnInit(const DeviceInit &init)
    {
        transientPool = std::make_unique<FrameTransientPool>(
            *this, FrameTransientPoolLimits{.bytes = init.transientPoolBytes, .aliasingMode = init.transientAliasingMode});
        adapter       = instance.GetAdapter(0);
        if (!adapter) {
            LOG_E(TAG, "no adapter available");
            return false;
        }

        adapter->GetDesc1(&adapterDesc);
        LOGW_I(TAGW, L"initializing device on: %ls", adapterDesc.Description);

        if (!CreateDevice()) {
            return false;
        }
        if (!CreateAllocator()) {
            return false;
        }
        if (!CreateCommandQueues()) {
            return false;
        }

        descriptorAllocator = std::make_unique<D3D12DescriptorAllocator>();
        if (!descriptorAllocator->Init(*this, 4096, 1024)) {
            LOG_E(TAG, "failed to create descriptor allocator");
            return false;
        }

        cachedFunctions = functions;
        for (uint32_t i = 0; i < static_cast<uint32_t>(PixelFormat::MAX); ++i)
            cachedFormatFeatures[i] = GetFormatFeatureFlags(static_cast<PixelFormat>(i));
        hasCachedFormatFeatures = true;

        LOG_I(TAG, "D3D12 device created successfully");
        return true;
    }

    void D3D12Device::UpdateDeviceCaps()
    {
        capability.maxThreads       = std::max(std::thread::hardware_concurrency(), 1U);
        capability.anisotropyEnable = true;

        capability.minUniformBufferOffsetAlignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
        capability.minStorageBufferOffsetAlignment = 4;

        // D3D12 NDC has +Y pointing up.
        capability.clipSpaceYDown              = false;
        capability.supportsTransientHeapAliasing = allocator != nullptr && device != nullptr;

        D3D12_FEATURE_DATA_ARCHITECTURE arch = {};
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &arch, sizeof(arch)))) {
            capability.isUMA = arch.UMA || arch.CacheCoherentUMA;
        } else {
            capability.isUMA = false;
        }

        // Indirect draws/dispatches are core; ExecuteIndirect accepts multiple commands and base instance.
        feature.multiDrawIndirect     = true;
        feature.firstInstanceIndirect = true;

        // Directly-indexed ResourceDescriptorHeap needs Shader Model 6.6.
        D3D12_FEATURE_DATA_SHADER_MODEL shaderModel = {};
        shaderModel.HighestShaderModel              = D3D_SHADER_MODEL_6_6;
        feature.descriptorHeap = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel))) &&
                                 shaderModel.HighestShaderModel >= D3D_SHADER_MODEL_6_6;
    }

    std::string D3D12Device::GetDeviceInfo() const
    {
        char   name[256] = {};
        size_t converted = 0;
        wcstombs_s(&converted, name, sizeof(name), adapterDesc.Description, _TRUNCATE);
        return name;
    }

    DeviceMemoryInfo D3D12Device::QueryMemoryInfo() const
    {
        DeviceMemoryInfo info{};
        info.isUnifiedMemory = capability.isUMA;

        ComPtr<IDXGIAdapter3> adapter3;
        if (adapter && SUCCEEDED(adapter.As(&adapter3)) && adapter3) {
            DXGI_QUERY_VIDEO_MEMORY_INFO memoryInfo = {};
            if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memoryInfo)) && memoryInfo.Budget > 0) {
                info.valid          = true;
                info.budgetBytes    = static_cast<uint64_t>(memoryInfo.Budget);
                info.usageBytes     = std::min(static_cast<uint64_t>(memoryInfo.CurrentUsage), info.budgetBytes);
                info.availableBytes = info.budgetBytes - info.usageBytes;
                info.source         = MemoryBudgetSource::NATIVE_BUDGET;
                return info;
            }
        }

        const auto dedicated = static_cast<uint64_t>(adapterDesc.DedicatedVideoMemory);
        if (dedicated > 0) {
            info.valid          = true;
            info.budgetBytes    = dedicated;
            info.availableBytes = dedicated;
            info.source         = MemoryBudgetSource::ADAPTER_MEMORY;
        }
        return info;
    }

    void D3D12Device::WaitIdle() const
    {
        for (const auto &q : queues) {
            if (q) {
                const_cast<D3D12Queue *>(q.get())->WaitIdle();
            }
        }
    }

    D3D12Queue *D3D12Device::GetQueue(QueueType type)
    {
        return queues[static_cast<size_t>(type)].get();
    }

    bool D3D12Device::CreateDevice()
    {
        HRESULT hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device));
        if (FAILED(hr)) {
            LOG_E(TAG, "failed to create D3D12 device, HRESULT: 0x%08x", hr);
            return false;
        }

        // enable info queue for debug builds
        if (instance.IsDebugEnabled()) {
            ComPtr<ID3D12InfoQueue> infoQueue;
            if (SUCCEEDED(device.As(&infoQueue))) {
                // Only break when a debugger is attached; otherwise a debug-layer
                // error-severity message would terminate the process.
                const BOOL breakOnError = IsDebuggerPresent() ? TRUE : FALSE;
                infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, breakOnError);
                infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, breakOnError);
            }
        }

        return true;
    }

    bool D3D12Device::CreateAllocator()
    {
        D3D12MA::ALLOCATOR_DESC allocatorDesc = {};
        allocatorDesc.pDevice                 = device.Get();
        allocatorDesc.pAdapter                = adapter.Get();
        allocatorDesc.Flags                   = D3D12MA::ALLOCATOR_FLAG_NONE;

        D3D12MA::Allocator *pAllocator = nullptr;
        const HRESULT       hr         = D3D12MA::CreateAllocator(&allocatorDesc, &pAllocator);
        if (FAILED(hr)) {
            LOG_E(TAG, "D3D12MA::CreateAllocator failed: 0x%08x", hr);
            return false;
        }
        allocator.Attach(pAllocator);

        LOG_I(TAG, "D3D12MA allocator created");
        return true;
    }

    bool D3D12Device::CreateCommandQueues()
    {
        const D3D12_COMMAND_LIST_TYPE listTypes[] = {
            D3D12_COMMAND_LIST_TYPE_DIRECT,
            D3D12_COMMAND_LIST_TYPE_COMPUTE,
            D3D12_COMMAND_LIST_TYPE_COPY,
        };

        for (size_t i = 0; i < queues.size(); ++i) {
            D3D12_COMMAND_QUEUE_DESC desc = {};
            desc.Type                     = listTypes[i];
            desc.Priority                 = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
            desc.Flags                    = D3D12_COMMAND_QUEUE_FLAG_NONE;
            desc.NodeMask                 = 0;

            ComPtr<ID3D12CommandQueue> raw;
            HRESULT                    hr = device->CreateCommandQueue(&desc, IID_PPV_ARGS(&raw));
            if (FAILED(hr)) {
                LOG_E(TAG, "failed to create command queue %zu, HRESULT: 0x%08x", i, hr);
                return false;
            }

            auto q = std::make_unique<D3D12Queue>(*this, static_cast<QueueType>(i), std::move(raw));
            if (!q->Init()) {
                return false;
            }
            queues[i] = std::move(q);
        }

        LOG_I(TAG, "command queues created (graphics, compute, transfer)");
        return true;
    }

    D3D12_COMMAND_LIST_TYPE D3D12Device::ToCommandListType(QueueType type)
    {
        switch (type) {
        case QueueType::COMPUTE: return D3D12_COMMAND_LIST_TYPE_COMPUTE;
        case QueueType::TRANSFER: return D3D12_COMMAND_LIST_TYPE_COPY;
        default: return D3D12_COMMAND_LIST_TYPE_DIRECT;
        }
    }

    CommandPool *D3D12Device::CreateCommandPool(QueueType type)
    {
        auto *pool = new D3D12CommandPool(*this, ToCommandListType(type));
        if (!pool->Init()) {
            delete pool;
            return nullptr;
        }
        return pool;
    }

    DeviceFrameContext *D3D12Device::CreateFrameContext(const DeviceFrameContextInitInfo &info)
    {
        return BackendFrameContext::Create<D3D12DeviceFrameContext>(this, info);
    }

    DirectFrameContext *D3D12Device::CreateDirectFrameContext(const DeviceFrameContextInitInfo &info)
    {
        return CreateRingDirectFrameContext(this, info, [this](uint32_t slot) { descriptorAllocator->BeginFrame(slot); });
    }

    Fence *D3D12Device::CreateFence(const Fence::Descriptor &desc)
    {
        auto *f = new D3D12Fence(*this);
        if (!f->Init(desc)) {
            delete f;
            return nullptr;
        }
        return f;
    }

    Semaphore *D3D12Device::CreateSema(const Semaphore::Descriptor &desc)
    {
        auto *s = new D3D12Semaphore(*this);
        if (!s->Init(desc)) {
            delete s;
            return nullptr;
        }
        return s;
    }

    SwapChain *D3D12Device::CreateSwapChain(const SwapChain::Descriptor &desc)
    {
        auto *swc = new D3D12SwapChain(*this);
        if (!swc->Init(desc)) {
            delete swc;
            return nullptr;
        }
        return swc;
    }

    namespace {
        class D3D12TransientHeap final : public TransientMemoryHeap {
        public:
            D3D12TransientHeap(D3D12Device &dev, TransientHeapClass cls, ComPtr<D3D12MA::Allocation> alloc, uint64_t sz, uint64_t align)
                : device(dev), heapClass(cls), allocation(std::move(alloc)), size(sz), alignment(align)
            {
            }
            ~D3D12TransientHeap() override
            {
                allocation.Reset();
            }
            Device *GetDevice() const noexcept override
            {
                return &device;
            }
            TransientHeapClass GetHeapClass() const noexcept override
            {
                return heapClass;
            }
            uint64_t GetSize() const noexcept override
            {
                return size;
            }
            uint64_t GetAlignment() const noexcept override
            {
                return alignment;
            }
            uint32_t GetMemoryTypeBits() const noexcept override
            {
                return 0;
            }
            D3D12MA::Allocation *GetAllocation() const noexcept
            {
                return allocation.Get();
            }

        private:
            D3D12Device                &device;
            TransientHeapClass          heapClass;
            ComPtr<D3D12MA::Allocation> allocation;
            uint64_t                    size      = 0;
            uint64_t                    alignment = 0;
        };
    } // namespace

    TransientMemoryRequirements D3D12Device::GetTransientBufferMemoryRequirements(const Buffer::Descriptor &desc) const
    {
        if (!capability.supportsTransientHeapAliasing || desc.memory != MemoryType::GPU_ONLY || !desc.size)
            return {};
        D3D12_RESOURCE_DESC resDesc{};
        resDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        resDesc.Alignment        = 0;
        resDesc.Width            = desc.size;
        resDesc.Height           = 1;
        resDesc.DepthOrArraySize = 1;
        resDesc.MipLevels        = 1;
        resDesc.Format           = DXGI_FORMAT_UNKNOWN;
        resDesc.SampleDesc       = {1, 0};
        resDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        resDesc.Flags            = FromBufferUsageFlags(desc.usage);
        const auto info          = device->GetResourceAllocationInfo(0, 1, &resDesc);
        if (info.SizeInBytes == UINT64_MAX || !info.SizeInBytes)
            return {};
        return {info.SizeInBytes, std::max<uint64_t>(D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT, info.Alignment), 0, true};
    }

    TransientMemoryRequirements D3D12Device::GetTransientImageMemoryRequirements(const Image::Descriptor &desc) const
    {
        if (!capability.supportsTransientHeapAliasing || desc.memory != MemoryType::GPU_ONLY ||
            desc.usage.TestBit(ImageUsageFlagBit::TRANSIENT))
            return {};
        const DXGI_FORMAT dxgiFormat = FromPixelFormat(desc.format);
        if (dxgiFormat == DXGI_FORMAT_UNKNOWN)
            return {};
        D3D12_RESOURCE_DESC resDesc{};
        resDesc.Dimension        = FromImageType(desc.imageType);
        resDesc.Alignment        = 0;
        resDesc.Width            = desc.extent.width;
        resDesc.Height           = desc.extent.height;
        resDesc.DepthOrArraySize = static_cast<UINT16>(desc.imageType == ImageType::IMAGE_3D ? desc.extent.depth : desc.arrayLayers);
        resDesc.MipLevels        = static_cast<UINT16>(desc.mipLevels);
        resDesc.Format = desc.format == PixelFormat::D32 && desc.usage.TestBit(ImageUsageFlagBit::SAMPLED) ? DXGI_FORMAT_R32_TYPELESS : dxgiFormat;
        resDesc.SampleDesc       = {static_cast<UINT>(desc.samples), 0};
        resDesc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        resDesc.Flags            = FromImageUsageFlags(desc.usage);
        const auto info          = device->GetResourceAllocationInfo(0, 1, &resDesc);
        if (info.SizeInBytes == UINT64_MAX || !info.SizeInBytes)
            return {};
        const uint64_t minAlign = desc.samples != SampleCount::X1 ? D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT
                                                                  : D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        return {info.SizeInBytes, std::max<uint64_t>(minAlign, info.Alignment), 0, true};
    }

    TransientMemoryHeap *
    D3D12Device::CreateTransientHeap(TransientHeapClass heapClass, uint64_t size, uint64_t alignment, uint32_t)
    {
        if (!capability.supportsTransientHeapAliasing || !size)
            return nullptr;
        const uint64_t minAlign = heapClass == TransientHeapClass::TEXTURE_MSAA ? D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT
                                                                                : D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        const uint64_t align    = std::max<uint64_t>(alignment, minAlign);
        const uint64_t alignedSize = ((size + align - 1) / align) * align;

        D3D12_HEAP_FLAGS heapFlags = D3D12_HEAP_FLAG_ALLOW_ALL_BUFFERS_AND_TEXTURES;
        if (allocator->GetD3D12Options().ResourceHeapTier == D3D12_RESOURCE_HEAP_TIER_1) {
            switch (heapClass) {
            case TransientHeapClass::BUFFER: heapFlags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS; break;
            case TransientHeapClass::TEXTURE_NON_RT: heapFlags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES; break;
            case TransientHeapClass::TEXTURE_RT_DS:
            case TransientHeapClass::TEXTURE_MSAA: heapFlags = D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES; break;
            default: return nullptr;
            }
        }

        D3D12MA::ALLOCATION_DESC allocDesc{};
        allocDesc.Flags          = D3D12MA::ALLOCATION_FLAG_COMMITTED;
        allocDesc.HeapType       = D3D12_HEAP_TYPE_DEFAULT;
        allocDesc.ExtraHeapFlags = heapFlags;
        D3D12_RESOURCE_ALLOCATION_INFO allocInfo{alignedSize, align};

        D3D12MA::Allocation *rawAlloc = nullptr;
        const HRESULT        hr       = allocator->AllocateMemory(&allocDesc, &allocInfo, &rawAlloc);
        if (FAILED(hr) || !rawAlloc) {
            LOG_E(TAG, "D3D12MA::AllocateMemory for transient heap failed: 0x%08x", static_cast<unsigned>(hr));
            return nullptr;
        }
        ComPtr<D3D12MA::Allocation> ownedAlloc;
        ownedAlloc.Attach(rawAlloc);
        return new D3D12TransientHeap(*this, heapClass, std::move(ownedAlloc), alignedSize, align);
    }

    Buffer *D3D12Device::CreateAliasingBuffer(TransientMemoryHeap &heap, uint64_t offset, const Buffer::Descriptor &desc)
    {
        if (heap.GetDevice() != this)
            return nullptr;
        auto &dxHeap = static_cast<D3D12TransientHeap &>(heap);
        auto *buf    = new D3D12Buffer(*this);
        if (!buf->InitAliased(heap, dxHeap.GetAllocation(), offset, desc)) {
            delete buf;
            return nullptr;
        }
        return buf;
    }

    Image *D3D12Device::CreateAliasingImage(TransientMemoryHeap &heap, uint64_t offset, const Image::Descriptor &desc)
    {
        if (heap.GetDevice() != this)
            return nullptr;
        auto &dxHeap = static_cast<D3D12TransientHeap &>(heap);
        auto *img    = new D3D12Image(*this);
        if (!img->InitAliased(heap, dxHeap.GetAllocation(), offset, desc)) {
            delete img;
            return nullptr;
        }
        return img;
    }

    bool D3D12Device::SetTransientAliasingMode(TransientAliasingMode mode)
    {
        return transientPool && transientPool->SetAliasingMode(mode);
    }

    TransientAliasingMode D3D12Device::GetTransientAliasingMode() const
    {
        return transientPool ? transientPool->GetAliasingMode() : TransientAliasingMode::OBJECT;
    }

    IDXGIFactory4 *D3D12Device::GetDXGIFactory() const
    {
        return instance.GetDXGIFactory();
    }

    std::variant<FrameError, ComPtr<ID3D12CommandSignature>> D3D12Device::GetIndirectSignature(IndirectCommandKind kind, uint32_t stride)
    {
        const uint64_t key = (static_cast<uint64_t>(kind) << 32) | stride;
        return indirectSignatures.Acquire(key, [&]() -> std::variant<FrameError, ComPtr<ID3D12CommandSignature>> {
            D3D12_INDIRECT_ARGUMENT_DESC argument = {};
            switch (kind) {
            case IndirectCommandKind::DRAW: argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW; break;
            case IndirectCommandKind::DRAW_INDEXED: argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED; break;
            case IndirectCommandKind::DISPATCH: argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH; break;
            default: return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid DX12 indirect command kind"};
            }

            D3D12_COMMAND_SIGNATURE_DESC desc = {};
            desc.ByteStride                   = stride;
            desc.NumArgumentDescs             = 1;
            desc.pArgumentDescs               = &argument;
            desc.NodeMask                     = 0;

            ComPtr<ID3D12CommandSignature> signature;
            const HRESULT                  hr = device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(signature.GetAddressOf()));
            if (FAILED(hr)) {
                LOG_E(TAG, "failed to create indirect command signature, hr=0x%08x", static_cast<unsigned>(hr));
                return FrameError{FrameErrorCode::COMPILE_FAILED, "DX12 indirect command signature creation failed", D3D12Error(hr)};
            }
            return signature;
        });
    }

    D3D12BlitHelper *D3D12Device::GetBlitHelper()
    {
        if (blitHelper == nullptr) {
            auto helper = std::make_unique<D3D12BlitHelper>();
            if (!helper->Init(*this)) {
                return nullptr;
            }
            blitHelper = std::move(helper);
        }
        return blitHelper.get();
    }

    Buffer *D3D12Device::CreateBuffer(const Buffer::Descriptor &desc)
    {
        auto *buf = new D3D12Buffer(*this);
        if (!buf->Init(desc)) {
            delete buf;
            return nullptr;
        }
        return buf;
    }

    Image *D3D12Device::CreateImage(const Image::Descriptor &desc)
    {
        auto *img = new D3D12Image(*this);
        if (!img->Init(desc)) {
            delete img;
            return nullptr;
        }
        return img;
    }

    Sampler *D3D12Device::CreateSampler(const Sampler::Descriptor &desc)
    {
        auto *smp = new D3D12Sampler(*this);
        if (!smp->Init(desc)) {
            delete smp;
            return nullptr;
        }
        return smp;
    }

    DescriptorHeap *D3D12Device::CreateDescriptorHeap(const DescriptorHeap::Descriptor &desc)
    {
        if (!feature.descriptorHeap) {
            return nullptr;
        }
        auto *heap = new D3D12DescriptorHeap();
        if (!heap->Init(*this, desc)) {
            delete heap;
            return nullptr;
        }
        return heap;
    }

    ResourceGroup *D3D12Device::CreateResourceGroup(const ResourceGroup::Descriptor &desc)
    {
        auto *group = new D3D12ResourceGroup(*this);
        if (!group->Init(desc)) {
            delete group;
            return nullptr;
        }
        return group;
    }

    ShaderFunction *D3D12Device::CreateShaderFunction(const ShaderFunction::Descriptor &desc)
    {
        auto *fn = new D3D12ShaderFunction(*this);
        if (!fn->Init(desc)) {
            delete fn;
            return nullptr;
        }
        return fn;
    }

    Shader *D3D12Device::CreateShader(const Shader::Descriptor &desc)
    {
        auto *shader = new D3D12Shader(*this);
        if (!shader->Init(desc)) {
            delete shader;
            return nullptr;
        }
        return shader;
    }

    GraphicsPipeline *D3D12Device::CreatePipelineState(const GraphicsPipeline::Descriptor &desc)
    {
        auto *pipeline = new D3D12GraphicsPipeline(*this);
        if (!pipeline->Init(desc)) {
            delete pipeline;
            return nullptr;
        }
        return pipeline;
    }

    ComputePipeline *D3D12Device::CreatePipelineState(const ComputePipeline::Descriptor &desc)
    {
        auto *pipeline = new D3D12ComputePipeline(*this);
        if (!pipeline->Init(desc)) {
            delete pipeline;
            return nullptr;
        }
        return pipeline;
    }

    std::optional<FrameError> D3D12Device::CheckDepthResolveSupport() const
    {
        const bool unhooked = hasCachedFormatFeatures && functions.options2 == cachedFunctions.options2 &&
                              functions.createAllocator == cachedFunctions.createAllocator &&
                              functions.createList1 == cachedFunctions.createList1 && functions.closeList == cachedFunctions.closeList;
        if (unhooked) {
            std::lock_guard lock(capabilityCacheMutex);
            if (depthResolveProbed)
                return cachedDepthResolveResult;
        }
        auto probe = [&]() -> std::optional<FrameError> {
            D3D12_FEATURE_DATA_D3D12_OPTIONS2 options{};
            auto                              status = functions.options2(device.Get(), &options);
            if (status == E_INVALIDARG)
                return FrameError{FrameErrorCode::UNSUPPORTED, "Depth resolve capability query is unavailable"};
            if (FAILED(status))
                return FrameError{FrameErrorCode::COMPILE_FAILED, {}, D3D12Error(status)};
            if (options.ProgrammableSamplePositionsTier < D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_1)
                return FrameError{FrameErrorCode::UNSUPPORTED, "Native depth resolve is unavailable"};
            ComPtr<ID3D12CommandAllocator> allocator;
            status = functions.createAllocator(device.Get(), D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.GetAddressOf());
            if (FAILED(status))
                return FrameError{FrameErrorCode::COMPILE_FAILED, {}, D3D12Error(status)};
            ComPtr<ID3D12GraphicsCommandList1> command;
            status = functions.createList1(device.Get(), D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), command.GetAddressOf());
            if (status == E_NOINTERFACE)
                return FrameError{FrameErrorCode::UNSUPPORTED, "Command list depth resolve is unavailable"};
            if (FAILED(status))
                return FrameError{FrameErrorCode::COMPILE_FAILED, {}, D3D12Error(status)};
            status = functions.closeList(command.Get());
            if (FAILED(status))
                return FrameError{FrameErrorCode::COMPILE_FAILED, {}, D3D12Error(status)};
            return {};
        };
        auto result = probe();
        if (unhooked && (!result || result->code == FrameErrorCode::UNSUPPORTED)) {
            std::lock_guard lock(capabilityCacheMutex);
            depthResolveProbed       = true;
            cachedDepthResolveResult = result;
        }
        return result;
    }

    std::variant<FrameError, UINT> D3D12Device::CheckMultisampleQuality(DXGI_FORMAT format, UINT sampleCount) const
    {
        const bool     unhooked = hasCachedFormatFeatures && functions.multisampleQuality == cachedFunctions.multisampleQuality;
        const uint64_t key      = (static_cast<uint64_t>(format) << 32) | sampleCount;
        if (unhooked) {
            std::lock_guard lock(capabilityCacheMutex);
            if (const auto found = multisampleQualityCache.find(key); found != multisampleQualityCache.end())
                return found->second;
        }
        D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS quality{format, sampleCount, D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE, 0};
        const auto                                    status = functions.multisampleQuality(device.Get(), &quality);
        if (FAILED(status))
            return FrameError{FrameErrorCode::COMPILE_FAILED, {}, D3D12Error(status)};
        if (unhooked) {
            std::lock_guard lock(capabilityCacheMutex);
            multisampleQualityCache.emplace(key, quality.NumQualityLevels);
        }
        return quality.NumQualityLevels;
    }

    PixelFormatFeatureFlags D3D12Device::GetFormatFeatureFlags(PixelFormat format) const
    {
        const auto index = static_cast<uint32_t>(format);
        if (hasCachedFormatFeatures && index < static_cast<uint32_t>(PixelFormat::MAX)) {
            return cachedFormatFeatures[index];
        }
        const DXGI_FORMAT dxgiFormat = FromPixelFormat(format);
        if (dxgiFormat == DXGI_FORMAT_UNKNOWN) {
            return {};
        }

        D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
        support.Format                            = dxgiFormat;

        HRESULT hr = device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support));
        if (FAILED(hr)) {
            return {};
        }

        const auto              s1 = support.Support1;
        const auto              s2 = support.Support2;
        PixelFormatFeatureFlags result;

        if (s1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET) {
            result |= PixelFormatFeatureFlagBit::COLOR;
        }
        if (s1 & D3D12_FORMAT_SUPPORT1_BLENDABLE) {
            result |= PixelFormatFeatureFlagBit::BLEND;
        }
        if (s1 & D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL) {
            result |= PixelFormatFeatureFlagBit::DEPTH_STENCIL;
        }
        if (s1 & (D3D12_FORMAT_SUPPORT1_SHADER_LOAD | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE)) {
            result |= PixelFormatFeatureFlagBit::SAMPLE;
        }
        if (s1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) {
            result |= PixelFormatFeatureFlagBit::SAMPLE_FILTER;
        }
        if (s1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) {
            result |= PixelFormatFeatureFlagBit::STORAGE;
        }
        if (s2 & D3D12_FORMAT_SUPPORT2_UAV_ATOMIC_ADD) {
            result |= PixelFormatFeatureFlagBit::STORAGE_ATOMIC;
        }

        return result;
    }

    D3D12Context::D3D12Context(D3D12Device &dev, QueueType queue) : device(dev)
    {
        pool = std::make_unique<D3D12CommandPool>(device, D3D12_COMMAND_LIST_TYPE_DIRECT);
        pool->Init();
    }

    void D3D12Context::OnAttach(uint32_t threadIndex)
    {
    }

    void D3D12Context::OnDetach()
    {
        pool = nullptr;
    }

} // namespace sky::aurora
