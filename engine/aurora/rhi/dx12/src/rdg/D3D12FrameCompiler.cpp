//
// Created on 2026/10/15.
//

#include "D3D12FrameCompiler.h"

#include <aurora/rdg/FrameBindingLookup.h>
#include <aurora/rdg/FrameBindings.h>

#include <D3D12CommandPool.h>
#include <D3D12Conversion.h>
#include <D3D12Device.h>
#include <D3D12Sampler.h>
#include <algorithm>
#include <limits>
#include <map>
#include <rdg/D3D12DeviceFrameContext.h>

namespace sky::aurora {
    static_assert(sizeof(CmdDrawLinear) == sizeof(D3D12_DRAW_ARGUMENTS));
    static_assert(sizeof(CmdDrawIndexed) == sizeof(D3D12_DRAW_INDEXED_ARGUMENTS));
    static_assert(sizeof(CmdDispatch) == sizeof(D3D12_DISPATCH_ARGUMENTS));
    namespace {
        D3D12_RESOURCE_BARRIER Transition(ID3D12Resource       *resource,
                                          D3D12_RESOURCE_STATES before,
                                          D3D12_RESOURCE_STATES after,
                                          uint32_t              subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
        {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type       = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition = {resource, subresource, before, after};
            return barrier;
        }
        D3D12_RESOURCE_STATES BufferState(CopyBufferState state)
        {
            switch (state) {
            case CopyBufferState::HOST_WRITE: return D3D12_RESOURCE_STATE_GENERIC_READ;
            case CopyBufferState::COPY_SOURCE: return D3D12_RESOURCE_STATE_COPY_SOURCE;
            case CopyBufferState::RASTER_READ:
                return D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER |
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            case CopyBufferState::SHADER_READ:
                return D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            case CopyBufferState::UNORDERED_ACCESS: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            case CopyBufferState::HOST_READ:
            case CopyBufferState::COPY_DESTINATION: return D3D12_RESOURCE_STATE_COPY_DEST;
            default: return D3D12_RESOURCE_STATE_COMMON;
            }
        }
        D3D12_RESOURCE_STATES ImageState(ImageLayout state)
        {
            switch (state) {
            case ImageLayout::SHADER_READ_ONLY: return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            case ImageLayout::COLOR_ATTACHMENT: return D3D12_RESOURCE_STATE_RENDER_TARGET;
            case ImageLayout::DEPTH_STENCIL_ATTACHMENT: return D3D12_RESOURCE_STATE_DEPTH_WRITE;
            case ImageLayout::TRANSFER_SRC: return D3D12_RESOURCE_STATE_COPY_SOURCE;
            case ImageLayout::TRANSFER_DST: return D3D12_RESOURCE_STATE_COPY_DEST;
            default: return D3D12_RESOURCE_STATE_COMMON;
            }
        }
        bool SupportedBoundary(const FrameGraphBuffer &buffer, D3D12_HEAP_TYPE heap)
        {
            auto supported = [heap](CopyBufferState state) {
                if (heap == D3D12_HEAP_TYPE_UPLOAD)
                    return state == CopyBufferState::HOST_WRITE || state == CopyBufferState::COPY_SOURCE;
                if (heap == D3D12_HEAP_TYPE_READBACK)
                    return state == CopyBufferState::HOST_READ || state == CopyBufferState::COPY_DESTINATION;
                return state == CopyBufferState::COMMON || state == CopyBufferState::RASTER_READ || state == CopyBufferState::SHADER_READ ||
                       state == CopyBufferState::UNORDERED_ACCESS;
            };
            return supported(buffer.initial) && supported(buffer.final);
        }
        bool SupportedImageBoundary(ImageLayout layout)
        {
            return layout == ImageLayout::SHADER_READ_ONLY || layout == ImageLayout::GENERAL || layout == ImageLayout::UNDEFINED ||
                   layout == ImageLayout::COLOR_ATTACHMENT || layout == ImageLayout::TRANSFER_SRC || layout == ImageLayout::TRANSFER_DST ||
                   layout == ImageLayout::DEPTH_STENCIL_ATTACHMENT || layout == ImageLayout::PRESENT;
        }
        FrameError CompileError(HRESULT result)
        {
            return {FrameErrorCode::COMPILE_FAILED, {}, D3D12Error(result)};
        }
        struct D3D12ResolvedBindings {
            std::vector<D3D12DescriptorTable> tables;
            std::vector<D3D12UniformAddress>  uniforms;
        };
        using D3D12BindingCache = std::map<const FrameBindingGroup *, std::vector<D3D12DescriptorTable>, FrameBindingGroupLess>;
        std::variant<FrameError, D3D12ResolvedBindings> ResolveD3D12Bindings(D3D12Device                  &device,
                                                                             D3D12DeviceFrameContext      &context,
                                                                             const DeviceFrameLease       &lease,
                                                                             D3D12Shader                  *shader,
                                                                             const FrameBindingGroups     &groups,
                                                                             std::span<D3D12Buffer *const> buffers,
                                                                             std::span<D3D12Image *const>  images,
                                                                             D3D12FrameEncoder            &encoder,
                                                                             D3D12BindingCache            &cache)
        {
            FrameComputePass proxy;
            proxy.groups                                                = groups;
            const auto                                     passBindings = ResolveComputeBindings(proxy);
            const FrameBindingLookup<FrameBufferBinding>   buffersLookup(passBindings.buffers);
            const FrameBindingLookup<FrameImageBinding>    imagesLookup(passBindings.images);
            const FrameBindingLookup<RasterSamplerBinding> samplersLookup(passBindings.samplers);
            const auto                                    *root = shader->GetRootSignature();
            if (!root)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Shader root signature is missing"};
            D3D12ResolvedBindings result;
            for (uint32_t set = 0; set < MAX_SHADER_SETS; ++set) {
                if (!groups[set].group)
                    continue;
                const auto [cached, materialize] = cache.try_emplace(groups[set].group.get());
                auto      &snapshot              = cached->second;
                const auto count =
                    std::count_if(shader->GetReflection().resources.begin(), shader->GetReflection().resources.end(), [&](const auto &r) {
                        return r.set == set && r.type != ShaderResourceType::SAMPLER && r.type != ShaderResourceType::UNIFORM_BUFFER_DYNAMIC &&
                               r.type != ShaderResourceType::STORAGE_BUFFER_DYNAMIC;
                    });
                const auto samplerCount = static_cast<uint32_t>(
                    std::count_if(passBindings.samplers.begin(), passBindings.samplers.end(), [&](const auto &b) { return b.set == set; }));
                D3D12_CPU_DESCRIPTOR_HANDLE descriptor{};
                if (materialize && count) {
                    auto allocated = context.AllocateDescriptors(lease, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, static_cast<uint32_t>(count));
                    if (auto *error = std::get_if<FrameError>(&allocated))
                        return std::move(*error);
                    auto &range       = std::get<D3D12FrameDescriptors>(allocated);
                    encoder.resources = range.heap;
                    descriptor        = range.cpu;
                    for (const auto &table : root->GetDescriptorTables(set)) {
                        if (table.sampler == false)
                            snapshot.push_back({table.root, range.gpu});
                    }
                }
                D3D12_CPU_DESCRIPTOR_HANDLE samplerDescriptor{};
                if (materialize && samplerCount) {
                    auto allocated = context.AllocateDescriptors(lease, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, samplerCount);
                    if (auto *error = std::get_if<FrameError>(&allocated))
                        return std::move(*error);
                    auto &range       = std::get<D3D12FrameDescriptors>(allocated);
                    encoder.samplers  = range.heap;
                    samplerDescriptor = range.cpu;
                    for (const auto &table : root->GetDescriptorTables(set)) {
                        if (table.sampler == true)
                            snapshot.push_back({table.root, range.gpu});
                    }
                }
                for (const auto &resource : shader->GetReflection().resources) {
                    if (resource.set != set)
                        continue;

                    if (resource.type == ShaderResourceType::SAMPLER) {
                        if (!materialize)
                            continue;
                        const auto *binding = samplersLookup.Find(set, resource.binding);
                        if (!binding || binding->sampler->GetDevice() != &device)
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid compute sampler"};
                        const auto &desc = static_cast<const D3D12Sampler *>(binding->sampler.Get())->GetNativeDesc();
                        device.GetNativeHandle()->CreateSampler(&desc, samplerDescriptor);
                        samplerDescriptor.ptr += device.GetNativeHandle()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
                        continue;
                    }
                    if (resource.type == ShaderResourceType::SAMPLED_IMAGE || resource.type == ShaderResourceType::STORAGE_IMAGE) {
                        if (!materialize)
                            continue;
                        const auto *binding = imagesLookup.Find(set, resource.binding);
                        if (!binding)
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing compute image binding"};
                        auto      *image = images[binding->image.index];
                        const auto resolved =
                            ResolveFrameImageView(*binding, image->GetDescriptor(), resource.type == ShaderResourceType::STORAGE_IMAGE);
                        if (const auto *error = std::get_if<FrameError>(&resolved))
                            return *error;
                        const auto &view = std::get<RasterImageView>(resolved);
                        const auto  mips = view.mipCount;
                        if (resource.type == ShaderResourceType::SAMPLED_IMAGE) {
                            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
                            srv.Format =
                                image->GetPixelFormat() == PixelFormat::D32 ? DXGI_FORMAT_R32_FLOAT : FromPixelFormat(image->GetPixelFormat());
                            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                            if (view.type == ImageViewType::VIEW_2D_ARRAY) {
                                srv.ViewDimension                  = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
                                srv.Texture2DArray.MostDetailedMip = view.baseMip;
                                srv.Texture2DArray.MipLevels       = mips;
                                srv.Texture2DArray.FirstArraySlice = view.baseLayer;
                                srv.Texture2DArray.ArraySize       = view.layerCount;
                            } else {
                                srv.ViewDimension             = D3D12_SRV_DIMENSION_TEXTURE2D;
                                srv.Texture2D.MostDetailedMip = view.baseMip;
                                srv.Texture2D.MipLevels       = mips;
                            }
                            device.GetNativeHandle()->CreateShaderResourceView(image->GetNativeHandle(), &srv, descriptor);
                        } else {
                            D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
                            uav.Format = FromPixelFormat(image->GetPixelFormat());
                            if (view.type == ImageViewType::VIEW_2D_ARRAY) {
                                uav.ViewDimension                  = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
                                uav.Texture2DArray.MipSlice        = view.baseMip;
                                uav.Texture2DArray.FirstArraySlice = view.baseLayer;
                                uav.Texture2DArray.ArraySize       = view.layerCount;
                            } else {
                                uav.ViewDimension      = D3D12_UAV_DIMENSION_TEXTURE2D;
                                uav.Texture2D.MipSlice = view.baseMip;
                            }
                            device.GetNativeHandle()->CreateUnorderedAccessView(image->GetNativeHandle(), nullptr, &uav, descriptor);
                        }
                        descriptor.ptr += device.GetNativeHandle()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                        continue;
                    }
                    const auto *binding = buffersLookup.Find(set, resource.binding);
                    if (!binding)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing compute buffer binding"};
                    auto *buffer = buffers[binding->range.buffer.index];
                    if (resource.type == ShaderResourceType::UNIFORM_BUFFER || resource.type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC) {
                        const auto resolved = ResolveFrameBufferRange(*binding, buffer->GetSize());
                        if (const auto *error = std::get_if<FrameError>(&resolved))
                            return *error;
                        const auto offset = std::get<RasterBufferRange>(resolved).offset;
                        const auto padded = (binding->range.size + 255) & ~uint64_t{255};
                        if (!buffer->GetDescriptor().usage.TestBit(BufferUsageFlagBit::UNIFORM) ||
                            buffer->GetDescriptor().memory == MemoryType::GPU_TO_CPU || binding->range.offset % 256 || binding->dynamicOffset % 256 ||
                            binding->range.size > 65536 || padded > buffer->GetSize() - offset)
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid compute UBO usage/alignment/range/heap"};
                        const auto address = buffer->GetNativeHandle()->GetGPUVirtualAddress() + offset;
                        if (resource.type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC) {
                            bool mapped = false;
                            for (const auto &mapping : root->GetDynamicBindings(set)) {
                                if (mapping.binding != resource.binding)
                                    continue;
                                if (mapping.category != ShaderNativeCategory::CBV)
                                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid compute root CBV category"};
                                result.uniforms.push_back({mapping.root, address, mapping.category});
                                mapped = true;
                            }
                            if (!mapped)
                                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing compute root CBV"};
                        } else if (materialize) {
                            const D3D12_CONSTANT_BUFFER_VIEW_DESC cbv{address, static_cast<UINT>(padded)};
                            device.GetNativeHandle()->CreateConstantBufferView(&cbv, descriptor);
                            descriptor.ptr += device.GetNativeHandle()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                        }
                    } else {
                        if (resource.type != ShaderResourceType::STORAGE_BUFFER && resource.type != ShaderResourceType::STORAGE_BUFFER_DYNAMIC)
                            return FrameError{FrameErrorCode::UNSUPPORTED, "Unsupported compute buffer resource"};
                        if (resource.access == ShaderResourceAccess::READ_ONLY && binding->access != FrameAccessMode::READ)
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Read-only storage buffer requires read access"};
                        const auto resolved = ResolveFrameBufferRange(*binding, buffer->GetSize());
                        if (const auto *error = std::get_if<FrameError>(&resolved))
                            return *error;
                        const auto &range = std::get<RasterBufferRange>(resolved);
                        if (const auto error = buffer->CheckStorageRange(resource, range.offset, range.size))
                            return *error;
                        if (resource.type == ShaderResourceType::STORAGE_BUFFER_DYNAMIC) {
                            bool mapped = false;
                            for (const auto &mapping : root->GetDynamicBindings(set)) {
                                if (mapping.binding != resource.binding)
                                    continue;
                                const auto expected =
                                    resource.access == ShaderResourceAccess::READ_ONLY ? ShaderNativeCategory::SRV : ShaderNativeCategory::UAV;
                                if (mapping.category != expected)
                                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid compute root storage category"};
                                result.uniforms.push_back(
                                    {mapping.root, buffer->GetNativeHandle()->GetGPUVirtualAddress() + range.offset, mapping.category});
                                mapped = true;
                            }
                            if (!mapped)
                                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Missing compute root storage binding"};
                        } else if (materialize) {
                            if (const auto error = buffer->CreateStorageView(descriptor, resource, range.offset, range.size))
                                return *error;
                            descriptor.ptr += device.GetNativeHandle()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                        }
                    }
                }
                result.tables.insert(result.tables.end(), snapshot.begin(), snapshot.end());
            }
            return result;
        }
        std::variant<FrameError, D3D12ComputeStep> ResolveCompute(D3D12Device                  &device,
                                                                  D3D12DeviceFrameContext      &context,
                                                                  const DeviceFrameLease       &lease,
                                                                  const FrameComputePass       &pass,
                                                                  std::span<D3D12Buffer *const> buffers,
                                                                  std::span<D3D12Image *const>  images,
                                                                  D3D12FrameEncoder            &encoder,
                                                                  D3D12BindingCache            &cache)
        {
            const auto *direct = std::get_if<CmdDispatch>(&pass.dispatch);
            if (direct &&
                (direct->x > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION || direct->y > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION ||
                 direct->z > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Compute dispatch exceeds device limits"};
            if (!pass.shader || pass.shader->GetDevice() != &device)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Compute shader belongs to another device"};
            auto *shader = static_cast<D3D12Shader *>(pass.shader.Get());
            if (shader->IsGraphics())
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Compute pass requires a compute-only shader"};
            D3D12ComputeStep step;
            if (direct) {
                step.groupsX = direct->x;
                step.groupsY = direct->y;
                step.groupsZ = direct->z;
            } else {
                const auto &arguments = std::get<ComputeIndirectDispatch>(pass.dispatch).arguments;
                step.indirect         = buffers[arguments.buffer.index]->GetNativeHandle();
                step.indirectOffset   = arguments.offset;
                auto signature        = device.GetIndirectSignature(IndirectCommandKind::DISPATCH, sizeof(D3D12_DISPATCH_ARGUMENTS));
                if (const auto *error = std::get_if<FrameError>(&signature))
                    return *error;
                step.indirectSignature = std::get<ComPtr<ID3D12CommandSignature>>(std::move(signature));
            }
            auto pipeline = device.GetFrameComputePipelineCache().Acquire(
                FrameComputePipelineKey{pass.shader, lease.context.deviceEpoch}, [&]() -> std::variant<FrameError, CounterPtr<ComputePipeline>> {
                    CounterPtr<D3D12ComputePipeline> created(new D3D12ComputePipeline(device));
                    if (!created->Init(ComputePipeline::Descriptor{shader})) {
                        if (FAILED(created->GetCreateResult()))
                            return CompileError(created->GetCreateResult());
                        return FrameError{FrameErrorCode::COMPILE_FAILED, "Compute pipeline creation failed"};
                    }
                    return CounterPtr<ComputePipeline>(created.Get());
                });
            if (const auto *error = std::get_if<FrameError>(&pipeline))
                return *error;
            step.pipeline.Reset(static_cast<D3D12ComputePipeline *>(std::get<CounterPtr<ComputePipeline>>(pipeline).Get()));
            auto bindings = ResolveD3D12Bindings(device, context, lease, shader, pass.groups, buffers, images, encoder, cache);
            if (const auto *error = std::get_if<FrameError>(&bindings))
                return *error;
            auto resolved = std::get<D3D12ResolvedBindings>(std::move(bindings));
            step.tables   = std::move(resolved.tables);
            step.uniforms = std::move(resolved.uniforms);
            return step;
        }
    } // namespace

    namespace {
        class D3D12CompileState final {
        public:
            D3D12CompileState(D3D12Device              &device,
                              D3D12DeviceFrameContext  &context,
                              const DeviceFrameLease   &lease,
                              const FrameGraphData     &data,
                              const FrameGraphAnalysis &analysis)
                : device(device), context(context), lease(lease), data(data), analysis(analysis)
            {
            }
            D3D12CompileResult Compile(std::shared_ptr<const FrozenFrameGraph> graph)
            {
                if (auto error = ValidateCapabilities())
                    return std::move(*error);
                if (auto error = PrepareResources())
                    return std::move(*error);
                for (auto index : analysis.livePasses) {
                    auto error = std::visit([&](const auto &pass) { return CompilePass(index, pass); }, data.passes[index]);
                    if (error)
                        return std::move(*error);
                }
                return Finish(std::move(graph));
            }

        private:
            std::optional<FrameError> ValidateCapabilities()
            {
                if (auto error =
                        ValidateFrameFormatFeatures(data, analysis, [&](PixelFormat format) { return device.GetFormatFeatureFlags(format); }))
                    return error;
                depthResolve = std::any_of(analysis.livePasses.begin(), analysis.livePasses.end(), [&](auto index) {
                    const auto *raster = std::get_if<FrameRasterPass>(&data.passes[index]);
                    return raster && raster->depth && raster->depth->resolve;
                });
                if (depthResolve) {
                    const auto                       &fn = device.GetFunctions();
                    D3D12_FEATURE_DATA_D3D12_OPTIONS2 options{};
                    auto                              status = fn.options2(device.GetNativeHandle(), &options);
                    if (status == E_INVALIDARG)
                        return FrameError{FrameErrorCode::UNSUPPORTED, "Depth resolve capability query is unavailable"};
                    if (FAILED(status))
                        return CompileError(status);
                    if (options.ProgrammableSamplePositionsTier < D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_1)
                        return FrameError{FrameErrorCode::UNSUPPORTED, "Native depth resolve is unavailable"};
                    ComPtr<ID3D12CommandAllocator> allocator;
                    status = fn.createAllocator(device.GetNativeHandle(), D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.GetAddressOf());
                    if (FAILED(status))
                        return CompileError(status);
                    ComPtr<ID3D12GraphicsCommandList1> command;
                    status = fn.createList1(device.GetNativeHandle(), D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), command.GetAddressOf());
                    if (status == E_NOINTERFACE)
                        return FrameError{FrameErrorCode::UNSUPPORTED, "Command list depth resolve is unavailable"};
                    if (FAILED(status))
                        return CompileError(status);
                    status = fn.closeList(command.Get());
                    if (FAILED(status))
                        return CompileError(status);
                }
                for (auto index : analysis.usedImages) {
                    const auto &desc = data.images[index].descriptor;
                    if (desc.format == PixelFormat::RGBA16_SFLOAT || desc.format == PixelFormat::RGBA32_SFLOAT ||
                        desc.format == PixelFormat::R32_SFLOAT) {
                        const auto features = device.GetFormatFeatureFlags(desc.format);
                        if ((desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET) && !features.TestBit(PixelFormatFeatureFlagBit::COLOR)) ||
                            (desc.usage.TestBit(ImageUsageFlagBit::SAMPLED) && !features.TestBit(PixelFormatFeatureFlagBit::SAMPLE)))
                            return FrameError{FrameErrorCode::UNSUPPORTED, "Float color render/sample usage is unavailable"};
                    }
                    if (desc.format == PixelFormat::D32 && desc.usage.TestBit(ImageUsageFlagBit::SAMPLED) &&
                        !device.GetFormatFeatureFlags(PixelFormat::R32_SFLOAT).TestBit(PixelFormatFeatureFlagBit::SAMPLE))
                        return FrameError{FrameErrorCode::UNSUPPORTED, "D32 float sampling is unavailable"};
                    if (desc.samples == SampleCount::X1)
                        continue;
                    D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS quality{FromPixelFormat(desc.format), static_cast<UINT>(desc.samples),
                                                                          D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE, 0};
                    const auto status = device.GetFunctions().multisampleQuality(device.GetNativeHandle(), &quality);
                    if (FAILED(status))
                        return CompileError(status);
                    if (!quality.NumQualityLevels)
                        return FrameError{FrameErrorCode::UNSUPPORTED, "MSAA sample count is unavailable"};
                }

                return {};
            }
            std::optional<FrameError> PrepareResources()
            {
                auto allocated = device.GetTransientPool().Acquire(data, analysis, lease.context.deviceEpoch);
                if (auto *error = std::get_if<FrameError>(&allocated))
                    return std::move(*error);
                plan->resources               = std::move(std::get<FrameResourceBindings>(allocated));
                plan->livePasses              = analysis.livePasses;
                plan->finalImageContents      = analysis.finalImageContents;
                plan->coordinatorOnly         = std::any_of(analysis.livePasses.begin(), analysis.livePasses.end(), [&](uint32_t index) {
                    return std::holds_alternative<FrameComputePass>(data.passes[index]) ||
                           std::holds_alternative<FrameCustomPass>(data.passes[index]);
                });
                plan->encoder                 = std::make_unique<D3D12FrameEncoder>();
                encoder                       = plan->encoder.get();
                encoder->requiresDepthResolve = depthResolve;
                buffers.resize(data.buffers.size());
                images.resize(data.images.size());
                heaps.resize(data.buffers.size());
                bufferStates.resize(data.buffers.size());
                imageStates.resize(data.images.size());
                imageReady.resize(data.images.size());
                for (auto i : analysis.usedBuffers) {
                    const auto &input = data.buffers[i];
                    if (!plan->resources.buffers[i] || plan->resources.buffers[i]->GetDevice() != &device)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                    auto *buffer = static_cast<D3D12Buffer *>(plan->resources.buffers[i].Get());
                    if (buffer->GetSize() != input.size)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                    heaps[i] = FromMemoryType(buffer->GetDescriptor().memory);
                    if (!SupportedBoundary(input, heaps[i]))
                        return FrameError{FrameErrorCode::UNSUPPORTED};
                    buffers[i]      = buffer;
                    bufferStates[i] = BufferState(input.initial);
                }
                uint32_t targets = 0, depthTargets = 0;
                for (auto index : analysis.livePasses)
                    if (const auto *raster = std::get_if<FrameRasterPass>(&data.passes[index])) {
                        ++targets;
                        if (raster->depth)
                            ++depthTargets;
                    }

                if (targets) {
                    auto allocation = context.AllocateDescriptors(lease, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, targets);
                    if (auto *error = std::get_if<FrameError>(&allocation))
                        return std::move(*error);
                    auto &range            = std::get<D3D12FrameDescriptors>(allocation);
                    encoder->renderTargets = std::move(range.heap);
                    firstTarget            = range.cpu;
                }

                if (depthTargets) {
                    auto allocation = context.AllocateDescriptors(lease, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, depthTargets);
                    if (auto *error = std::get_if<FrameError>(&allocation))
                        return std::move(*error);
                    auto &range           = std::get<D3D12FrameDescriptors>(allocation);
                    encoder->depthTargets = std::move(range.heap);
                    nextDepth             = range.cpu;
                }
                for (auto i : analysis.usedImages) {
                    const auto &input = data.images[i];
                    if (!plan->resources.images[i] || plan->resources.images[i]->GetDevice() != &device)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                    auto       *image = static_cast<D3D12Image *>(plan->resources.images[i].Get());
                    const auto &a     = input.descriptor;
                    const auto &b     = image->GetDescriptor();
                    if (!IsSameImageStorage(a, b))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                    const auto native = image->GetNativeHandle()->GetDesc();
                    if (native.MipLevels != b.mipLevels || native.DepthOrArraySize != b.arrayLayers)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Native image subresources do not match the declaration"};
                    if (b.memory != MemoryType::GPU_ONLY || b.usage.TestBit(ImageUsageFlagBit::TRANSIENT))
                        return FrameError{FrameErrorCode::UNSUPPORTED};
                    auto validUsage = [&](ImageLayout state) {
                        return state == ImageLayout::SHADER_READ_ONLY           ? b.usage.TestBit(ImageUsageFlagBit::SAMPLED)
                               : state == ImageLayout::COLOR_ATTACHMENT         ? b.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET)
                               : state == ImageLayout::DEPTH_STENCIL_ATTACHMENT ? b.usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL)
                               : state == ImageLayout::TRANSFER_SRC             ? b.usage.TestBit(ImageUsageFlagBit::TRANSFER_SRC)
                               : state == ImageLayout::TRANSFER_DST             ? b.usage.TestBit(ImageUsageFlagBit::TRANSFER_DST)
                                                                                : true;
                    };
                    const auto count = b.mipLevels * b.arrayLayers;
                    for (uint32_t subresource = 0; subresource < count; ++subresource) {
                        if (!SupportedImageBoundary(input.initial.At(subresource)) || !SupportedImageBoundary(input.final.At(subresource)))
                            return FrameError{FrameErrorCode::UNSUPPORTED};
                        if (!validUsage(input.initial.At(subresource)) || !validUsage(input.final.At(subresource)))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                    }
                    images[i] = image;
                    if (plan->resources.imageBacking[i] == i) {
                        imageStates[i].reserve(count);
                        for (uint32_t subresource = 0; subresource < count; ++subresource)
                            imageStates[i].push_back(ImageState(input.initial.At(subresource)));
                        imageReady[i].assign(imageStates[i].size(), false);
                        const auto initialized = ResolveInitializedImageContents(input);
                        if (const auto *error = std::get_if<FrameError>(&initialized))
                            return *error;
                        const auto &contents = std::get<ResolvedImageContents>(initialized);
                        auto        span     = contents.ranges.begin();
                        for (uint32_t subresource = 0; subresource < imageReady[i].size(); ++subresource) {
                            while (span != contents.ranges.end() && span->end <= contents.subresourceOffsets[subresource])
                                ++span;
                            // Any retained texel requires preserving this subresource's native metadata.
                            imageReady[i][subresource] = span != contents.ranges.end() && span->begin < contents.subresourceOffsets[subresource + 1];
                        }
                    }
                }
                bufferOwners.assign(buffers.size(), UINT32_MAX);
                imageOwners.resize(images.size());
                for (auto i : analysis.usedImages)
                    imageOwners[i].assign(imageStates[i].size(), UINT32_MAX);

                return {};
            }
            static void Access(uint32_t                             logical,
                               uint32_t                             physical,
                               ID3D12Resource                      *resource,
                               std::vector<D3D12_RESOURCE_STATES>  &states,
                               std::vector<uint32_t>               &owners,
                               D3D12_RESOURCE_STATES                target,
                               std::vector<D3D12_RESOURCE_BARRIER> &out,
                               uint32_t                             subresource)
            {
                // Consecutive UAV accesses need a dependency even when the logical owner and state do not change.
                if (states[physical] == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && target == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
                    D3D12_RESOURCE_BARRIER barrier{};
                    barrier.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                    barrier.UAV.pResource = resource;
                    out.push_back(barrier);
                } else if (owners[physical] != UINT32_MAX && owners[physical] != logical && states[physical] == target &&
                           target != D3D12_RESOURCE_STATE_COMMON) {
                    out.push_back(Transition(resource, states[physical], D3D12_RESOURCE_STATE_COMMON, subresource));
                    states[physical] = D3D12_RESOURCE_STATE_COMMON;
                }
                owners[physical] = logical;
                if (states[physical] != target) {
                    out.push_back(Transition(resource, states[physical], target, subresource));
                    states[physical] = target;
                }
            }
            void BufferBarrier(uint32_t i, D3D12_RESOURCE_STATES target, std::vector<D3D12_RESOURCE_BARRIER> &out)
            {
                if (heaps[i] == D3D12_HEAP_TYPE_DEFAULT)
                    Access(i, plan->resources.bufferBacking[i], buffers[i]->GetNativeHandle(), bufferStates, bufferOwners, target, out,
                           D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
            }
            void ImageBarrier(uint32_t i, D3D12_RESOURCE_STATES target, std::vector<D3D12_RESOURCE_BARRIER> &out, const ImageSubRange &range)
            {
                const auto physical = plan->resources.imageBacking[i];
                const auto mips     = data.images[i].descriptor.mipLevels;
                for (uint32_t layer = range.baseLayer; layer < range.baseLayer + range.layers; ++layer)
                    for (uint32_t mip = range.baseLevel; mip < range.baseLevel + range.levels; ++mip) {
                        const auto subresource = layer * mips + mip;
                        Access(i, subresource, images[i]->GetNativeHandle(), imageStates[physical], imageOwners[physical], target, out, subresource);
                    }
            }
            std::optional<D3D12_RESOURCE_BARRIER> ImageWriteBarrier(uint32_t                             i,
                                                                    D3D12_RESOURCE_STATES                target,
                                                                    std::vector<D3D12_RESOURCE_BARRIER> &out,
                                                                    const ImageSubRange                 &range,
                                                                    bool                                 needsInitialization)
            {
                const auto physical        = plan->resources.imageBacking[i];
                const auto subresource     = range.baseLayer * data.images[i].descriptor.mipLevels + range.baseLevel;
                const auto usage           = data.images[i].descriptor.usage;
                const bool depth           = usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL);
                const auto initializeState = depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
                const bool discard =
                    needsInitialization && !imageReady[physical][subresource] && (depth || usage.TestBit(ImageUsageFlagBit::RENDER_TARGET));
                ImageBarrier(i, discard ? initializeState : target, out, range);
                imageReady[physical][subresource] = true;
                if (!discard)
                    return {};
                // Discard initializes native metadata only; graph content is still defined by the actual write.
                imageStates[physical][subresource] = target;
                return Transition(images[i]->GetNativeHandle(), initializeState, target, subresource);
            }
            bool ValidBufferUsage(uint32_t i, bool source) const
            {
                return buffers[i]->GetDescriptor().usage.TestBit(source ? BufferUsageFlagBit::TRANSFER_SRC : BufferUsageFlagBit::TRANSFER_DST) &&
                       heaps[i] != (source ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_UPLOAD);
            }
            std::optional<FrameError> PrepareTransferBuffers(uint32_t index, D3D12EncodeTask &task)
            {
                std::vector<bool> used(buffers.size());
                for (const auto &use : analysis.passResourceUses[index].buffers) {
                    const auto logical  = use.range.buffer.index;
                    const auto physical = plan->resources.bufferBacking[logical];
                    const bool source   = use.kind == FrameBufferUseKind::COPY_SOURCE;
                    if (!ValidBufferUsage(logical, source))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                    if (!used[physical])
                        BufferBarrier(logical, source ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST, task.before);
                    used[physical] = true;
                }
                return {};
            }
            std::optional<FrameError> CompilePass(uint32_t index, const BufferCopyPass &copy)
            {
                D3D12EncodeTask task;
                task.logicalPass = index;
                task.profileCopy = !copy.profileLabel.empty();

                const auto src = copy.source.index, dst = copy.destination.index;
                if (const auto error = PrepareTransferBuffers(index, task))
                    return *error;
                task.operation = D3D12BufferCopyStep{buffers[src]->GetNativeHandle(), buffers[dst]->GetNativeHandle(), copy.sourceOffset,
                                                     copy.destinationOffset, copy.size};
                encoder->tasks.push_back(std::move(task));

                return {};
            }
            std::optional<FrameError> CompilePass(uint32_t index, const BufferImageCopyPass &copy)
            {
                D3D12EncodeTask task;
                task.logicalPass = index;

                const auto bi = copy.buffer.index, im = copy.image.index;
                const bool upload = copy.direction == ImageCopyDirection::BUFFER_TO_IMAGE;
                if (!images[im]->GetDescriptor().usage.TestBit(upload ? ImageUsageFlagBit::TRANSFER_DST : ImageUsageFlagBit::TRANSFER_SRC))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                if (const auto error = PrepareTransferBuffers(index, task))
                    return *error;
                D3D12ImageCopyStep step;
                step.buffer           = buffers[bi]->GetNativeHandle();
                step.image            = images[im]->GetNativeHandle();
                step.bufferOffset     = copy.region.bufferOffset;
                step.subresource      = copy.region.subRange.level + copy.region.subRange.baseLayer * data.images[im].descriptor.mipLevels;
                step.upload           = upload;
                const auto &imageDesc = data.images[im].descriptor;
                const bool  partial   = copy.region.imageExtent.width != std::max(1u, imageDesc.extent.width >> copy.region.subRange.level) ||
                                     copy.region.imageExtent.height != std::max(1u, imageDesc.extent.height >> copy.region.subRange.level);
                const auto &range = analysis.passResourceUses[index].images.front().range;
                if (upload)
                    task.initializeImage = ImageWriteBarrier(im, D3D12_RESOURCE_STATE_COPY_DEST, task.before, range, partial);
                else
                    ImageBarrier(im, D3D12_RESOURCE_STATE_COPY_SOURCE, task.before, range);
                const auto &region     = copy.region;
                const auto  texelBytes = GetImageFormatInfo(data.images[im].descriptor.format).blockSize;
                step.bufferRowPitch    = uint64_t(region.bufferRowLength ? region.bufferRowLength : region.imageExtent.width) * texelBytes;
                step.imageBox          = {static_cast<UINT>(region.imageOffset.x),
                                          static_cast<UINT>(region.imageOffset.y),
                                          0,
                                          static_cast<UINT>(region.imageOffset.x) + region.imageExtent.width,
                                          static_cast<UINT>(region.imageOffset.y) + region.imageExtent.height,
                                          1};
                auto desc              = step.image->GetDesc();
                desc.Width             = region.imageExtent.width;
                desc.Height            = region.imageExtent.height;
                desc.MipLevels = desc.DepthOrArraySize = 1;
                uint64_t bytes                         = 0;
                device.GetNativeHandle()->GetCopyableFootprints(&desc, 0, 1, 0, &step.footprint, &step.rows, &step.rowBytes, &bytes);
                if (!bytes || bytes == UINT64_MAX || !step.rows || !step.rowBytes || !step.footprint.Footprint.RowPitch)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "DX12 image copy has no valid native footprint"};
                step.direct = step.bufferOffset % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT == 0 &&
                              step.bufferRowPitch % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT == 0 &&
                              step.bufferRowPitch <= std::numeric_limits<UINT>::max() && step.bufferRowPitch >= step.footprint.Footprint.RowPitch;
                if (step.direct) {
                    const auto capacity = buffers[bi]->GetSize();
                    if (step.bufferOffset > capacity || step.rowBytes > capacity - step.bufferOffset ||
                        uint64_t{step.rows - 1} > (capacity - step.bufferOffset - step.rowBytes) / step.bufferRowPitch)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "DX12 direct image copy footprint exceeds its buffer"};
                    step.footprint.Offset             = step.bufferOffset;
                    step.footprint.Footprint.RowPitch = static_cast<UINT>(step.bufferRowPitch);
                } else {
                    auto allocation = context.AllocateCopyScratch(lease, bytes);
                    if (auto *error = std::get_if<FrameError>(&allocation))
                        return std::move(*error);
                    auto &slice           = std::get<FrameBufferSlice>(allocation);
                    step.scratch          = std::move(slice.buffer);
                    step.footprint.Offset = slice.offset;
                    task.before.push_back(Transition(static_cast<D3D12Buffer *>(step.scratch.Get())->GetNativeHandle(),
                                                     scratchUsed ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COMMON,
                                                     D3D12_RESOURCE_STATE_COPY_DEST));
                    scratchUsed = true;
                }
                task.operation = std::move(step);
                encoder->tasks.push_back(std::move(task));

                return {};
            }
            std::optional<FrameError> CompilePass(uint32_t index, const FrameComputePass &compute)
            {
                D3D12EncodeTask task;
                task.logicalPass = index;
                if (const auto error = PrepareInputs(index, task))
                    return *error;
                auto resolved = ResolveCompute(device, context, lease, compute, buffers, images, *encoder, bindingGroups);
                if (auto *error = std::get_if<FrameError>(&resolved))
                    return std::move(*error);
                task.operation = std::move(std::get<D3D12ComputeStep>(resolved));
                encoder->tasks.push_back(std::move(task));

                return {};
            }
            std::optional<FrameError> CompilePass(uint32_t index, const FrameCustomPass &custom)
            {
                D3D12EncodeTask task;
                task.logicalPass = index;

                D3D12CustomStep step;
                step.encoder = custom.encoder;
                if (const auto error = PrepareInputs(index, task))
                    return *error;
                for (const auto &use : analysis.passResourceUses[index].buffers)
                    step.buffers.push_back(buffers[use.range.buffer.index]);
                for (const auto &use : analysis.passResourceUses[index].images)
                    step.images.push_back(images[use.image.index]);
                task.operation = std::move(step);
                encoder->tasks.push_back(std::move(task));

                return {};
            }
            std::optional<FrameError> PrepareRasterScope(const FrameRasterPass              &pass,
                                                         D3D12Image                         *image,
                                                         const ResolvedRasterAttachmentView &view,
                                                         D3D12EncodeTask                    &task,
                                                         D3D12RasterScope                   &scope)
            {
                const bool hasColor = pass.color != GraphImageHandle{};

                if (hasColor) {
                    ImageBarrier(pass.color.index, D3D12_RESOURCE_STATE_RENDER_TARGET, task.before, view.range);
                    if (pass.load != LoadOp::DONT_CARE)
                        imageReady[plan->resources.imageBacking[pass.color.index]][view.subresource] = true;
                    scope.target = firstTarget;
                    scope.target.ptr +=
                        encoder->scopes.size() * device.GetNativeHandle()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
                    D3D12_RENDER_TARGET_VIEW_DESC target{};
                    target.Format = FromPixelFormat(data.images[pass.color.index].descriptor.format);
                    if (image->GetDescriptor().samples != SampleCount::X1) {
                        if (image->GetDescriptor().arrayLayers > 1) {
                            target.ViewDimension    = D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY;
                            target.Texture2DMSArray = {pass.colorView.layer, 1};
                        } else {
                            target.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
                        }
                    } else if (image->GetDescriptor().arrayLayers > 1) {
                        target.ViewDimension  = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
                        target.Texture2DArray = {pass.colorView.mip, pass.colorView.layer, 1, 0};
                    } else {
                        target.ViewDimension      = D3D12_RTV_DIMENSION_TEXTURE2D;
                        target.Texture2D.MipSlice = pass.colorView.mip;
                    }
                    device.GetNativeHandle()->CreateRenderTargetView(image->GetNativeHandle(), &target, scope.target);
                }
                scope.viewport = {0.f, 0.f, static_cast<float>(view.extent.width), static_cast<float>(view.extent.height), 0.f, 1.f};
                scope.load     = pass.load;
                scope.clear    = pass.clear;
                if (pass.depth) {
                    auto *depth = images[pass.depth->image.index];
                    if (!depth->GetDescriptor().usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                    const auto depthView =
                        std::get<ResolvedRasterAttachmentView>(ResolveRasterAttachmentView(pass.depth->view, depth->GetDescriptor()));
                    ImageBarrier(pass.depth->image.index, D3D12_RESOURCE_STATE_DEPTH_WRITE, task.before, depthView.range);
                    if (pass.depth->load != LoadOp::DONT_CARE)
                        imageReady[plan->resources.imageBacking[pass.depth->image.index]][depthView.subresource] = true;
                    scope.depth = nextDepth;
                    nextDepth.ptr += device.GetNativeHandle()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
                    D3D12_DEPTH_STENCIL_VIEW_DESC depthTarget{};
                    depthTarget.Format = DXGI_FORMAT_D32_FLOAT;
                    if (depth->GetDescriptor().samples != SampleCount::X1) {
                        if (depth->GetDescriptor().arrayLayers > 1) {
                            depthTarget.ViewDimension    = D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY;
                            depthTarget.Texture2DMSArray = {pass.depth->view.layer, 1};
                        } else {
                            depthTarget.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
                        }
                    } else if (depth->GetDescriptor().arrayLayers > 1) {
                        depthTarget.ViewDimension  = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
                        depthTarget.Texture2DArray = {pass.depth->view.mip, pass.depth->view.layer, 1};
                    } else {
                        depthTarget.ViewDimension      = D3D12_DSV_DIMENSION_TEXTURE2D;
                        depthTarget.Texture2D.MipSlice = pass.depth->view.mip;
                    }
                    device.GetNativeHandle()->CreateDepthStencilView(depth->GetNativeHandle(), &depthTarget, scope.depth);
                    scope.depthLoad  = pass.depth->load;
                    scope.depthClear = pass.depth->clear;
                }

                return {};
            }
            std::optional<FrameError> PrepareInputs(uint32_t index, D3D12EncodeTask &task)
            {
                struct Read {
                    uint32_t              logical = UINT32_MAX;
                    D3D12_RESOURCE_STATES state   = D3D12_RESOURCE_STATE_COMMON;
                };
                const auto shaderReadState = [](ShaderStageFlags stages) {
                    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
                    if (!stages || stages.TestBit(ShaderStageFlagBit::FS))
                        state |= D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                    if (!stages || stages.TestBit(ShaderStageFlagBit::VS) || stages.TestBit(ShaderStageFlagBit::CS))
                        state |= D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    return state;
                };
                std::map<uint32_t, Read> reads;
                const auto              &uses = analysis.passResourceUses[index];
                for (const auto &use : uses.buffers) {
                    const auto logical = use.range.buffer.index;
                    if (heaps[logical] == D3D12_HEAP_TYPE_READBACK || !buffers[logical]->GetDescriptor().usage.TestBit(FrameBufferUseUsage(use.kind)))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Shader buffer lacks its declared usage or readable heap"};
                    auto state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
                    if (use.kind == FrameBufferUseKind::INDEX)
                        state = D3D12_RESOURCE_STATE_INDEX_BUFFER;
                    else if (use.kind == FrameBufferUseKind::INDIRECT)
                        state = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
                    else if (use.kind == FrameBufferUseKind::STORAGE) {
                        ShaderResource resource;
                        resource.type          = ShaderResourceType::STORAGE_BUFFER;
                        resource.access        = use.resourceAccess;
                        resource.bufferKind    = use.bufferKind;
                        resource.elementStride = use.elementStride;
                        if (const auto error = buffers[logical]->CheckStorageRange(resource, use.range.offset, use.range.size))
                            return *error;
                        state = use.resourceAccess == ShaderResourceAccess::READ_ONLY ? shaderReadState(use.stages)
                                                                                      : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    }
                    auto &read = reads[plan->resources.bufferBacking[logical]];
                    if (read.state && ((read.state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) != (state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)))
                        return FrameError{FrameErrorCode::UNSUPPORTED, "Writable storage cannot share a pass with another buffer view class"};
                    read.logical = logical;
                    read.state |= state;
                }
                for (const auto &[physical, read] : reads)
                    BufferBarrier(read.logical, read.state, task.before);
                std::map<std::pair<uint32_t, uint32_t>, Read> imageReads;
                for (const auto &use : uses.images) {
                    if (use.kind != FrameImageUseKind::SAMPLED && use.kind != FrameImageUseKind::STORAGE)
                        continue;
                    const bool storage = use.kind == FrameImageUseKind::STORAGE;
                    if (!images[use.image.index]->GetDescriptor().usage.TestBit(storage ? ImageUsageFlagBit::STORAGE : ImageUsageFlagBit::SAMPLED))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Shader image lacks its declared usage"};
                    const auto logical  = use.image.index;
                    const auto physical = plan->resources.imageBacking[logical];
                    const auto mips     = data.images[logical].descriptor.mipLevels;
                    const auto state    = storage ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : shaderReadState(use.stages);
                    for (uint32_t layer = use.range.baseLayer; layer < use.range.baseLayer + use.range.layers; ++layer)
                        for (uint32_t mip = use.range.baseLevel; mip < use.range.baseLevel + use.range.levels; ++mip) {
                            auto &read = imageReads[{physical, layer * mips + mip}];
                            if (read.state &&
                                ((read.state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) != (state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)))
                                return FrameError{FrameErrorCode::UNSUPPORTED, "Writable storage cannot share a pass with a sampled image view"};
                            read.logical = logical;
                            read.state |= state;
                        }
                }
                for (const auto &[key, read] : imageReads) {
                    const auto mips = data.images[read.logical].descriptor.mipLevels;
                    ImageBarrier(read.logical, read.state, task.before, {key.second % mips, 1, key.second / mips, 1});
                }
                return {};
            }
            std::optional<FrameError> CompileRasterBindings(const RasterDraw &draw, D3D12Shader *shader, D3D12GraphDraw &native)
            {
                auto bindings = ResolveD3D12Bindings(device, context, lease, shader, draw.groups, buffers, images, *encoder, bindingGroups);
                if (const auto *error = std::get_if<FrameError>(&bindings))
                    return *error;
                auto resolved = std::get<D3D12ResolvedBindings>(std::move(bindings));
                for (const auto &table : resolved.tables)
                    native.tables.push_back({table.root, table.descriptor});
                for (const auto &uniform : resolved.uniforms) {
                    if (uniform.category != ShaderNativeCategory::CBV)
                        return FrameError{FrameErrorCode::UNSUPPORTED, "Raster dynamic storage buffers are not supported"};
                    native.uniforms.push_back({uniform.root, uniform.address});
                }
                return {};
            }
            std::optional<FrameError>
            CompileRasterDraws(uint32_t index, const FrameRasterPass &pass, D3D12Image *image, D3D12EncodeTask &task, D3D12RasterScope &scope)
            {
                const bool hasColor = pass.color != GraphImageHandle{};
                if (auto error = PrepareInputs(index, task))
                    return error;

                auto less = [](const RasterDraw *a, const RasterDraw *b) { return RasterPipelineLess(*a, *b); };
                std::map<const RasterDraw *, CounterPtr<D3D12GraphicsPipeline>, decltype(less)> pipelines(less);
                for (const auto &draw : pass.draws) {
                    if (!draw.shader || draw.shader->GetDevice() != &device)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                    auto *shader = static_cast<D3D12Shader *>(draw.shader.Get());
                    if (!shader->IsGraphics())
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                    const auto &blend = draw.blend;
                    if (blend.srcColor >= BlendFactor::SRC1_COLOR || blend.dstColor >= BlendFactor::SRC1_COLOR ||
                        blend.srcAlpha >= BlendFactor::SRC1_COLOR || blend.dstAlpha >= BlendFactor::SRC1_COLOR)
                        return FrameError{FrameErrorCode::UNSUPPORTED};
                    auto                         state = RasterPipelineState(draw);
                    GraphicsPipeline::Descriptor desc;
                    desc.state                    = &state;
                    desc.shader                   = shader;
                    desc.format.sampleCount       = image->GetDescriptor().samples;
                    state.multiSample.sampleCount = desc.format.sampleCount;
                    desc.format.numColors         = hasColor ? 1 : 0;
                    desc.format.colors[0]         = hasColor ? image->GetPixelFormat() : PixelFormat::UNDEFINED;
                    if (!hasColor)
                        state.blendStates.clear();
                    desc.format.depthStencil = pass.depth ? PixelFormat::D32 : PixelFormat::UNDEFINED;
                    auto &pipeline           = pipelines[&draw];
                    if (!pipeline) {
                        auto cached =
                            device.GetFramePipelineCache().Acquire(FramePipelineKey{draw, desc.format, lease.context.deviceEpoch},
                                                                   [&]() -> std::variant<FrameError, CounterPtr<GraphicsPipeline>> {
                                                                       CounterPtr<D3D12GraphicsPipeline> created(new D3D12GraphicsPipeline(device));
                                                                       if (!created->Init(desc))
                                                                           return CompileError(created->GetCreateResult());
                                                                       return CounterPtr<GraphicsPipeline>(created.Get());
                                                                   });
                        if (auto *error = std::get_if<FrameError>(&cached))
                            return std::move(*error);
                        pipeline.Reset(static_cast<D3D12GraphicsPipeline *>(std::get<CounterPtr<GraphicsPipeline>>(cached).Get()));
                    }
                    const auto &rect = draw.scissor;
                    D3D12_RECT  scissor{rect.offset.x, rect.offset.y, rect.offset.x + static_cast<LONG>(rect.extent.width),
                                       rect.offset.y + static_cast<LONG>(rect.extent.height)};
                    if (!rect.extent.width)
                        scissor = {0, 0, static_cast<LONG>(scope.viewport.Width), static_cast<LONG>(scope.viewport.Height)};
                    scope.draws.push_back({pipeline, draw.command, scissor});
                    auto &native = scope.draws.back();
                    for (const auto &stream : draw.vertices) {
                        native.vertices.push_back(
                            {buffers[stream.range.buffer.index]->GetNativeHandle()->GetGPUVirtualAddress() + stream.range.offset,
                             static_cast<UINT>(stream.range.size), stream.stride});
                    }
                    if (draw.indexed) {
                        native.index   = {buffers[draw.indexed->range.buffer.index]->GetNativeHandle()->GetGPUVirtualAddress() +
                                              draw.indexed->range.offset,
                                          static_cast<UINT>(draw.indexed->range.size),
                                        draw.indexed->type == IndexType::U16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT};
                        native.indexed = draw.indexed->command;
                    }
                    if (draw.indirect) {
                        if (draw.indirect->drawCount > 1 && !device.GetFeature().multiDrawIndirect)
                            return FrameError{FrameErrorCode::UNSUPPORTED, "DX12 device does not support multi-draw indirect"};
                        if (!device.GetFeature().firstInstanceIndirect)
                            return FrameError{FrameErrorCode::UNSUPPORTED, "DX12 device does not support indirect first instance"};
                        const auto layout =
                            ResolveIndirectArgumentLayout(draw.indexed ? IndirectCommandKind::DRAW_INDEXED : IndirectCommandKind::DRAW,
                                                          draw.indirect->drawCount, draw.indirect->stride);
                        if (const auto *error = std::get_if<FrameError>(&layout))
                            return *error;
                        native.indirect = buffers[draw.indirect->arguments.buffer.index]->GetNativeHandle();
                        auto signature  = device.GetIndirectSignature(draw.indexed ? IndirectCommandKind::DRAW_INDEXED : IndirectCommandKind::DRAW,
                                                                     std::get<IndirectArgumentLayout>(layout).stride);
                        if (const auto *error = std::get_if<FrameError>(&signature))
                            return *error;
                        native.indirectSignature = std::get<ComPtr<ID3D12CommandSignature>>(std::move(signature));
                        native.indirectOffset    = draw.indirect->arguments.offset;
                        native.indirectDrawCount = draw.indirect->drawCount;
                    }
                    if (auto error = CompileRasterBindings(draw, shader, native))
                        return error;
                }
                return {};
            }
            std::optional<FrameError> CompilePass(uint32_t index, const FrameRasterPass &pass)
            {
                D3D12EncodeTask task;
                task.logicalPass = index;
                if (pass.colorLocalRead)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Shader color local read is not implemented"};
                const bool hasColor = pass.color != GraphImageHandle{};
                auto      *image    = images[hasColor ? pass.color.index : pass.depth->image.index];
                if (hasColor && !image->GetDescriptor().usage.TestBit(ImageUsageFlagBit::RENDER_TARGET))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT};
                const auto view = std::get<ResolvedRasterAttachmentView>(
                    ResolveRasterAttachmentView(hasColor ? pass.colorView : pass.depth->view, image->GetDescriptor()));
                D3D12RasterScope scope;
                if (auto error = PrepareRasterScope(pass, image, view, task, scope)) {
                    return error;
                }
                if (auto error = CompileRasterDraws(index, pass, image, task, scope)) {
                    return error;
                }
                const auto scopeIndex = static_cast<uint32_t>(encoder->scopes.size());
                const auto count      = static_cast<uint32_t>(scope.draws.size());
                encoder->scopes.push_back(std::move(scope));
                for (uint32_t first = 0;;) {
                    task.operation = D3D12RasterFragment{scopeIndex, first, std::min(32u, count - first)};
                    encoder->tasks.push_back(std::move(task));
                    if (count - first <= 32)
                        break;
                    first += 32;
                    task             = {};
                    task.logicalPass = index;
                }
                if (pass.colorResolve) {
                    const auto &resolve    = *pass.colorResolve;
                    const auto  targetView = std::get<ResolvedRasterAttachmentView>(
                        ResolveRasterAttachmentView(resolve.view, images[resolve.image.index]->GetDescriptor()));
                    D3D12EncodeTask resolveTask;
                    resolveTask.logicalPass = index;
                    ImageBarrier(pass.color.index, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, resolveTask.before, view.range);
                    resolveTask.initializeImage =
                        ImageWriteBarrier(resolve.image.index, D3D12_RESOURCE_STATE_RESOLVE_DEST, resolveTask.before, targetView.range, true);
                    resolveTask.operation = D3D12ColorResolveStep{image->GetNativeHandle(), images[resolve.image.index]->GetNativeHandle(),
                                                                  view.subresource, targetView.subresource};
                    encoder->tasks.push_back(std::move(resolveTask));
                }
                if (pass.depth && pass.depth->resolve) {
                    const auto &depth   = *pass.depth;
                    const auto &resolve = *depth.resolve;
                    const auto  sourceView =
                        std::get<ResolvedRasterAttachmentView>(ResolveRasterAttachmentView(depth.view, images[depth.image.index]->GetDescriptor()));
                    const auto targetView = std::get<ResolvedRasterAttachmentView>(
                        ResolveRasterAttachmentView(resolve.view, images[resolve.image.index]->GetDescriptor()));
                    D3D12EncodeTask resolveTask;
                    resolveTask.logicalPass = index;
                    ImageBarrier(depth.image.index, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, resolveTask.before, sourceView.range);
                    resolveTask.initializeImage =
                        ImageWriteBarrier(resolve.image.index, D3D12_RESOURCE_STATE_RESOLVE_DEST, resolveTask.before, targetView.range, true);
                    resolveTask.operation =
                        D3D12DepthResolveStep{{images[depth.image.index]->GetNativeHandle(), images[resolve.image.index]->GetNativeHandle(),
                                               sourceView.subresource, targetView.subresource},
                                              resolve.mode == DepthResolveMode::MINIMUM ? D3D12_RESOLVE_MODE_MIN : D3D12_RESOLVE_MODE_MAX};
                    encoder->tasks.push_back(std::move(resolveTask));
                }

                return {};
            }
            D3D12CompileResult Finish(std::shared_ptr<const FrozenFrameGraph> graph)
            {
                std::vector<D3D12_RESOURCE_BARRIER> final;
                for (auto i : analysis.usedBuffers)
                    if (plan->resources.bufferBacking[i] == i)
                        BufferBarrier(i, BufferState(data.buffers[i].final), final);
                for (auto i : analysis.usedImages)
                    if (plan->resources.imageBacking[i] == i) {
                        const auto &desc = data.images[i].descriptor;
                        for (uint32_t layer = 0; layer < desc.arrayLayers; ++layer)
                            for (uint32_t mip = 0; mip < desc.mipLevels; ++mip)
                                ImageBarrier(i, ImageState(data.images[i].final.At(layer * desc.mipLevels + mip)), final, {mip, 1, layer, 1});
                    }
                if (encoder->tasks.empty()) {
                    if (final.empty())
                        return FrameNoWork{};
                    encoder->tasks.emplace_back();
                    encoder->tasks.back().logicalPass = UINT32_MAX;
                }
                encoder->tasks.back().after = std::move(final);
                plan->graph                 = std::move(graph);
                return std::move(plan);
            }

            D3D12Device                                    &device;
            D3D12DeviceFrameContext                        &context;
            const DeviceFrameLease                         &lease;
            const FrameGraphData                           &data;
            const FrameGraphAnalysis                       &analysis;
            std::unique_ptr<D3D12CompiledFrame>             plan         = std::make_unique<D3D12CompiledFrame>();
            D3D12FrameEncoder                              *encoder      = nullptr;
            bool                                            depthResolve = false;
            bool                                            scratchUsed  = false;
            D3D12_CPU_DESCRIPTOR_HANDLE                     firstTarget{};
            D3D12_CPU_DESCRIPTOR_HANDLE                     nextDepth{};
            std::vector<D3D12Buffer *>                      buffers;
            std::vector<D3D12Image *>                       images;
            std::vector<D3D12_HEAP_TYPE>                    heaps;
            D3D12BindingCache                               bindingGroups;
            std::vector<D3D12_RESOURCE_STATES>              bufferStates;
            std::vector<std::vector<D3D12_RESOURCE_STATES>> imageStates;
            std::vector<std::vector<bool>>                  imageReady;
            std::vector<uint32_t>                           bufferOwners;
            std::vector<std::vector<uint32_t>>              imageOwners;
        };
    } // namespace
    D3D12CompileResult D3D12FrameCompiler::Compile(std::shared_ptr<const FrozenFrameGraph> graph)
    {
        auto analyzed = AnalyzeFrameGraph(*graph);
        if (auto *error = std::get_if<FrameError>(&analyzed))
            return std::move(*error);
        const auto &analysis = std::get<FrameGraphAnalysis>(analyzed);
        if (analysis.livePasses.empty() && analysis.usedBuffers.empty() && analysis.usedImages.empty())
            return FrameNoWork{};

        D3D12CompileState state(device, context, lease, graph->GetData(), analysis);
        return state.Compile(std::move(graph));
    }

    void D3D12FrameEncoder::Encode(
        const D3D12Functions &fn, D3D12CommandBuffer &rhi, ID3D12GraphicsCommandList *command, uint32_t index, ID3D12GraphicsCommandList1 *extended)
    {
        if (encodeError)
            return;
        const auto &task = tasks[index];
        if (profileHeap && index == 0)
            command->EndQuery(profileHeap, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        if (profileHeap && task.profileCopy)
            command->EndQuery(profileHeap, D3D12_QUERY_TYPE_TIMESTAMP, 2 + 2 * task.logicalPass);
        if (!task.before.empty())
            command->ResourceBarrier(static_cast<UINT>(task.before.size()), task.before.data());
        if (task.initializeImage) {
            const auto                &transition = task.initializeImage->Transition;
            const D3D12_DISCARD_REGION region{0, nullptr, transition.Subresource, 1};
            command->DiscardResource(transition.pResource, &region);
            command->ResourceBarrier(1, &*task.initializeImage);
        }
        if (const auto *copy = std::get_if<D3D12BufferCopyStep>(&task.operation))
            command->CopyBufferRegion(copy->destination, copy->destinationOffset, copy->source, copy->sourceOffset, copy->size);
        else if (const auto *copy = std::get_if<D3D12ImageCopyStep>(&task.operation)) {
            auto                       *scratch = copy->scratch ? static_cast<D3D12Buffer *>(copy->scratch.Get())->GetNativeHandle() : nullptr;
            D3D12_TEXTURE_COPY_LOCATION texture{}, buffer{};
            texture.pResource        = copy->image;
            texture.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            texture.SubresourceIndex = copy->subresource;
            buffer.pResource         = copy->direct ? copy->buffer : scratch;
            buffer.Type              = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            buffer.PlacedFootprint   = copy->footprint;
            if (copy->upload && !copy->direct)
                for (uint32_t row = 0; row < copy->rows; ++row)
                    command->CopyBufferRegion(scratch, copy->footprint.Offset + uint64_t{row} * copy->footprint.Footprint.RowPitch, copy->buffer,
                                              copy->bufferOffset + row * copy->bufferRowPitch, copy->rowBytes);
            if (!copy->upload)
                command->CopyTextureRegion(&buffer, 0, 0, 0, &texture, &copy->imageBox);
            if (!copy->direct) {
                const auto barrier = Transition(scratch, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
                command->ResourceBarrier(1, &barrier);
            }
            if (copy->upload)
                command->CopyTextureRegion(&texture, copy->imageBox.left, copy->imageBox.top, 0, &buffer, nullptr);
            else if (!copy->direct)
                for (uint32_t row = 0; row < copy->rows; ++row)
                    command->CopyBufferRegion(copy->buffer, copy->bufferOffset + row * copy->bufferRowPitch, scratch,
                                              copy->footprint.Offset + uint64_t{row} * copy->footprint.Footprint.RowPitch, copy->rowBytes);
        } else if (const auto *resolve = std::get_if<D3D12ColorResolveStep>(&task.operation)) {
            command->ResolveSubresource(resolve->destination, resolve->destinationSubresource, resolve->source, resolve->sourceSubresource,
                                        DXGI_FORMAT_R8G8B8A8_UNORM);
        } else if (const auto *resolve = std::get_if<D3D12DepthResolveStep>(&task.operation)) {
            extended->ResolveSubresourceRegion(resolve->destination, resolve->destinationSubresource, 0, 0, resolve->source,
                                               resolve->sourceSubresource, nullptr, DXGI_FORMAT_D32_FLOAT, resolve->mode);
        } else if (const auto *compute = std::get_if<D3D12ComputeStep>(&task.operation)) {
            ID3D12DescriptorHeap *heaps[2]{};
            uint32_t              heapCount = 0;
            if (resources)
                heaps[heapCount++] = resources.Get();
            if (samplers)
                heaps[heapCount++] = samplers.Get();
            if (heapCount)
                command->SetDescriptorHeaps(heapCount, heaps);
            command->SetPipelineState(compute->pipeline->GetNativeHandle());
            command->SetComputeRootSignature(compute->pipeline->GetRootSignature()->GetNativeHandle());
            for (const auto &table : compute->tables)
                command->SetComputeRootDescriptorTable(table.root, table.descriptor);
            for (const auto &binding : compute->uniforms) {
                if (binding.category == ShaderNativeCategory::SRV)
                    command->SetComputeRootShaderResourceView(binding.root, binding.address);
                else if (binding.category == ShaderNativeCategory::UAV)
                    command->SetComputeRootUnorderedAccessView(binding.root, binding.address);
                else
                    command->SetComputeRootConstantBufferView(binding.root, binding.address);
            }
            if (compute->indirect)
                command->ExecuteIndirect(compute->indirectSignature.Get(), 1, compute->indirect, compute->indirectOffset, nullptr, 0);
            else
                command->Dispatch(compute->groupsX, compute->groupsY, compute->groupsZ);
        } else if (const auto *custom = std::get_if<D3D12CustomStep>(&task.operation)) {
            FrameCustomPassContext context{rhi, std::span<Image *const>(custom->images), std::span<Buffer *const>(custom->buffers)};
            if (auto result = custom->encoder->Encode(context); auto *error = std::get_if<FrameError>(&result))
                encodeError = std::move(*error);
        } else if (const auto *raster = std::get_if<D3D12RasterFragment>(&task.operation)) {
            const auto &fragment = *raster;
            const auto &scope    = scopes[fragment.scope];
            if (profileHeap && !fragment.firstDraw)
                command->EndQuery(profileHeap, D3D12_QUERY_TYPE_TIMESTAMP, 2 + 2 * task.logicalPass);
            command->OMSetRenderTargets(scope.target.ptr ? 1 : 0, scope.target.ptr ? &scope.target : nullptr, FALSE,
                                        scope.depth.ptr ? &scope.depth : nullptr);
            if (!fragment.firstDraw && scope.target.ptr && scope.load == LoadOp::CLEAR)
                command->ClearRenderTargetView(scope.target, scope.clear.color.float32, 0, nullptr);
            if (!fragment.firstDraw && scope.depth.ptr && scope.depthLoad == LoadOp::CLEAR)
                command->ClearDepthStencilView(scope.depth, D3D12_CLEAR_FLAG_DEPTH, scope.depthClear, 0, 0, nullptr);
            ID3D12DescriptorHeap *heaps[2]{};
            uint32_t              heapCount = 0;
            if (resources)
                heaps[heapCount++] = resources.Get();
            if (samplers)
                heaps[heapCount++] = samplers.Get();
            if (heapCount)
                command->SetDescriptorHeaps(heapCount, heaps);
            command->RSSetViewports(1, &scope.viewport);
            for (uint32_t i = fragment.firstDraw; i < fragment.firstDraw + fragment.drawCount; ++i) {
                const auto &draw = scope.draws[i];
                command->SetPipelineState(draw.pipeline->GetNativeHandle());
                command->SetGraphicsRootSignature(draw.pipeline->GetRootSignature()->GetNativeHandle());
                command->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                command->RSSetScissorRects(1, &draw.scissor);
                for (const auto &table : draw.tables)
                    command->SetGraphicsRootDescriptorTable(table.root, table.descriptor);
                for (const auto &binding : draw.uniforms)
                    command->SetGraphicsRootConstantBufferView(binding.root, binding.address);
                if (!draw.vertices.empty())
                    command->IASetVertexBuffers(0, static_cast<UINT>(draw.vertices.size()), draw.vertices.data());
                if (draw.index.BufferLocation)
                    command->IASetIndexBuffer(&draw.index);
                if (draw.indirect) {
                    command->ExecuteIndirect(draw.indirectSignature.Get(), draw.indirectDrawCount, draw.indirect, draw.indirectOffset, nullptr, 0);
                } else if (draw.index.BufferLocation) {
                    command->DrawIndexedInstanced(draw.indexed.indexCount, draw.indexed.instanceCount, draw.indexed.firstIndex,
                                                  draw.indexed.vertexOffset, draw.indexed.firstInstance);
                } else {
                    fn.draw(command, draw.command.vertexCount, draw.command.instanceCount, draw.command.firstVertex, draw.command.firstInstance);
                }
            }
            if (profileHeap && fragment.firstDraw + fragment.drawCount == scope.draws.size())
                command->EndQuery(profileHeap, D3D12_QUERY_TYPE_TIMESTAMP, 3 + 2 * task.logicalPass);
        }
        if (!task.after.empty())
            command->ResourceBarrier(static_cast<UINT>(task.after.size()), task.after.data());
        if (profileHeap && task.profileCopy)
            command->EndQuery(profileHeap, D3D12_QUERY_TYPE_TIMESTAMP, 3 + 2 * task.logicalPass);
        if (profileHeap && index + 1 == tasks.size()) {
            command->EndQuery(profileHeap, D3D12_QUERY_TYPE_TIMESTAMP, 1);
            command->ResolveQueryData(profileHeap, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, profileReadback, 0);
            for (const auto pass : profilePasses)
                command->ResolveQueryData(profileHeap, D3D12_QUERY_TYPE_TIMESTAMP, 2 + 2 * pass, 2, profileReadback,
                                          (2ull + 2ull * pass) * sizeof(uint64_t));
        }
    }
} // namespace sky::aurora
