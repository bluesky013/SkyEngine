//
// Created on 2026/10/15.
//

#pragma once

#include <common/FrameTransientPool.h>

#include <D3D12PipelineState.h>
#include <aurora/rdg/FrozenFrameGraph.h>
#include <common/FrameContext.h>
#include <optional>
#include <variant>

namespace sky::aurora {
    class D3D12Device;
    class D3D12DeviceFrameContext;
    class D3D12CommandBuffer;
    struct D3D12Functions;
    struct D3D12GraphDraw {
        CounterPtr<D3D12GraphicsPipeline>     pipeline;
        CmdDrawLinear                         command;
        D3D12_RECT                            scissor;
        std::vector<D3D12_VERTEX_BUFFER_VIEW> vertices;
        D3D12_INDEX_BUFFER_VIEW               index{};
        CmdDrawIndexed                        indexed;
        ID3D12Resource                       *indirect = nullptr;
        ComPtr<ID3D12CommandSignature>        indirectSignature;
        uint64_t                              indirectOffset    = 0;
        uint32_t                              indirectDrawCount = 0;
        struct DescriptorTable {
            uint32_t                    root;
            D3D12_GPU_DESCRIPTOR_HANDLE descriptor;
        };
        struct UniformAddress {
            uint32_t                  root;
            D3D12_GPU_VIRTUAL_ADDRESS address;
        };
        std::vector<DescriptorTable> tables;
        std::vector<UniformAddress>  uniforms;
    };
    struct D3D12RasterScope {
        uint32_t                                                       targetCount = 0;
        std::array<D3D12_CPU_DESCRIPTOR_HANDLE, MAX_COLOR_ATTACHMENTS> targets{};
        std::array<LoadOp, MAX_COLOR_ATTACHMENTS>                      loads{};
        std::array<ClearValue, MAX_COLOR_ATTACHMENTS>                  clears{};
        D3D12_VIEWPORT                                                 viewport{};
        std::vector<D3D12GraphDraw>                                    draws;
        D3D12_CPU_DESCRIPTOR_HANDLE                                    depth{};
        LoadOp                                                         depthLoad     = LoadOp::DONT_CARE;
        float                                                          depthClear    = 1.f;
        bool                                                           depthReadOnly = false;
    };
    struct D3D12ClearSubresource {
        D3D12_CPU_DESCRIPTOR_HANDLE handle{};
        bool                        isDepth = false;
        ClearValue                  color{};
        float                       depth = 1.f;
    };
    struct D3D12ClearStep {
        std::vector<D3D12ClearSubresource> clears;
    };
    struct D3D12BufferCopyStep {
        ID3D12Resource *source       = nullptr;
        ID3D12Resource *destination  = nullptr;
        uint64_t        sourceOffset = 0, destinationOffset = 0, size = 0;
    };
    struct D3D12ImageCopyStep {
        ID3D12Resource                    *buffer = nullptr;
        ID3D12Resource                    *image  = nullptr;
        CounterPtr<Buffer>                 scratch;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        uint64_t                           bufferOffset   = 0;
        uint64_t                           rowBytes       = 0;
        uint64_t                           bufferRowPitch = 0;
        D3D12_BOX                          imageBox{};
        uint32_t                           rows        = 0;
        uint32_t                           subresource = 0;
        bool                               upload      = false;
        bool                               direct      = false;
    };
    struct D3D12ColorResolveStep {
        ID3D12Resource *source = nullptr, *destination = nullptr;
        uint32_t        sourceSubresource = 0, destinationSubresource = 0;
        DXGI_FORMAT     format = DXGI_FORMAT_UNKNOWN;
    };
    struct D3D12RasterFragment {
        uint32_t scope = 0, firstDraw = 0, drawCount = 0;
    };
    struct D3D12DepthResolveStep : D3D12ColorResolveStep {
        D3D12_RESOLVE_MODE mode = D3D12_RESOLVE_MODE_MIN;
    };
    struct D3D12DescriptorTable {
        uint32_t                    root;
        D3D12_GPU_DESCRIPTOR_HANDLE descriptor;
    };
    struct D3D12UniformAddress {
        uint32_t                  root;
        D3D12_GPU_VIRTUAL_ADDRESS address;
        ShaderNativeCategory      category = ShaderNativeCategory::CBV;
    };
    struct D3D12ComputeStep {
        CounterPtr<D3D12ComputePipeline>  pipeline;
        std::vector<D3D12DescriptorTable> tables;
        std::vector<D3D12UniformAddress>  uniforms;
        uint32_t                          groupsX = 1, groupsY = 1, groupsZ = 1;
        ID3D12Resource                   *indirect = nullptr;
        ComPtr<ID3D12CommandSignature>    indirectSignature;
        uint64_t                          indirectOffset = 0;
    };
    struct D3D12CustomStep {
        std::shared_ptr<const FrameCustomPassEncoder> encoder;
        std::vector<Image *>                          images;
        std::vector<Buffer *>                         buffers;
    };
    struct D3D12EncodeTask {
        uint32_t                            logicalPass = 0;
        bool                                profileCopy = false;
        bool                                profileEnd  = false;
        std::vector<D3D12_RESOURCE_BARRIER> beforeAliasing;
        std::vector<D3D12_RESOURCE_BARRIER> before;
        std::variant<std::monostate,
                     D3D12BufferCopyStep,
                     D3D12ImageCopyStep,
                     D3D12ClearStep,
                     D3D12RasterFragment,
                     D3D12ColorResolveStep,
                     D3D12DepthResolveStep,
                     D3D12ComputeStep,
                     D3D12CustomStep>
                                            operation;
        std::vector<D3D12_RESOURCE_BARRIER> after;
        std::vector<D3D12_RESOURCE_BARRIER> initializeImages;
    };
    struct D3D12RecordBatch {
        uint32_t firstTask       = 0;
        uint32_t taskCount       = 0;
        bool     coordinatorOnly = false;
    };
    class D3D12FrameEncoder final {
    public:
        void EncodeParallelBatch(const D3D12Functions &,
                                 ID3D12GraphicsCommandList *,
                                 ID3D12GraphicsCommandList1 *,
                                 const D3D12RecordBatch &) const noexcept;
        std::optional<FrameError> EncodeCoordinatorBatch(const D3D12Functions &,
                                                         D3D12CommandBuffer &,
                                                         ID3D12GraphicsCommandList *,
                                                         ID3D12GraphicsCommandList1 *,
                                                         const D3D12RecordBatch &) const noexcept;
        std::optional<FrameError> EncodeSerial(const D3D12Functions &,
                                               D3D12CommandBuffer &,
                                               ID3D12GraphicsCommandList *,
                                               ID3D12GraphicsCommandList1 *) const noexcept;
        bool                          requiresDepthResolve = false;
        ID3D12QueryHeap              *profileHeap          = nullptr;
        ID3D12Resource               *profileReadback      = nullptr;
        std::vector<uint32_t>         profilePasses;
        std::vector<D3D12EncodeTask>  tasks;
        std::vector<D3D12RecordBatch> batches;
        std::vector<D3D12RasterScope> scopes;
        ComPtr<ID3D12DescriptorHeap>  renderTargets;
        ComPtr<ID3D12DescriptorHeap>  depthTargets;
        ComPtr<ID3D12DescriptorHeap>  resources;
        ComPtr<ID3D12DescriptorHeap>  samplers;
    };
    class D3D12CompiledFrame final : public BackendCompiledFrame {
    public:
        CompiledFrameIdentity GetIdentity() const noexcept override
        {
            return reservation.identity;
        }
        FrameResourceBindings                   resources;
        FramePlanLease                          reservation;
        std::shared_ptr<const FrozenFrameGraph> graph;
        std::vector<uint32_t>                   livePasses;
        std::vector<ImageContentSnapshot>       finalImageContents;
        std::unique_ptr<D3D12FrameEncoder>      encoder;
        bool                                    coordinatorOnly = false;
        uint32_t                                elidedStoreOps  = 0;
    };
    using D3D12CompileResult = std::variant<FrameError, FrameNoWork, std::unique_ptr<D3D12CompiledFrame>>;
    class D3D12FrameCompiler final {
    public:
        D3D12FrameCompiler(D3D12Device &device, D3D12DeviceFrameContext &context, DeviceFrameLease lease)
            : device(device), context(context), lease(lease)
        {
        }
        D3D12CompileResult Compile(std::shared_ptr<const FrozenFrameGraph>);

    private:
        D3D12Device             &device;
        D3D12DeviceFrameContext &context;
        DeviceFrameLease         lease;
    };
} // namespace sky::aurora
