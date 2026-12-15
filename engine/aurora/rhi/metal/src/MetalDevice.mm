//
// Created on 2026/04/02.
//

#include <MetalDevice.h>

#include "MetalUtils.h"
#include <MetalBuffer.h>
#include <MetalCommandPool.h>
#include <MetalImage.h>
#include <MetalInstance.h>
#include <MetalPipelineState.h>
#include <MetalResourceGroup.h>
#include <MetalSampler.h>
#include <MetalShader.h>
#include <MetalSwapChain.h>
#include <MetalSync.h>
#include <core/logger/Logger.h>

#include "MetalBlitHelper.h"
#include <algorithm>
#include <common/FrameTransientPool.h>
#include <rdg/MetalDeviceFrameContext.h>

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#if TARGET_OS_IPHONE
    #include <os/proc.h>
#endif

// Autorelease pool push/pop (the same entry points @autoreleasepool lowers to);
// not declared by the SDK headers but exported by libobjc.
extern "C" {
void *objc_autoreleasePoolPush(void);
void  objc_autoreleasePoolPop(void *context);
}

static const char *TAG = "AuroraMetal";

namespace sky::aurora {

    namespace {
        // Shared create-then-init pattern for every RHI object this device owns.
        template <typename T, typename D>
        T *CreateAndInit(MetalDevice &device, const D &desc)
        {
            @autoreleasepool {
                auto *object = new T(device);
                if (!object->Init(desc)) {
                    delete object;
                    return nullptr;
                }
                return object;
            }
        }

        // MTL pixel formats that support shader-write (storage / UAV) usage.
        bool IsStorageCapableFormat(MTLPixelFormat format)
        {
            static const MTLPixelFormat capable[] = {
                MTLPixelFormatR8Unorm,     MTLPixelFormatR8Uint,   MTLPixelFormatR16Float,   MTLPixelFormatRG16Float,
                MTLPixelFormatRGBA16Float, MTLPixelFormatR32Float, MTLPixelFormatRG32Float,  MTLPixelFormatRGBA32Float,
                MTLPixelFormatR32Uint,     MTLPixelFormatRG32Uint, MTLPixelFormatRGBA32Uint, MTLPixelFormatRGBA8Unorm,
            };
            for (MTLPixelFormat candidate : capable) {
                if (candidate == format) {
                    return true;
                }
            }
            return false;
        }
    } // namespace

    MetalThreadContext::~MetalThreadContext()
    {
        OnDetach();
    }

    void MetalThreadContext::OnAttach(uint32_t threadIndex)
    {
        (void)threadIndex;
        // Autorelease pools are per-thread and are NOT created automatically by
        // ARC: every worker that can autorelease an Obj-C object needs its own
        // pool. objc_autoreleasePoolPush/Pop is portable across MRC/ARC (unlike
        // NSAutoreleasePool, which ARC forbids).
        poolToken = objc_autoreleasePoolPush();
    }

    void MetalThreadContext::OnDetach()
    {
        if (poolToken != nullptr) {
            objc_autoreleasePoolPop(poolToken);
            poolToken = nullptr;
        }
    }

    MetalDevice::MetalDevice(MetalInstance &inst) : instance(inst)
    {
    }

    MetalDevice::~MetalDevice()
    {
        pipelineCache.Clear();
        computePipelineCache.Clear();
        transientPool.reset();
        for (auto &q : queues) {
            q.reset();
        }
        if (metalDevice != nullptr) {
            (void)(__bridge_transfer id<MTLDevice>)metalDevice;
            metalDevice = nullptr;
        }
    }

    bool MetalDevice::OnInit(const DeviceInit &init)
    {
        transientPool = std::make_unique<FrameTransientPool>(
            *this, FrameTransientPoolLimits{.bytes = init.transientPoolBytes, .aliasingMode = init.transientAliasingMode});

        auto *device = (__bridge id<MTLDevice>)instance.GetNativeDevice();
        if (device == nil) {
            LOG_E(TAG, "instance does not provide a Metal device");
            return false;
        }

        metalDevice = (__bridge_retained void *)device;
        blitHelper  = std::make_unique<MetalBlitHelper>(*this);

        for (size_t i = 0; i < queues.size(); ++i) {
            id<MTLCommandQueue> q = [device newCommandQueue];
            if (q == nil) {
                LOG_E(TAG, "failed to create Metal command queue %zu", i);
                return false;
            }
            queues[i] = std::make_unique<MetalQueue>(*this, static_cast<QueueType>(i), (__bridge_retained void *)q);
        }

        LOG_I(TAG, "Metal device initialized: %s", [[device name] UTF8String]);
        return true;
    }

    Queue *MetalDevice::GetQueue(QueueType type)
    {
        return queues[static_cast<size_t>(type)].get();
    }

    void *MetalDevice::GetCommandQueue() const
    {
        const auto &q = queues[static_cast<size_t>(QueueType::GRAPHICS)];
        return q ? q->GetNativeHandle() : nullptr;
    }

    void MetalDevice::UpdateDeviceCaps()
    {
        capability.maxThreads       = std::max(std::thread::hardware_concurrency(), 1U);
        capability.anisotropyEnable = true;

        auto *mtlDevice  = (__bridge id<MTLDevice>)metalDevice;
        capability.isUMA = mtlDevice != nil && [mtlDevice hasUnifiedMemory];
        // Metal guarantees 256-byte alignment for constant buffer offsets on
        // macOS; there is no MTLDevice query for it
        capability.minUniformBufferOffsetAlignment = 256u;
        capability.minStorageBufferOffsetAlignment = 16u;

        if (mtlDevice != nil) {
            if (@available(macOS 10.15, iOS 13.0, *))
                capability.supportsTransientHeapAliasing = true;
            // object/mesh pipeline requires Apple7 (A15) / Mac2 class GPUs
            feature.meshShader = [mtlDevice supportsFamily:MTLGPUFamilyApple7] || [mtlDevice supportsFamily:MTLGPUFamilyMac2];
            // framebuffer fetch (programmable blending input) is an Apple-GPU feature
            feature.framebufferFetch                     = [mtlDevice supportsFamily:MTLGPUFamilyApple1];
            capability.supportsMemoryless                = feature.framebufferFetch;
            capability.supportsTileLocalRead             = feature.framebufferFetch;
            capability.supportsDepthTileLocalRead        = false;
            capability.tileLocalReadRequiresAlignedSlots = true;
            if (feature.framebufferFetch) {
                capability.maxTileColorBytesPerPixel = [mtlDevice supportsFamily:MTLGPUFamilyApple4] ? 64u : 32u;
            } else {
                capability.maxTileColorBytesPerPixel = 0u;
            }
            // MTLDraw*IndirectArguments carry baseInstance
            feature.firstInstanceIndirect = true;
            // Metal loops the requested count through indirect encoders.
            feature.multiDrawIndirect = true;
            // tier2 bindless argument-buffer heap needs shader-side argument
            // buffer emission, which the slang MSL path does not produce yet
            feature.descriptorHeap     = false;
            feature.descriptorIndexing = false;
        }
    }

    std::string MetalDevice::GetDeviceInfo() const
    {
        auto *device = (__bridge id<MTLDevice>)metalDevice;
        if (device == nil) {
            return "Metal";
        }

        NSString *name = [device name];
        return name != nil ? std::string([name UTF8String]) : std::string("Metal");
    }

    DeviceMemoryInfo MetalDevice::QueryMemoryInfo() const
    {
        DeviceMemoryInfo info{};
        auto            *device = (__bridge id<MTLDevice>)metalDevice;
        if (device == nil) {
            return info;
        }

        info.isUnifiedMemory = [device hasUnifiedMemory];
        const auto budget    = static_cast<uint64_t>([device recommendedMaxWorkingSetSize]);
        const auto usage     = static_cast<uint64_t>([device currentAllocatedSize]);
        if (budget == 0) {
#if TARGET_OS_IPHONE
            const auto available = static_cast<uint64_t>(os_proc_available_memory());
            if (available > 0) {
                info.valid          = true;
                info.budgetBytes    = available;
                info.availableBytes = available;
                info.source         = MemoryBudgetSource::SYSTEM_AVAILABLE;
            }
#endif
            return info;
        }

        info.valid          = true;
        info.budgetBytes    = budget;
        info.usageBytes     = std::min(usage, budget);
        info.availableBytes = budget - info.usageBytes;
        info.source         = MemoryBudgetSource::NATIVE_BUDGET;
        return info;
    }

    void MetalDevice::WaitIdle() const
    {
        for (const auto &q : queues) {
            if (q) {
                const_cast<MetalQueue *>(q.get())->WaitIdle();
            }
        }
    }

    CommandPool *MetalDevice::CreateCommandPool(QueueType type)
    {
        auto *queue = queues[static_cast<size_t>(type)].get();
        if (queue == nullptr) {
            return nullptr;
        }
        auto *pool = new MetalCommandPool(*this, queue->GetNativeHandle());
        if (!pool->Init()) {
            delete pool;
            return nullptr;
        }
        return pool;
    }

    Fence *MetalDevice::CreateFence(const Fence::Descriptor &desc)
    {
        return CreateAndInit<MetalFence>(*this, desc);
    }

    Semaphore *MetalDevice::CreateSema(const Semaphore::Descriptor &desc)
    {
        return CreateAndInit<MetalSemaphore>(*this, desc);
    }

    Buffer *MetalDevice::CreateBuffer(const Buffer::Descriptor &desc)
    {
        return CreateAndInit<MetalBuffer>(*this, desc);
    }

    Image *MetalDevice::CreateImage(const Image::Descriptor &desc)
    {
        return CreateAndInit<MetalImage>(*this, desc);
    }

    Sampler *MetalDevice::CreateSampler(const Sampler::Descriptor &desc)
    {
        return CreateAndInit<MetalSampler>(*this, desc);
    }

    ResourceGroup *MetalDevice::CreateResourceGroup(const ResourceGroup::Descriptor &desc)
    {
        return CreateAndInit<MetalResourceGroup>(*this, desc);
    }

    SwapChain *MetalDevice::CreateSwapChain(const SwapChain::Descriptor &desc)
    {
        return CreateAndInit<MetalSwapChain>(*this, desc);
    }

    ShaderFunction *MetalDevice::CreateShaderFunction(const ShaderFunction::Descriptor &desc)
    {
        return CreateAndInit<MetalShaderFunction>(*this, desc);
    }

    Shader *MetalDevice::CreateShader(const Shader::Descriptor &desc)
    {
        return CreateAndInit<MetalShader>(*this, desc);
    }

    GraphicsPipeline *MetalDevice::CreatePipelineState(const GraphicsPipeline::Descriptor &desc)
    {
        return CreateAndInit<MetalGraphicsPipeline>(*this, desc);
    }

    ComputePipeline *MetalDevice::CreatePipelineState(const ComputePipeline::Descriptor &desc)
    {
        return CreateAndInit<MetalComputePipeline>(*this, desc);
    }

    PixelFormatFeatureFlags MetalDevice::GetFormatFeatureFlags(PixelFormat format) const
    {
        const MTLPixelFormat mtlFormat = ToMetalPixelFormat(format);
        if (!SupportsMetalPixelFormat((__bridge id<MTLDevice>)metalDevice, format)) {
            return {};
        }

        const auto             &info = GetImageFormatInfo(format);
        PixelFormatFeatureFlags result;

        if (info.isCompressed) {
            result |= PixelFormatFeatureFlagBit::SAMPLE;
            result |= PixelFormatFeatureFlagBit::SAMPLE_FILTER;
            return result;
        }

        if (info.hasDepth || info.hasStencil) {
            result |= PixelFormatFeatureFlagBit::DEPTH_STENCIL;
            result |= PixelFormatFeatureFlagBit::SAMPLE;
            return result;
        }

        // all valid non-compressed non-depth Metal formats are sampleable
        result |= PixelFormatFeatureFlagBit::SAMPLE;

        // integer formats: no blend, no filter
        const bool isInteger = (format == PixelFormat::R8_UINT || format == PixelFormat::R32_UINT || format == PixelFormat::RG32_UINT ||
                                format == PixelFormat::RGBA32_UINT);

        bool filterable = !isInteger;
        if (format == PixelFormat::RGBA32_SFLOAT || format == PixelFormat::R32_SFLOAT) {
            filterable = false;
            if (@available(macOS 11.0, iOS 14.0, *))
                filterable = ((__bridge id<MTLDevice>)metalDevice).supports32BitFloatFiltering;
        }
        if (filterable) {
            result |= PixelFormatFeatureFlagBit::SAMPLE_FILTER;
        }

        // color attachment: all non-compressed non-depth valid formats
        result |= PixelFormatFeatureFlagBit::COLOR;

        bool blendable = !isInteger;
        if (format == PixelFormat::RGBA32_SFLOAT) {
            blendable         = false;
            const auto native = (__bridge id<MTLDevice>)metalDevice;
            if (@available(macOS 10.15, iOS 13.0, *))
                blendable = [native supportsFamily:MTLGPUFamilyMac2];
            if (@available(macOS 11.0, iOS 13.0, *))
                blendable = blendable || [native supportsFamily:MTLGPUFamilyApple2];
        }
        if (blendable) {
            result |= PixelFormatFeatureFlagBit::BLEND;
        }

        // storage: Metal supports write for most non-compressed formats
        // (8-bit, 16-bit, 32-bit; not sRGB, not 3-channel)
        const bool isSrgb     = (format == PixelFormat::R8_SRGB || format == PixelFormat::RGBA8_SRGB || format == PixelFormat::BGRA8_SRGB);
        const bool is3Channel = (format == PixelFormat::RGB32_SFLOAT || format == PixelFormat::RGB32_UINT);

        if (!isSrgb && !is3Channel && IsStorageCapableFormat(mtlFormat)) {
            result |= PixelFormatFeatureFlagBit::STORAGE;
        }

        // atomic: R32Uint
        if (mtlFormat == MTLPixelFormatR32Uint) {
            result |= PixelFormatFeatureFlagBit::STORAGE_ATOMIC;
        }

        return result;
    }

    DeviceFrameContext *MetalDevice::CreateFrameContext(const DeviceFrameContextInitInfo &info)
    {
        return BackendFrameContext::Create<MetalDeviceFrameContext>(this, info);
    }

    DirectFrameContext *MetalDevice::CreateDirectFrameContext(const DeviceFrameContextInitInfo &info)
    {
        return CreateRingDirectFrameContext(this, info);
    }

    namespace {
        class MetalTransientHeap final : public TransientMemoryHeap {
        public:
            MetalTransientHeap(MetalDevice &dev, TransientHeapClass cls, void *mtlHeapPtr, uint64_t sz, uint64_t align)
                : device(dev), heapClass(cls), heap(mtlHeapPtr), size(sz), alignment(align)
            {
            }
            ~MetalTransientHeap() override
            {
                if (heap != nullptr) {
                    (void)(__bridge_transfer id<MTLHeap>)heap;
                    heap = nullptr;
                }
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
            void *GetNativeHeap() const noexcept
            {
                return heap;
            }

        private:
            MetalDevice       &device;
            TransientHeapClass heapClass;
            void              *heap      = nullptr;
            uint64_t           size      = 0;
            uint64_t           alignment = 0;
        };
    } // namespace

    TransientMemoryRequirements MetalDevice::GetTransientBufferMemoryRequirements(const Buffer::Descriptor &desc) const
    {
        if (!capability.supportsTransientHeapAliasing || desc.memory != MemoryType::GPU_ONLY || !desc.size)
            return {};
        auto *mtlDevice = (__bridge id<MTLDevice>)metalDevice;
        if (mtlDevice == nil)
            return {};
        if (@available(macOS 10.15, iOS 13.0, *)) {
            const MTLResourceOptions options = MTLResourceStorageModePrivate | MTLResourceHazardTrackingModeTracked;
            const MTLSizeAndAlign    sa      = [mtlDevice heapBufferSizeAndAlignWithLength:desc.size options:options];
            if (!sa.size)
                return {};
            return {sa.size, std::max<uint64_t>(1, sa.align), 0, true};
        }
        return {};
    }

    TransientMemoryRequirements MetalDevice::GetTransientImageMemoryRequirements(const Image::Descriptor &desc) const
    {
        if (!capability.supportsTransientHeapAliasing || desc.memory != MemoryType::GPU_ONLY ||
            desc.usage.TestBit(ImageUsageFlagBit::TRANSIENT))
            return {};
        auto *mtlDevice = (__bridge id<MTLDevice>)metalDevice;
        if (mtlDevice == nil || !SupportsMetalPixelFormat(mtlDevice, desc.format))
            return {};
        if (@available(macOS 10.15, iOS 13.0, *)) {
            auto *textureDesc              = [[MTLTextureDescriptor alloc] init];
            textureDesc.textureType        = ToMetalTextureType(desc);
            textureDesc.pixelFormat        = ToMetalPixelFormat(desc.format);
            textureDesc.width              = desc.extent.width;
            textureDesc.height             = desc.extent.height;
            textureDesc.depth              = desc.extent.depth;
            textureDesc.mipmapLevelCount   = desc.mipLevels;
            textureDesc.arrayLength        = desc.arrayLayers;
            textureDesc.sampleCount        = ToMetalSampleCount(desc.samples);
            textureDesc.storageMode        = MTLStorageModePrivate;
            textureDesc.hazardTrackingMode = MTLHazardTrackingModeTracked;
            textureDesc.usage              = ToMetalTextureUsage(desc.usage);
            const MTLSizeAndAlign sa       = [mtlDevice heapTextureSizeAndAlignWithDescriptor:textureDesc];
            if (!sa.size)
                return {};
            return {sa.size, std::max<uint64_t>(1, sa.align), 0, true};
        }
        return {};
    }

    TransientMemoryHeap *
    MetalDevice::CreateTransientHeap(TransientHeapClass heapClass, uint64_t size, uint64_t alignment, uint32_t)
    {
        if (!capability.supportsTransientHeapAliasing || !size)
            return nullptr;
        auto *mtlDevice = (__bridge id<MTLDevice>)metalDevice;
        if (mtlDevice == nil)
            return nullptr;
        if (@available(macOS 10.15, iOS 13.0, *)) {
            auto *heapDesc              = [[MTLHeapDescriptor alloc] init];
            heapDesc.type               = MTLHeapTypePlacement;
            heapDesc.storageMode        = MTLStorageModePrivate;
            heapDesc.hazardTrackingMode = MTLHazardTrackingModeTracked;
            heapDesc.size               = size;
            id<MTLHeap> mtlHeap         = [mtlDevice newHeapWithDescriptor:heapDesc];
            if (mtlHeap == nil) {
                LOG_E(TAG, "Metal newHeapWithDescriptor failed for size=%llu", size);
                return nullptr;
            }
            return new MetalTransientHeap(*this, heapClass, (__bridge_retained void *)mtlHeap, [mtlHeap size], std::max<uint64_t>(alignment, 1));
        }
        return nullptr;
    }

    Buffer *MetalDevice::CreateAliasingBuffer(TransientMemoryHeap &heap, uint64_t offset, const Buffer::Descriptor &desc)
    {
        if (heap.GetDevice() != this)
            return nullptr;
        auto &mtlHeap = static_cast<MetalTransientHeap &>(heap);
        auto *buf     = new MetalBuffer(*this);
        if (!buf->InitAliased(heap, mtlHeap.GetNativeHeap(), offset, desc)) {
            delete buf;
            return nullptr;
        }
        return buf;
    }

    Image *MetalDevice::CreateAliasingImage(TransientMemoryHeap &heap, uint64_t offset, const Image::Descriptor &desc)
    {
        if (heap.GetDevice() != this)
            return nullptr;
        auto &mtlHeap = static_cast<MetalTransientHeap &>(heap);
        auto *img     = new MetalImage(*this);
        if (!img->InitAliased(heap, mtlHeap.GetNativeHeap(), offset, desc)) {
            delete img;
            return nullptr;
        }
        return img;
    }

    bool MetalDevice::SetTransientAliasingMode(TransientAliasingMode mode)
    {
        return transientPool && transientPool->SetAliasingMode(mode);
    }

    TransientAliasingMode MetalDevice::GetTransientAliasingMode() const
    {
        return transientPool ? transientPool->GetAliasingMode() : TransientAliasingMode::OBJECT;
    }

} // namespace sky::aurora
