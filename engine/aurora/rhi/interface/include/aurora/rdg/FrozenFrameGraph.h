#pragma once

#include <array>
#include <aurora/rdg/FrameExecutionTypes.h>
#include <aurora/rhi/Buffer.h>
#include <aurora/rhi/Image.h>
#include <aurora/rhi/Sampler.h>
#include <aurora/rhi/Shader.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sky::aurora {

    class CommandBuffer;

    // Values are append-only: existing copy/raster validation ranges stay stable.
    enum class CopyBufferState : uint8_t { COMMON, HOST_WRITE, COPY_SOURCE, COPY_DESTINATION, HOST_READ, RASTER_READ, SHADER_READ, UNORDERED_ACCESS, END };
    constexpr bool IsValidFrameBufferState(CopyBufferState state) noexcept
    {
        return state < CopyBufferState::END;
    }

    struct GraphBufferHandle {
        uint64_t graph                                       = 0;
        uint32_t index                                       = UINT32_MAX;
        bool     operator==(const GraphBufferHandle &) const = default;
    };

    struct BufferContentRange {
        uint64_t offset = 0, size = 0;
        bool     operator==(const BufferContentRange &) const = default;
    };
    struct FrameGraphBuffer {
        BufferPtr                         buffer;
        uint64_t                          size        = 0;
        CopyBufferState                   initial     = CopyBufferState::COMMON;
        CopyBufferState                   final       = CopyBufferState::COMMON;
        bool                              initialized = false;
        std::optional<Buffer::Descriptor> transient;
        // Byte coverage only; partial declarations exclude whole initialization and transient storage.
        std::vector<BufferContentRange> initializedRanges;
    };

    struct BufferCopyPass {
        GraphBufferHandle source;
        GraphBufferHandle destination;
        uint64_t          sourceOffset      = 0;
        uint64_t          destinationOffset = 0;
        uint64_t          size              = 0;
        bool              sideEffect        = false;
        std::string       profileLabel;
    };

    struct GraphBufferExport {
        GraphBufferHandle buffer;
        uint64_t          offset = 0;
        uint64_t          size   = 0;
    };

    struct GraphImageHandle {
        uint64_t graph                                      = 0;
        uint32_t index                                      = UINT32_MAX;
        bool     operator==(const GraphImageHandle &) const = default;
    };
    struct ImageContentSpan {
        uint64_t begin = 0, end = 0;
        bool     operator==(const ImageContentSpan &) const = default;
    };
    using ImageContentSnapshot = std::shared_ptr<const std::vector<ImageContentSpan>>;

    struct ImageContentRegion {
        uint32_t mip = 0, layer = 0;
        Rect2D   rectangle{};
    };
    struct ImageBoundaryState {
        ImageBoundaryState(ImageLayout layout = ImageLayout::UNDEFINED) : layouts(layout)
        {
        }
        explicit ImageBoundaryState(std::vector<ImageLayout> values) : layouts(std::move(values))
        {
        }
        // Validate against the descriptor before indexing; explicit tables use layer * mipLevels + mip.
        ImageLayout At(uint32_t subresource) const
        {
            const auto *uniform = std::get_if<ImageLayout>(&layouts);
            return uniform ? *uniform : std::get<std::vector<ImageLayout>>(layouts)[subresource];
        }
        bool                                                operator==(const ImageBoundaryState &) const noexcept;
        std::variant<ImageLayout, std::vector<ImageLayout>> layouts;
    };
    std::optional<FrameError> ValidateImageBoundaryState(const ImageBoundaryState &, uint64_t subresourceCount, bool final = false) noexcept;

    class FrameImageReference {
    public:
        FrameImageReference() = default;
        FrameImageReference(ImagePtr value) : owned(std::move(value))
        {
        }
        static FrameImageReference Borrow(Image *image, DeviceFrameLease lease, std::shared_ptr<const void> owner)
        {
            FrameImageReference result;
            result.borrowed = image;
            result.lease    = lease;
            result.owner    = std::move(owner);
            return result;
        }
        Image *Get() const noexcept
        {
            return owned ? owned.Get() : borrowed;
        }
        Image *operator->() const noexcept
        {
            return Get();
        }
        explicit operator bool() const noexcept
        {
            return Get() != nullptr;
        }
        bool IsBorrowed() const noexcept
        {
            return borrowed != nullptr;
        }
        bool ValidFor(const DeviceFrameLease &value) const noexcept
        {
            return !borrowed || (owner && lease == value);
        }
        bool HasOwner() const noexcept
        {
            return !borrowed || bool(owner);
        }
        const ImagePtr &GetOwned() const noexcept
        {
            return owned;
        }
        bool HasSameLifetime(const FrameImageReference &other) const noexcept
        {
            return Get() == other.Get() && IsBorrowed() == other.IsBorrowed() && (!borrowed || (lease == other.lease && owner == other.owner));
        }

    private:
        ImagePtr                    owned;
        Image                      *borrowed = nullptr;
        DeviceFrameLease            lease;
        std::shared_ptr<const void> owner;
    };

    struct FrameGraphImage {
        FrameImageReference image;
        Image::Descriptor   descriptor;
        ImageBoundaryState  initial = ImageLayout::UNDEFINED;
        ImageBoundaryState  final   = ImageLayout::TRANSFER_SRC;
        // Whole initialization excludes partial declarations; contents do not change the boundary layout.
        bool                            initialized = false;
        bool                            transient   = false;
        std::vector<ImageSubRange>      initializedRanges;
        std::vector<ImageContentRegion> initializedRegions;
        ImageContentSnapshot            initializedContents;
    };
    enum class ImageCopyDirection : uint8_t { BUFFER_TO_IMAGE, IMAGE_TO_BUFFER, END };
    struct BufferImageCopyPass {
        GraphBufferHandle  buffer;
        GraphImageHandle   image;
        BufferImageCopy    region;
        ImageCopyDirection direction  = ImageCopyDirection::BUFFER_TO_IMAGE;
        bool               sideEffect = false;
        std::string        profileLabel;
    };
    struct RasterBufferRange {
        GraphBufferHandle buffer;
        uint64_t          offset = 0;
        uint64_t          size   = 0;
    };
    struct RasterVertexStream {
        RasterBufferRange range;
        uint32_t          stride = 0;
        VertexInputRate   rate   = VertexInputRate::PER_VERTEX;
    };
    struct RasterVertexAttribute {
        uint32_t    location = 0, binding = 0, offset = 0;
        Format      format = Format::UNDEFINED;
        std::string semantic;
        uint32_t    semanticIndex                                   = 0;
        bool        operator==(const RasterVertexAttribute &) const = default;
    };
    struct RasterIndexedDraw {
        RasterBufferRange range;
        IndexType         type = IndexType::U32;
        CmdDrawIndexed    command;
    };
    // Draw arguments are GPU-produced; the graph validates layout/range and content initialization.
    struct RasterIndirectDraw {
        RasterBufferRange arguments;
        uint32_t          drawCount = 1;
        uint32_t          stride    = 0; // Zero means backend-tightly packed.
    };
    enum class IndirectCommandKind : uint8_t { DRAW, DRAW_INDEXED, DISPATCH, END };
    struct IndirectArgumentLayout {
        uint32_t stride = 0;
        uint64_t size   = 0;
    };
    std::variant<FrameError, IndirectArgumentLayout>
    ResolveIndirectArgumentLayout(IndirectCommandKind, uint32_t count = 1, uint32_t stride = 0) noexcept;
    struct RasterUniformBinding {
        uint32_t          set = 0, binding = 0;
        RasterBufferRange range;
        uint32_t          dynamicOffset = 0;
    };
    struct RasterDepthState {
        bool      test = false, write = false;
        CompareOp compare                                    = CompareOp::LESS_OR_EQUAL;
        bool      operator==(const RasterDepthState &) const = default;
    };
    struct RasterImageView {
        ImageViewType type    = ImageViewType::VIEW_2D;
        uint32_t      baseMip = 0, mipCount = 0;
        uint32_t      baseLayer = 0, layerCount = 1;
        // Zero mipCount selects the remaining mips; layers always have an explicit nonzero count.
        bool operator==(const RasterImageView &) const = default;
    };
    struct RasterImageBinding {
        uint32_t         set = 0, binding = 0;
        GraphImageHandle image;
        RasterImageView  view;
    };
    struct RasterSamplerBinding {
        uint32_t   set = 0, binding = 0;
        SamplerPtr sampler;
    };
    enum class FrameAccessMode : uint8_t { READ, WRITE, READ_WRITE, END };
    // REFLECTED is valid only for Compute; Custom declares the descriptor kind explicitly.
    enum class FrameBufferBindingKind : uint8_t { REFLECTED, UNIFORM, STORAGE, END };
    enum class FrameImageBindingKind : uint8_t { REFLECTED, SAMPLED, STORAGE, INPUT_ATTACHMENT, END };

    struct FrameGroupBufferBinding {
        uint32_t               binding = 0;
        RasterBufferRange      range;
        FrameBufferBindingKind kind           = FrameBufferBindingKind::REFLECTED;
        ShaderResourceAccess   resourceAccess = ShaderResourceAccess::READ_WRITE;
        ShaderBufferKind       bufferKind     = ShaderBufferKind::RAW;
        uint32_t               elementStride  = 0;
    };
    struct FrameGroupImageBinding {
        uint32_t              binding = 0;
        GraphImageHandle      image;
        RasterImageView       view;
        FrameImageBindingKind kind = FrameImageBindingKind::REFLECTED;
    };
    struct FrameGroupSamplerBinding {
        uint32_t   binding = 0;
        SamplerPtr sampler;
    };
    struct FrameBindingGroupData {
        ShaderPtr                             layoutOwner;
        uint32_t                              set = 0;
        std::vector<FrameGroupBufferBinding>  buffers;
        std::vector<FrameGroupImageBinding>   images;
        std::vector<FrameGroupSamplerBinding> samplers;
    };
    class FrameBindingGroup final {
    public:
        explicit FrameBindingGroup(FrameBindingGroupData data) : data(Canonicalize(std::move(data)))
        {
        }
        const FrameBindingGroupData &GetData() const noexcept
        {
            return data;
        }

    private:
        static FrameBindingGroupData Canonicalize(FrameBindingGroupData);
        const FrameBindingGroupData  data;
    };
    struct FrameBufferBindingUse {
        uint32_t        binding = 0, dynamicOffset = 0;
        FrameAccessMode access = FrameAccessMode::READ;
    };
    struct FrameImageBindingUse {
        uint32_t        binding = 0;
        FrameAccessMode access  = FrameAccessMode::READ;
    };
    struct FrameBindingGroupUse {
        std::shared_ptr<const FrameBindingGroup> group;
        std::vector<FrameBufferBindingUse>       bufferUses;
        std::vector<FrameImageBindingUse>        imageUses;
    };
    using FrameBindingGroups = std::array<FrameBindingGroupUse, MAX_SHADER_SETS>;

    struct RasterDraw {
        ShaderPtr                          shader;
        BlendState                         blend;
        CmdDrawLinear                      command;
        Rect2D                             scissor{};
        std::vector<RasterVertexStream>    vertices;
        std::vector<RasterVertexAttribute> attributes;
        std::optional<RasterIndexedDraw>   indexed;
        std::optional<RasterIndirectDraw>  indirect;
        FrameBindingGroups                 groups;
        RasterDepthState                   depth;
        CullingModeFlags                   cullMode = CullModeFlagBits::NONE;
        std::vector<BlendState>            blendStates;
    };
    inline const BlendState &ResolveDrawBlendState(const RasterDraw &draw, uint32_t colorIndex) noexcept
    {
        return colorIndex < draw.blendStates.size() ? draw.blendStates[colorIndex] : draw.blend;
    }
    // One mip and one array layer; attachment views do not span subresources.
    struct RasterAttachmentView {
        uint32_t mip = 0, layer = 0;
        bool     operator==(const RasterAttachmentView &) const = default;
    };
    struct ResolvedRasterAttachmentView {
        ImageSubRange range;
        Extent2D      extent;
        uint32_t      subresource = 0;
    };
    enum class DepthResolveMode : uint8_t { UNDEFINED, MINIMUM, MAXIMUM, END };
    struct RasterDepthResolve {
        GraphImageHandle     image;
        RasterAttachmentView view;
        DepthResolveMode     mode = DepthResolveMode::UNDEFINED;
    };
    struct RasterDepthAttachment {
        GraphImageHandle                  image;
        LoadOp                            load  = LoadOp::CLEAR;
        StoreOp                           store = StoreOp::STORE;
        float                             clear = 1.f;
        RasterAttachmentView              view;
        std::optional<RasterDepthResolve> resolve;
        bool                              readOnly = false;
    };
    struct RasterColorResolve {
        GraphImageHandle     image;
        RasterAttachmentView view;
    };
    struct RasterColorAttachment {
        GraphImageHandle                  image;
        LoadOp                            load  = LoadOp::CLEAR;
        StoreOp                           store = StoreOp::STORE;
        ClearValue                        clear{0.f, 0.f, 0.f, 1.f};
        RasterAttachmentView              view;
        std::optional<RasterColorResolve> resolve;
        // Explicit shader SV_Target / Metal [[color(slot)]] index; UINT32_MAX uses dense array order.
        uint32_t                          slot = UINT32_MAX;
    };
    struct RasterInputAttachment {
        // Matches shader [[vk::input_attachment_index(slot)]] and Metal [[color(slot)]].
        uint32_t             slot = 0;
        GraphImageHandle     image;
        RasterAttachmentView view;
    };
    struct FrameRasterPass {
        // Default color + empty colors declares a depth-only pass; colors and legacy color are mutually exclusive.
        GraphImageHandle                   color;
        LoadOp                             load  = LoadOp::CLEAR;
        StoreOp                            store = StoreOp::STORE;
        ClearValue                         clear{0.f, 0.f, 0.f, 1.f};
        std::vector<RasterDraw>            draws;
        bool                               sideEffect = false;
        std::optional<RasterDepthAttachment> depth;
        RasterAttachmentView                 colorView;
        // Resolve preserves its result even when the multisampled color is discarded.
        std::optional<RasterColorResolve>  colorResolve;
        std::string                        profileLabel;
        std::vector<RasterColorAttachment> colors;
        // Pixel-local attachment reads; aliasing a writable color attachment expresses Fetch+Append (in-place RMW).
        std::vector<RasterInputAttachment> inputAttachments;
    };
    struct ResolvedRasterColors {
        std::array<RasterColorAttachment, MAX_COLOR_ATTACHMENTS> attachments{};
        uint32_t                                                 count = 0;
    };
    std::variant<FrameError, ResolvedRasterColors> ResolveColorAttachments(const FrameRasterPass &pass) noexcept;
    bool                                           HasColorLocalRead(const FrameRasterPass &pass) noexcept;
    struct ClearImagePass {
        GraphImageHandle image;
        ImageSubRange    range{0, 1, 0, 1};
        ClearValue       color{};
        float            depth      = 1.f;
        bool             sideEffect = false;
        std::string      profileLabel;
    };
    struct FrameBufferBinding {
        uint32_t               set = 0, binding = 0;
        RasterBufferRange      range;
        uint32_t               dynamicOffset  = 0;
        FrameAccessMode        access         = FrameAccessMode::READ;
        FrameBufferBindingKind kind           = FrameBufferBindingKind::REFLECTED;
        ShaderResourceAccess   resourceAccess = ShaderResourceAccess::READ_WRITE;
        ShaderBufferKind       bufferKind     = ShaderBufferKind::RAW;
        uint32_t               elementStride  = 0;
    };
    struct FrameImageBinding {
        uint32_t              set = 0, binding = 0;
        GraphImageHandle      image;
        RasterImageView       view;
        FrameAccessMode       access = FrameAccessMode::READ;
        FrameImageBindingKind kind   = FrameImageBindingKind::REFLECTED;
    };
    struct ComputeIndirectDispatch {
        RasterBufferRange arguments;
    };
    // Declarations retain their order; native bindings are identified by set/binding.
    struct FrameComputePass {
        ShaderPtr shader;
        // Direct dispatch dimensions must be nonzero to define declared write contents.
        std::variant<CmdDispatch, ComputeIndirectDispatch> dispatch = CmdDispatch{};
        FrameBindingGroups                                 groups;
        bool                                               sideEffect = false;
        std::string                                        profileLabel;
    };

    class FrameCustomPassEncoder;
    struct FrameCustomPassContext {
        CommandBuffer           &command;
        std::span<Image *const>  images;  // Same order as FrameCustomPass::images.
        std::span<Buffer *const> buffers; // Same order as FrameCustomPass::buffers.
    };
    class FrameCustomPassEncoder {
    public:
        virtual ~FrameCustomPassEncoder() = default;
        // Declared accesses are already synchronized; the callback must not issue barriers.
        // Finish all encoders before returning; command/context references must not escape the callback.
        virtual FrameOperationResult Encode(FrameCustomPassContext &) const noexcept = 0;
    };
    struct FrameCustomPass {
        std::string                                   name;
        std::shared_ptr<const FrameCustomPassEncoder> encoder;
        std::vector<FrameBufferBinding>               buffers;
        std::vector<FrameImageBinding>                images;
        bool                                          sideEffect = false;
        std::string                                   profileLabel;
    };
    using FrameGraphPass = std::variant<BufferCopyPass, BufferImageCopyPass, FrameRasterPass, FrameComputePass, FrameCustomPass, ClearImagePass>;

    struct FrameGraphData {
        std::vector<FrameGraphBuffer>  buffers;
        std::vector<FrameGraphImage>   images;
        std::vector<FrameGraphPass>    passes;
        std::vector<GraphBufferExport> exports;
        std::vector<GraphImageHandle>  imageExports;
        std::shared_ptr<const void>    payload;
    };

    // Immutable declarations and retained objects; buffer contents still obey external access/retirement rules.
    class FrozenFrameGraph final {
    public:
        FrozenFrameGraph(uint64_t id, FrameGraphData data) : id(id), data(std::move(data))
        {
        }
        uint64_t GetId() const noexcept
        {
            return id;
        }
        const FrameGraphData &GetData() const noexcept
        {
            return data;
        }

    private:
        const uint64_t       id;
        const FrameGraphData data;
    };

    struct FrameResourceLifetime {
        // Inclusive logical pass indices; exports extend through the graph-end sentinel.
        uint32_t first = UINT32_MAX, last = 0;
    };
    enum class FrameBufferUseKind : uint8_t { COPY_SOURCE, COPY_DESTINATION, VERTEX, INDEX, UNIFORM, STORAGE, INDIRECT, END };
    enum class FrameImageUseKind : uint8_t {
        COPY_SOURCE,
        COPY_DESTINATION,
        SAMPLED,
        STORAGE,
        COLOR_ATTACHMENT,
        DEPTH_ATTACHMENT,
        COLOR_RESOLVE,
        DEPTH_RESOLVE,
        INPUT_ATTACHMENT,
        END
    };
    struct FrameBufferUse {
        RasterBufferRange    range;
        FrameBufferUseKind   kind;
        FrameAccessMode      access = FrameAccessMode::READ;
        ShaderStageFlags     stages;
        ShaderResourceAccess resourceAccess = ShaderResourceAccess::READ_ONLY;
        ShaderBufferKind     bufferKind     = ShaderBufferKind::NONE;
        uint32_t             elementStride  = 0;
    };
    struct FrameImageUse {
        GraphImageHandle  image;
        ImageSubRange     range;
        FrameImageUseKind kind;
        FrameAccessMode   access = FrameAccessMode::READ;
        ShaderStageFlags  stages;
    };
    // Compile-local facts; Custom order and effective ranges come from the declaration traversal.
    struct FramePassResourceUses {
        std::vector<FrameBufferUse> buffers;
        std::vector<FrameImageUse>  images;
    };
    constexpr BufferUsageFlagBit FrameBufferUseUsage(FrameBufferUseKind kind) noexcept
    {
        switch (kind) {
        case FrameBufferUseKind::COPY_SOURCE: return BufferUsageFlagBit::TRANSFER_SRC;
        case FrameBufferUseKind::COPY_DESTINATION: return BufferUsageFlagBit::TRANSFER_DST;
        case FrameBufferUseKind::VERTEX: return BufferUsageFlagBit::VERTEX;
        case FrameBufferUseKind::INDEX: return BufferUsageFlagBit::INDEX;
        case FrameBufferUseKind::UNIFORM: return BufferUsageFlagBit::UNIFORM;
        case FrameBufferUseKind::STORAGE: return BufferUsageFlagBit::STORAGE;
        case FrameBufferUseKind::INDIRECT: return BufferUsageFlagBit::INDIRECT;
        case FrameBufferUseKind::END: break;
        }
        return BufferUsageFlagBit::NONE;
    }
    struct FrameGraphAnalysis {
        std::vector<uint32_t>              livePasses;
        std::vector<uint32_t>              usedBuffers;
        std::vector<uint32_t>              usedImages;
        std::vector<FrameResourceLifetime> bufferLifetimes;
        std::vector<FrameResourceLifetime> imageLifetimes;
        std::vector<FramePassResourceUses> passResourceUses;
        std::vector<ImageContentSnapshot>  finalImageContents;
    };
    using FrameGraphAnalysisResult = std::variant<FrameError, FrameGraphAnalysis>;

    // Effective byte ranges include dynamic offsets; storage descriptors expose exactly one mip.
    std::variant<FrameError, RasterBufferRange> ResolveFrameBufferRange(const FrameBufferBinding &, uint64_t bufferSize) noexcept;
    std::variant<FrameError, RasterImageView>
    ResolveFrameImageView(const FrameImageBinding &, const Image::Descriptor &, bool storage = false) noexcept;
    // Requires validated compute bindings; returns dynamic offsets in ascending binding order.
    std::vector<uint32_t> ResolveComputeDynamicOffsets(const FrameComputePass &, uint32_t set);

    constexpr uint32_t                                        MAX_BUFFER_INITIAL_RANGES = 256;
    std::variant<FrameError, std::vector<BufferContentRange>> ResolveInitializedBufferContents(const FrameGraphBuffer &) noexcept;

    constexpr uint32_t MAX_GRAPH_BUFFERS = 1024;
    constexpr uint32_t MAX_GRAPH_IMAGES  = 512;
    constexpr uint32_t MAX_GRAPH_PASSES  = 2048;
    constexpr uint32_t MAX_GRAPH_EXPORTS = 512;

    // Raw declarations and expanded accesses are charged before culling or content-range merging.
    constexpr uint32_t MAX_FRAME_RESOURCE_DECLARATIONS = 65536;
    constexpr uint32_t MAX_FRAME_ACCESS_WORK           = 65536;
    constexpr uint32_t MAX_FRAME_IMAGE_SUBRESOURCES    = 65536;
    constexpr uint32_t MAX_FRAME_IMAGE_COPY_RANGES     = 65536;
    constexpr uint32_t MAX_FRAME_IMAGE_INITIAL_RANGES  = 65536;
    struct ResolvedImageContents {
        // Texel addresses are layer-major, then mip-major; spans are sorted and merged.
        std::vector<uint64_t>         subresourceOffsets;
        std::vector<ImageContentSpan> ranges;
        uint32_t                      expandedRanges = 0;
    };
    std::variant<FrameError, ResolvedImageContents> ResolveInitializedImageContents(const FrameGraphImage &,
                                                                                    uint32_t rangeBudget = MAX_FRAME_IMAGE_INITIAL_RANGES) noexcept;

    // Declaration order is semantic order; this helper does not choose native barriers or encode units.
    FrameGraphAnalysisResult AnalyzeFrameGraph(const FrozenFrameGraph &graph) noexcept;

    std::variant<FrameError, ResolvedRasterAttachmentView> ResolveRasterAttachmentView(const RasterAttachmentView &,
                                                                                       const Image::Descriptor &) noexcept;
    std::variant<FrameError, RasterImageView>              ResolveRasterImageView(const RasterImageView &, const Image::Descriptor &) noexcept;
    bool                                                   IsRasterResourceSupported(const ShaderResource &) noexcept;
    std::optional<FrameError>                              ValidateRasterBindings(const RasterDraw &, const ShaderReflection &) noexcept;
    bool                                                   RasterPipelineLess(const RasterDraw &, const RasterDraw &) noexcept;
    PipelineState                                          RasterPipelineState(const RasterDraw &, uint32_t colorAttachmentCount = 1);

} // namespace sky::aurora
