//
// Created by Zach Lee on 2022/11/10.
//

#pragma once

#include <core/template/Flags.h>
#include <core/template/ReferenceObject.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sky::aurora {
    static constexpr uint32_t INVALID_INDEX = ~(0U);

    // Active RHI backend. DEFAULT is resolved by the instance to a concrete backend.
    enum class API { DEFAULT = 0, VULKAN, METAL, DX12 };

    enum class PixelFormat : uint32_t {
        UNDEFINED = 0,
        R8_UINT,
        R8_UNORM,
        R8_SRGB,
        RGBA8_UNORM,
        RGBA8_SRGB,
        BGRA8_UNORM,
        BGRA8_SRGB,
        R16_UNORM,
        RG16_UNORM,
        RGBA16_UNORM,
        R16_SFLOAT,
        RG16_SFLOAT,
        RGBA16_SFLOAT,
        R32_SFLOAT,
        RG32_SFLOAT,
        RGB32_SFLOAT,
        RGBA32_SFLOAT,
        R32_UINT,
        RG32_UINT,
        RGB32_UINT,
        RGBA32_UINT,
        D32,
        D24_S8,
        D32_S8,
        BC1_RGB_UNORM_BLOCK,
        BC1_RGB_SRGB_BLOCK,
        BC1_RGBA_UNORM_BLOCK,
        BC1_RGBA_SRGB_BLOCK,
        BC2_UNORM_BLOCK,
        BC2_SRGB_BLOCK,
        BC3_UNORM_BLOCK,
        BC3_SRGB_BLOCK,
        BC4_UNORM_BLOCK,
        BC4_SNORM_BLOCK,
        BC5_UNORM_BLOCK,
        BC5_SNORM_BLOCK,
        BC6H_UFLOAT_BLOCK,
        BC6H_SFLOAT_BLOCK,
        BC7_UNORM_BLOCK,
        BC7_SRGB_BLOCK,
        ETC2_R8G8B8_UNORM_BLOCK,
        ETC2_R8G8B8_SRGB_BLOCK,
        ETC2_R8G8B8A1_UNORM_BLOCK,
        ETC2_R8G8B8A1_SRGB_BLOCK,
        ETC2_R8G8B8A8_UNORM_BLOCK,
        ETC2_R8G8B8A8_SRGB_BLOCK,
        ASTC_4x4_UNORM_BLOCK,
        ASTC_4x4_SRGB_BLOCK,
        ASTC_8x8_UNORM_BLOCK,
        ASTC_8x8_SRGB_BLOCK,
        ASTC_10x10_UNORM_BLOCK,
        ASTC_10x10_SRGB_BLOCK,
        ASTC_12x12_UNORM_BLOCK,
        ASTC_12x12_SRGB_BLOCK,
        ASTC_6x6_UNORM_BLOCK,
        ASTC_6x6_SRGB_BLOCK,
        MAX
    };

    enum class Format : uint32_t {
        UNDEFINED = 0,
        F_R32,
        F_RG32,
        F_RGB32,
        F_RGBA32,
        F_R8,
        F_RG8,
        F_RGB8,
        F_RGBA8,
        U_R8,
        U_RG8,
        U_RGB8,
        U_RGBA8,
        U_R16,
        U_RG16,
        U_RGB16,
        U_RGBA16,
        U_R32,
        U_RG32,
        U_RGB32,
        U_RGBA32,
    };

    enum class IndexType : uint32_t {
        NONE = 0,
        U16,
        U32,
    };

    enum class ImageType : uint32_t { IMAGE_1D, IMAGE_2D, IMAGE_3D };

    enum class ImageViewType : uint32_t {
        VIEW_2D,
        VIEW_2D_ARRAY,
        VIEW_CUBE,
        VIEW_CUBE_ARRAY,
        VIEW_3D,
    };

    enum class MemoryType : uint32_t { GPU_ONLY, CPU_ONLY, CPU_TO_GPU, GPU_TO_CPU };

    enum class Filter : uint32_t {
        NEAREST = 0,
        LINEAR  = 1,
        END,
    };

    enum class MipFilter : uint32_t {
        NEAREST = 0,
        LINEAR  = 1,
        END,
    };

    enum class WrapMode : uint32_t {
        REPEAT               = 0,
        MIRRORED_REPEAT      = 1,
        CLAMP_TO_EDGE        = 2,
        CLAMP_TO_BORDER      = 3,
        MIRROR_CLAMP_TO_EDGE = 4,
        END,
    };

    enum class PresentMode : uint32_t { IMMEDIATE = 0, VSYNC = 1 };

    enum class BlendFactor : uint32_t {
        ZERO                     = 0,
        ONE                      = 1,
        SRC_COLOR                = 2,
        ONE_MINUS_SRC_COLOR      = 3,
        DST_COLOR                = 4,
        ONE_MINUS_DST_COLOR      = 5,
        SRC_ALPHA                = 6,
        ONE_MINUS_SRC_ALPHA      = 7,
        DST_ALPHA                = 8,
        ONE_MINUS_DST_ALPHA      = 9,
        CONSTANT_COLOR           = 10,
        ONE_MINUS_CONSTANT_COLOR = 11,
        CONSTANT_ALPHA           = 12,
        ONE_MINUS_CONSTANT_ALPHA = 13,
        SRC_ALPHA_SATURATE       = 14,
        SRC1_COLOR               = 15,
        ONE_MINUS_SRC1_COLOR     = 16,
        SRC1_ALPHA               = 17,
        ONE_MINUS_SRC1_ALPHA     = 18,
        END,
    };

    enum class BlendOp : uint32_t {
        ADD      = 0,
        SUBTRACT = 1,
        END,
    };

    enum class CompareOp : uint32_t {
        NEVER            = 0,
        LESS             = 1,
        EQUAL            = 2,
        LESS_OR_EQUAL    = 3,
        GREATER          = 4,
        NOT_EQUAL        = 5,
        GREATER_OR_EQUAL = 6,
        ALWAYS           = 7,
        END,
    };

    enum class StencilOp : uint32_t {
        KEEP                = 0,
        ZERO                = 1,
        REPLACE             = 2,
        INCREMENT_AND_CLAMP = 3,
        DECREMENT_AND_CLAMP = 4,
        INVERT              = 5,
        INCREMENT_AND_WRAP  = 6,
        DECREMENT_AND_WRAP  = 7,
        END,
    };

    enum class SampleCount : uint32_t {
        X1  = 0x00000001,
        X2  = 0x00000002,
        X4  = 0x00000004,
        X8  = 0x00000008,
        X16 = 0x00000010,
        X32 = 0x00000020,
        X64 = 0x00000040,
    };

    enum class PrimitiveTopology : uint32_t {
        POINT_LIST     = 0,
        LINE_LIST      = 1,
        LINE_STRIP     = 2,
        TRIANGLE_LIST  = 3,
        TRIANGLE_STRIP = 4,
        TRIANGLE_FAN   = 5,
    };

    enum class PolygonMode : uint32_t {
        FILL  = 0,
        LINE  = 1,
        POINT = 2,
        END,
    };

    enum class FrontFace : uint32_t {
        CW  = 0,
        CCW = 1,
        END,
    };

    enum class LoadOp : uint32_t { DONT_CARE = 0, LOAD = 1, CLEAR = 2 };

    enum class StoreOp : uint32_t {
        DONT_CARE = 0,
        STORE     = 1,
    };

    enum class VertexInputRate : uint8_t { PER_VERTEX = 0, PER_INSTANCE = 1 };

    enum class QueueType : uint8_t {
        GRAPHICS,
        COMPUTE,
        TRANSFER,
    };

    enum class SubPassContent : uint32_t {
        INLINE                    = 0,
        SECONDARY_COMMAND_BUFFERS = 1,
    };

    enum class ImageLayout : uint32_t {
        UNDEFINED,
        GENERAL,
        COLOR_ATTACHMENT,
        DEPTH_STENCIL_ATTACHMENT,
        DEPTH_STENCIL_READ_ONLY,
        SHADER_READ_ONLY,
        TRANSFER_SRC,
        TRANSFER_DST,
        PRESENT,
        FRAGMENT_SHADING_RATE_ATTACHMENT,
        FEEDBACK_LOOP,
        END
    };

    enum class QueryType : uint32_t {
        PIPELINE_STATISTICS = 0,
        TIME_STAMP,
        OCCLUSION,
    };

    // flag bit
    // Stage-agnostic resource access classes (shader stage is expressed separately
    // via PipelineStageFlags in the barrier, not encoded in the access bit).
    enum class AccessFlagBit : uint64_t {
        NONE            = 0x00000000,
        INDIRECT_BUFFER = 0x00000001,
        INDEX_BUFFER    = 0x00000002,
        VERTEX_BUFFER   = 0x00000004,
        CBV             = 0x00000008,
        SRV             = 0x00000010,
        UAV             = 0x00000020,
        RTV             = 0x00000040,
        DSV             = 0x00000080,
        DSV_READ        = 0x00000100,
        COPY_SRC        = 0x00000200,
        COPY_DST        = 0x00000400,
        PRESENT         = 0x00000800,
        GENERAL         = 0x00001000,
    };
    using AccessFlags = Flags<AccessFlagBit>;
    ENABLE_FLAG_BIT_OPERATOR(AccessFlagBit)

    enum class ImageUsageFlagBit : uint32_t {
        NONE             = 0x00000000,
        TRANSFER_SRC     = 0x00000001,
        TRANSFER_DST     = 0x00000002,
        SAMPLED          = 0x00000004,
        STORAGE          = 0x00000008,
        RENDER_TARGET    = 0x00000010,
        DEPTH_STENCIL    = 0x00000020,
        TRANSIENT        = 0x00000040,
        INPUT_ATTACHMENT = 0x00000080,
    };
    using ImageUsageFlags = Flags<ImageUsageFlagBit>;
    ENABLE_FLAG_BIT_OPERATOR(ImageUsageFlagBit)

    enum class ImageViewUsageFlagBit : uint32_t {
        NONE                = 0x00000000,
        CUBE_MAP_COMPATIBLE = 0x00000001,
    };
    using ImageViewUsageFlags = Flags<ImageViewUsageFlagBit>;
    ENABLE_FLAG_BIT_OPERATOR(ImageViewUsageFlagBit)

    enum class AspectFlagBit : uint32_t {
        COLOR_BIT   = 0x00000001,
        DEPTH_BIT   = 0x00000002,
        STENCIL_BIT = 0x00000004,
    };
    using AspectFlags = Flags<AspectFlagBit>;
    ENABLE_FLAG_BIT_OPERATOR(AspectFlagBit)

    enum class BufferUsageFlagBit : uint32_t {
        NONE         = 0x00000000,
        TRANSFER_SRC = 0x00000001,
        TRANSFER_DST = 0x00000002,
        UNIFORM      = 0x00000004,
        STORAGE      = 0x00000008,
        VERTEX       = 0x00000010,
        INDEX        = 0x00000020,
        INDIRECT     = 0x00000040,
    };
    using BufferUsageFlags = Flags<BufferUsageFlagBit>;
    ENABLE_FLAG_BIT_OPERATOR(BufferUsageFlagBit)

    enum class ShaderStageFlagBit : uint32_t { VS = 0x01, FS = 0x02, CS = 0x04, TAS = 0x80, MS = 0x100, GFX = VS | FS };
    using ShaderStageFlags = Flags<ShaderStageFlagBit>;
    ENABLE_FLAG_BIT_OPERATOR(ShaderStageFlagBit)

    enum class CullModeFlagBits : uint32_t {
        NONE  = 0x00000000,
        FRONT = 0x00000001,
        BACK  = 0x00000002,
    };
    using CullingModeFlags = Flags<CullModeFlagBits>;
    ENABLE_FLAG_BIT_OPERATOR(CullModeFlagBits)

    enum class PipelineStageBit : uint32_t {
        NONE            = 0x00000000,
        TOP             = 0x00000001,
        DRAW_INDIRECT   = 0x00000002,
        VERTEX_INPUT    = 0x00000004,
        VERTEX_SHADER   = 0x00000008,
        FRAGMENT_SHADER = 0x00000010,
        EARLY_FRAGMENT  = 0x00000020,
        LATE_FRAGMENT   = 0x00000040,
        COLOR_OUTPUT    = 0x00000080,
        COMPUTE_SHADER  = 0x00000100,
        TRANSFER        = 0x00000200,
        BOTTOM          = 0x00000400
    };
    using PipelineStageFlags = Flags<PipelineStageBit>;
    ENABLE_FLAG_BIT_OPERATOR(PipelineStageBit)

    enum class DescriptorBindFlagBit : uint32_t { NONE = 0x00000000, FEEDBACK_LOOP = 0x00000001 };
    using DescriptorBindFlags = Flags<DescriptorBindFlagBit>;
    ENABLE_FLAG_BIT_OPERATOR(DescriptorBindFlagBit)

    enum class PipelineStatisticFlagBits : uint32_t {
        IA_VERTICES      = 0x00000001,
        IA_PRIMITIVES    = 0x00000002,
        VS_INVOCATIONS   = 0x00000004,
        CLIP_INVOCATIONS = 0x00000008,
        CLIP_PRIMITIVES  = 0x00000010,
        FS_INVOCATIONS   = 0x00000020,
        CS_INVOCATIONS   = 0x00000040,
        ALL              = IA_VERTICES | IA_PRIMITIVES | VS_INVOCATIONS | CLIP_INVOCATIONS | CLIP_PRIMITIVES | FS_INVOCATIONS | CS_INVOCATIONS
    };
    using PipelineStatisticFlags = Flags<PipelineStatisticFlagBits>;
    ENABLE_FLAG_BIT_OPERATOR(PipelineStatisticFlagBits)

    enum class PixelFormatFeatureFlagBit : uint32_t {
        COLOR          = 0x00000001,
        BLEND          = 0x00000002,
        DEPTH_STENCIL  = 0x00000004,
        SHADING_RATE   = 0x00000008,
        SAMPLE         = 0x00000010,
        SAMPLE_FILTER  = 0x00000020,
        STORAGE        = 0x00000040,
        STORAGE_ATOMIC = 0x00000080
    };
    using PixelFormatFeatureFlags = Flags<PixelFormatFeatureFlagBit>;
    ENABLE_FLAG_BIT_OPERATOR(PixelFormatFeatureFlagBit)

    // structs
    struct Offset2D {
        int32_t x;
        int32_t y;
    };

    struct Offset3D {
        int32_t x;
        int32_t y;
        int32_t z;
    };

    struct Extent2D {
        uint32_t width;
        uint32_t height;
    };

    struct Extent3D {
        uint32_t width;
        uint32_t height;
        uint32_t depth;
    };

    struct Rect2D {
        Offset2D offset;
        Extent2D extent;
    };

    struct Viewport {
        float x        = 0.f;
        float y        = 0.f;
        float width    = 1.f;
        float height   = 1.f;
        float minDepth = 0.f;
        float maxDepth = 1.f;
    };

    union ClearColorValue {
        float    float32[4];
        int32_t  int32[4];
        uint32_t uint32[4];
    };

    struct ClearDepthStencilValue {
        float    depth;
        uint32_t stencil;
    };

    union ClearValue {
        ClearValue() noexcept = default;
        ClearValue(float r, float g, float b, float a) noexcept
        {
            color.float32[0] = r;
            color.float32[1] = g;
            color.float32[2] = b;
            color.float32[3] = a;
        }

        ClearValue(uint32_t r, uint32_t g, uint32_t b, uint32_t a) noexcept
        {
            color.uint32[0] = r;
            color.uint32[1] = g;
            color.uint32[2] = b;
            color.uint32[3] = a;
        }

        ClearValue(float d, uint32_t s) noexcept
        {
            depthStencil.depth   = d;
            depthStencil.stencil = s;
        }

        ClearColorValue        color;
        ClearDepthStencilValue depthStencil;
    };

    struct PushConstantRange {
        ShaderStageFlags stageFlags;
        uint32_t         offset;
        uint32_t         size;
    };

    struct IUploadStream : public RefObject {
        IUploadStream()                                                               = default;
        ~IUploadStream() override                                                     = default;
        virtual const uint8_t *Data(uint64_t offset)                                  = 0;
        virtual void           ReadData(uint64_t offset, uint64_t size, uint8_t *out) = 0;
    };

    struct BufferUploadRequest {
        CounterPtr<IUploadStream> source;
        uint64_t                  offset    = 0; // source offset into the stream
        uint64_t                  size      = 0;
        uint64_t                  dstOffset = 0; // destination offset into the buffer
    };

    struct ImageUploadRequest {
        CounterPtr<IUploadStream> source;
        uint64_t                  offset   = 0; // source offset into the stream (bytes)
        uint64_t                  size     = 0; // bytes to read (strided data included)
        uint32_t                  mipLevel = 0;
        uint32_t                  layer    = 0;
        // Source buffer row length / slice height in texels. 0 means tightly
        // packed (= imageExtent.width / imageExtent.height). Non-zero for a
        // strided sub-region whose source row/slice pitch is larger than the
        // copied extent.
        uint32_t bufferRowLength   = 0;
        uint32_t bufferImageHeight = 0;
        Offset3D imageOffset       = {0, 0, 0};
        Extent3D imageExtent       = {0, 0, 0};
    };

    // Opaque waitable handle returned by Queue upload operations.
    using TransferTaskHandle = uint32_t;

    struct ImageFormatInfo {
        uint32_t components   = 1;
        uint32_t blockSize    = 4;
        uint32_t blockWidth   = 1;
        uint32_t blockHeight  = 1;
        bool     isCompressed = false;
        bool     hasDepth     = false;
        bool     hasStencil   = false;
    };

    const ImageFormatInfo &GetImageFormatInfo(PixelFormat format);

    // Row pitch in bytes for a tightly-packed buffer row of `width` texels,
    // accounting for block-compressed formats (BC/ASTC).
    uint64_t GetImageRowPitch(PixelFormat format, uint32_t width);

    // Slice pitch in bytes for a tightly-packed 3D/array slice of `width` x
    // `height` texels, accounting for block-compressed formats.
    uint64_t GetImageSlicePitch(PixelFormat format, uint32_t width, uint32_t height);

    struct ImageSubRange {
        uint32_t    baseLevel = 0;
        uint32_t    levels    = 1;
        uint32_t    baseLayer = 0;
        uint32_t    layers    = 1;
        AspectFlags aspectMask;
    };

    struct ImageSubRangeLayers {
        uint32_t    level     = 0;
        uint32_t    baseLayer = 0;
        uint32_t    layers    = 1;
        AspectFlags aspectMask;
    };

    struct BlitInfo {
        ImageSubRangeLayers srcRange;
        ImageSubRangeLayers dstRange;
        Offset3D            srcOffsets[2];
        Offset3D            dstOffsets[2];
    };

    struct ResolveInfo {
        ImageSubRangeLayers srcRange;
        ImageSubRangeLayers dstRange;
        Offset3D            srcOffset;
        Offset3D            dstOffset;
        Extent3D            extent;
    };

    struct StencilState {
        StencilOp failOp      = StencilOp::KEEP;
        StencilOp passOp      = StencilOp::KEEP;
        StencilOp depthFailOp = StencilOp::KEEP;
        CompareOp compareOp   = CompareOp::NEVER;
        uint32_t  compareMask = 0;
        uint32_t  writeMask   = 0;
        uint32_t  reference   = 0;
    };

    struct DepthStencil {
        bool         depthTest   = false;
        bool         depthWrite  = false;
        bool         stencilTest = false;
        bool         rsv         = false;
        CompareOp    compareOp   = CompareOp::LESS_OR_EQUAL;
        float        minDepth    = 0.f;
        float        maxDepth    = 1.f;
        StencilState front;
        StencilState back;
    };

    struct BlendState {
        bool        blendEn      = false;
        uint8_t     writeMask    = 0xF;
        BlendFactor srcColor     = BlendFactor::ZERO;
        BlendFactor dstColor     = BlendFactor::ZERO;
        BlendFactor srcAlpha     = BlendFactor::ZERO;
        BlendFactor dstAlpha     = BlendFactor::ZERO;
        BlendOp     colorBlendOp = BlendOp::ADD;
        BlendOp     alphaBlendOp = BlendOp::ADD;
    };

    struct RasterState {
        bool             depthClampEnable        = false;
        bool             rasterizerDiscardEnable = false;
        bool             depthBiasEnable         = false;
        bool             depthClipEnable         = false;
        float            depthBiasConstantFactor = 0.f;
        float            depthBiasClamp          = 0.f;
        float            depthBiasSlopeFactor    = 0.f;
        float            lineWidth               = 1.f;
        CullingModeFlags cullMode                = CullModeFlagBits::NONE;
        FrontFace        frontFace               = FrontFace::CCW;
        PolygonMode      polygonMode             = PolygonMode::FILL;
    };

    struct InputAssembly {
        PrimitiveTopology topology = PrimitiveTopology::TRIANGLE_LIST;
    };

    struct MultiSample {
        bool        alphaToCoverage = false;
        SampleCount sampleCount     = SampleCount::X1;
    };

    struct VertexAttributeDesc {
        uint32_t    location      = 0;
        uint32_t    binding       = 0;
        uint32_t    offset        = 0;
        Format      format        = Format::UNDEFINED;
        const char *semantic      = nullptr;
        uint32_t    semanticIndex = 0;
    };

    struct VertexBindingDesc {
        uint32_t        binding   = 0;
        uint32_t        stride    = 0;
        VertexInputRate inputRate = VertexInputRate::PER_VERTEX;
    };

    struct PipelineState {
        DepthStencil                     depthStencil;
        MultiSample                      multiSample;
        InputAssembly                    inputAssembly;
        RasterState                      rasterState;
        std::vector<BlendState>          blendStates;
        std::vector<VertexBindingDesc>   vertexBindings;
        std::vector<VertexAttributeDesc> vertexAttributes;
    };

    struct BufferViewDesc {
        uint64_t offset = 0;
        uint64_t range  = 0;
    };

    struct BufferImageCopy {
        uint64_t bufferOffset = 0;
        // Pitch is in texels; zero uses imageExtent. Padding is not copied.
        uint32_t            bufferRowLength   = 0;
        uint32_t            bufferImageHeight = 0;
        ImageSubRangeLayers subRange;
        Offset3D            imageOffset = {0, 0, 0};
        Extent3D            imageExtent = {0, 0, 0};
    };

    struct PipelineStatisticData {
        uint64_t iaVertices      = 0;
        uint64_t iaPrimitives    = 0;
        uint64_t vsInvocations   = 0;
        uint64_t clipInvocations = 0;
        uint64_t clipPrimitives  = 0;
        uint64_t fsInvocations   = 0;
        uint64_t csInvocations   = 0;
    };

    struct DeviceFeature {
        bool sparseBinding              = false;
        bool descriptorIndexing         = false;
        bool descriptorHeap             = false;
        bool variableRateShading        = false;
        bool multiView                  = false;
        bool meshShader                 = false;
        bool framebufferFetch           = false;
        bool frameBufferFetchDS         = false;
        bool frameBufferFetchNoCoherent = false;
        bool multiDrawIndirect          = false;
        bool firstInstanceIndirect      = false;
        bool depthStencilResolve        = false;
    };

    enum class MemoryBudgetSource : uint8_t {
        UNAVAILABLE = 0,
        NATIVE_BUDGET,
        HEAP_SIZE,
        ADAPTER_MEMORY,
        SYSTEM_AVAILABLE,
        CONFIG_FALLBACK,
        END
    };

    struct DeviceMemoryInfo {
        bool               valid           = false;
        uint64_t           budgetBytes     = 0;
        uint64_t           usageBytes      = 0;
        uint64_t           availableBytes  = 0;
        bool               isUnifiedMemory = false;
        MemoryBudgetSource source          = MemoryBudgetSource::UNAVAILABLE;
    };

    struct MeshShaderProperties {
        uint32_t maxTaskPayloadSize;      // [16384
        uint32_t maxMeshOutputVertices;   // [256
        uint32_t maxMeshOutputPrimitives; // [256
    };

    struct BufferNameHandler {
        uint32_t binding;
        uint32_t offset;
        uint32_t size;
    };

    struct BindingHandler {
        uint32_t binding;
        uint32_t size;
    };

    struct ShaderVertexInput;

    // draw commands
    struct CmdDrawLinear {
        uint32_t vertexCount   = 0;
        uint32_t instanceCount = 1;
        uint32_t firstVertex   = 0;
        uint32_t firstInstance = 0;
    };

    struct CmdDrawIndexed {
        uint32_t indexCount    = 0;
        uint32_t instanceCount = 1;
        uint32_t firstIndex    = 0;
        int32_t  vertexOffset  = 0;
        uint32_t firstInstance = 0;
    };

    struct CmdDispatch {
        uint32_t x = 1;
        uint32_t y = 1;
        uint32_t z = 1;
    };

    // forward declarations for pointer-only usage
    class Image;
    class Buffer;

    static constexpr uint32_t MAX_COLOR_ATTACHMENTS = 8;
    static constexpr uint32_t MAX_VERTEX_BINDINGS   = 16;
    // Global/Pass/Batch/Material. Vulkan guarantees at least four bound sets.
    static constexpr uint32_t MAX_SHADER_SETS = 4;
    static constexpr uint32_t MAX_VIEWPORTS   = 16;

    // rendering attachment
    struct ColorAttachment {
        Image     *image   = nullptr;
        LoadOp     loadOp  = LoadOp::DONT_CARE;
        StoreOp    storeOp = StoreOp::STORE;
        ClearValue clearValue;
    };

    struct DepthStencilAttachment {
        Image     *image          = nullptr;
        LoadOp     depthLoadOp    = LoadOp::DONT_CARE;
        StoreOp    depthStoreOp   = StoreOp::STORE;
        LoadOp     stencilLoadOp  = LoadOp::DONT_CARE;
        StoreOp    stencilStoreOp = StoreOp::DONT_CARE;
        ClearValue clearValue;
    };

    struct RenderingInfo {
        Rect2D                 renderArea                    = {};
        uint32_t               numColors                     = 0;
        ColorAttachment        colors[MAX_COLOR_ATTACHMENTS] = {};
        DepthStencilAttachment depthStencil;
    };

    struct BufferView {
        Buffer  *buffer = nullptr;
        uint64_t offset = 0;
        uint64_t range  = 0;
    };

    struct ImageBarrierInfo {
        Image        *image = nullptr;
        ImageSubRange subRange;
        AccessFlags   srcAccess;
        AccessFlags   dstAccess;
        ImageLayout   oldLayout = ImageLayout::UNDEFINED;
        ImageLayout   newLayout = ImageLayout::UNDEFINED;
    };

    struct BufferBarrierInfo {
        Buffer     *buffer = nullptr;
        uint64_t    offset = 0;
        uint64_t    range  = 0;
        AccessFlags srcAccess;
        AccessFlags dstAccess;
    };

    struct MemoryBarrierInfo {
        AccessFlags srcAccess;
        AccessFlags dstAccess;
    };

    struct BarrierInfo {
        PipelineStageFlags             srcStage = PipelineStageBit::TOP;
        PipelineStageFlags             dstStage = PipelineStageBit::BOTTOM;
        std::vector<MemoryBarrierInfo> memoryBarriers;
        std::vector<BufferBarrierInfo> bufferBarriers;
        std::vector<ImageBarrierInfo>  imageBarriers;
    };

}; // namespace sky::aurora
