#include "MetalFrameCompiler.h"

#include "MetalFormat.h"
#include <Metal/Metal.h>
#include <MetalCommandPool.h>
#include <MetalDevice.h>
#include <MetalPipelineState.h>
#include <MetalResourceGroup.h>
#include <MetalSampler.h>
#include <MetalShader.h>
#include <aurora/rdg/FrameBindingLookup.h>
#include <aurora/rdg/FrameBindings.h>
#include <aurora/rhi/DescriptorEncoder.h>
#include <common/RenderPassPlanner.h>

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

namespace sky::aurora {
    static_assert(sizeof(CmdDrawLinear) == sizeof(MTLDrawPrimitivesIndirectArguments));
    static_assert(sizeof(CmdDrawIndexed) == sizeof(MTLDrawIndexedPrimitivesIndirectArguments));
    static_assert(sizeof(CmdDispatch) == sizeof(MTLDispatchThreadgroupsIndirectArguments));
    namespace {
        struct CachedMetalGroup {
            CounterPtr<ResourceGroup>              group;
            std::vector<MetalSampledDepthCopyStep> refreshCopies;
        };
        using MetalBindingCache = std::map<const FrameBindingGroup *, CachedMetalGroup, FrameBindingGroupLess>;
        FrameError MakeError(FrameErrorCode code, const char *message = nullptr)
        {
            return FrameError{code, message ? message : std::string{}};
        }

        std::optional<FrameError> ValidateComputeInputs(MetalDevice &device, const FrameComputePass &pass, const FrameResourceBindings &bindings)
        {
            const auto passBindings = ResolveComputeBindings(pass);
            if (!pass.shader || pass.shader->GetDevice() != &device)
                return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal compute shader owner mismatch");
            const auto *shader = static_cast<const MetalShader *>(pass.shader.Get());
            if (!shader->GetComputeFunction() || shader->GetComputeFunction()->GetStage() != ShaderStageFlagBit::CS || shader->GetVertexFunction() ||
                shader->GetFragmentFunction())
                return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Compute pass requires a compute-only shader");
            const auto                              &reflection = shader->GetReflection();
            const FrameBindingLookup<ShaderResource> resourceBindings(reflection.resources);
            const auto                               nativeDevice = (__bridge id<MTLDevice>)device.GetNativeDevice();
            if (!nativeDevice)
                return MakeError(FrameErrorCode::UNSUPPORTED, "Metal compute device is unavailable");
            const auto       maximum  = nativeDevice.maxThreadsPerThreadgroup;
            const NSUInteger limits[] = {maximum.width, maximum.height, maximum.depth};
            for (uint32_t axis = 0; axis < 3; ++axis) {
                const auto threads = reflection.threadGroupSize[axis];
                if (!threads)
                    return MakeError(FrameErrorCode::UNSUPPORTED, "Metal requires reflected compute threadgroup dimensions");
                if (threads > limits[axis])
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Compute threadgroup exceeds Metal device limits");
            }
            for (const auto &binding : passBindings.buffers) {
                const auto *resource = resourceBindings.Find(binding.set, binding.binding);
                if (!resource)
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Missing compute buffer reflection");
                const auto *buffer = static_cast<const MetalBuffer *>(bindings.buffers[binding.range.buffer.index].Get());
                const auto  range  = ResolveFrameBufferRange(binding, buffer->GetSize());
                if (const auto *error = std::get_if<FrameError>(&range))
                    return *error;
                const auto &desc = buffer->GetDescriptor();
                const bool  uniform =
                    resource->type == ShaderResourceType::UNIFORM_BUFFER || resource->type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC;
                const bool supportedMemory = desc.memory == MemoryType::GPU_ONLY || desc.memory == MemoryType::CPU_ONLY ||
                                             desc.memory == MemoryType::CPU_TO_GPU || desc.memory == MemoryType::GPU_TO_CPU;
                if (!desc.usage.TestBit(uniform ? BufferUsageFlagBit::UNIFORM : BufferUsageFlagBit::STORAGE) || !supportedMemory)
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Invalid Metal compute buffer usage/memory");
                if (uniform) {
                    const auto alignment = device.GetCapability().minUniformBufferOffsetAlignment;
                    if (!alignment || binding.range.offset % alignment || binding.dynamicOffset % alignment)
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Invalid Metal compute uniform offset alignment");
                }
                const auto native = (__bridge id<MTLBuffer>)buffer->GetNativeHandle();
                if (!native)
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal compute buffer is missing native storage");
            }
            return {};
        }

        MetalImage *MakeView(MetalImage                          *base,
                             uint32_t                             baseMip,
                             uint32_t                             mipCount,
                             uint32_t                             baseLayer,
                             uint32_t                             layerCount,
                             std::vector<CounterPtr<MetalImage>> &views,
                             ImageViewType                        type = ImageViewType::VIEW_2D)
        {
            if (!base)
                return nullptr;
            auto *view = base->CreateView(baseMip, mipCount, baseLayer, layerCount, type == ImageViewType::VIEW_2D_ARRAY);
            if (!view)
                return nullptr;
            views.emplace_back(view);
            return view;
        }

        using SampledDepthCopies = std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>, MetalSampledDepthCopyStep>;

        std::variant<FrameError, const CachedMetalGroup *> MaterializeRasterGroup(MetalDevice                         &device,
                                                                                  const FrameGraphData                &data,
                                                                                  const FrameResourceBindings         &bindings,
                                                                                  const FrameBindingGroup             &logical,
                                                                                  std::vector<CounterPtr<MetalImage>> &views,
                                                                                  MetalBindingCache                   &groupCache,
                                                                                  SampledDepthCopies                  &sampledDepthCopies)
        {
            if (const auto cached = groupCache.find(&logical); cached != groupCache.end())
                return &cached->second;
            const auto               &groupData = logical.GetData();
            CachedMetalGroup          materialized;
            ResourceGroup::Descriptor groupDesc{groupData.layoutOwner.Get(), groupData.set};
            CounterPtr<ResourceGroup> group(device.CreateResourceGroup(groupDesc));
            if (!group)
                return MakeError(FrameErrorCode::COMPILE_FAILED, "Metal raster resource group creation failed");
            auto encoder = group->CreateEncoder();
            if (!encoder)
                return MakeError(FrameErrorCode::OUT_OF_MEMORY, "Metal raster descriptor encoder creation failed");
            for (const auto &buffer : groupData.buffers)
                if (!encoder->WriteBuffer(buffer.binding, bindings.buffers[buffer.range.buffer.index].Get(), buffer.range.offset, buffer.range.size,
                                          0))
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal raster buffer binding failed");
            for (const auto &image : groupData.images) {
                if (image.kind == FrameImageBindingKind::INPUT_ATTACHMENT)
                    continue; // Apple GPU programmable blending reads [[color(N)]] directly from tile memory.
                auto       *base     = static_cast<MetalImage *>(bindings.images[image.image.index].Get());
                const auto &desc     = data.images[image.image.index].descriptor;
                const auto  mipCount = image.view.mipCount ? image.view.mipCount : desc.mipLevels - image.view.baseMip;
                const bool  restricted =
                    image.view.baseMip || mipCount != desc.mipLevels || image.view.baseLayer || image.view.layerCount != desc.arrayLayers;
                MetalImage *sampled = nullptr;
                if (GetImageFormatInfo(desc.format).hasDepth && image.view.type == ImageViewType::VIEW_2D_ARRAY && restricted) {
                    const auto key = std::make_tuple(image.image.index, image.view.baseMip, mipCount, image.view.baseLayer, image.view.layerCount);
                    if (auto found = sampledDepthCopies.find(key); found != sampledDepthCopies.end()) {
                        sampled = found->second.destination;
                        materialized.refreshCopies.push_back(found->second);
                    } else {
                        auto copyDesc          = desc;
                        copyDesc.extent.width  = std::max(1u, desc.extent.width >> image.view.baseMip);
                        copyDesc.extent.height = std::max(1u, desc.extent.height >> image.view.baseMip);
                        copyDesc.mipLevels     = mipCount;
                        copyDesc.arrayLayers   = image.view.layerCount;
                        copyDesc.usage         = ImageUsageFlagBit::SAMPLED | ImageUsageFlagBit::TRANSFER_DST;
                        copyDesc.viewUsage     = {};
                        copyDesc.memory        = MemoryType::GPU_ONLY;
                        auto copy              = std::make_unique<MetalImage>(device);
                        if (desc.samples != SampleCount::X1)
                            return MakeError(FrameErrorCode::UNSUPPORTED, "Metal sampled depth copies require one sample");
                        if (!copy->Init(copyDesc, true))
                            return MakeError(FrameErrorCode::OUT_OF_MEMORY, "Metal sampled depth copy allocation failed");
                        sampled = copy.release();
                        views.emplace_back(sampled);
                        // Restricted depth-array mip views can sample the wrong parent mip on Intel Metal.
                        const MetalSampledDepthCopyStep refresh{base,
                                                                sampled,
                                                                image.view.baseMip,
                                                                mipCount,
                                                                image.view.baseLayer,
                                                                image.view.layerCount,
                                                                {copyDesc.extent.width, copyDesc.extent.height}};
                        sampledDepthCopies.emplace(key, refresh);
                        materialized.refreshCopies.push_back(refresh);
                    }
                } else {
                    sampled = (restricted || image.view.layerCount != desc.arrayLayers ||
                               (image.view.type == ImageViewType::VIEW_2D_ARRAY && desc.arrayLayers == 1))
                                  ? MakeView(base, image.view.baseMip, mipCount, image.view.baseLayer, image.view.layerCount, views, image.view.type)
                                  : base;
                }
                if (!sampled)
                    return MakeError(FrameErrorCode::OUT_OF_MEMORY, "Metal sampled image view creation failed");
                if (!encoder->WriteImage(image.binding, sampled, ImageLayout::SHADER_READ_ONLY, 0))
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal raster image binding failed");
            }
            for (const auto &sampler : groupData.samplers)
                if (!encoder->WriteSampler(sampler.binding, sampler.sampler.Get(), 0))
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal raster sampler binding failed");
            if (!encoder->End())
                return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal raster descriptor commit failed");
            materialized.group = std::move(group);
            const auto cached  = groupCache.emplace(&logical, std::move(materialized));
            return &cached.first->second;
        }

        std::optional<FrameError> ResolveDraws(MetalDevice                                       &device,
                                               const FrameGraphData                              &data,
                                               const FrameResourceBindings                       &bindings,
                                               const FrameRasterPass                             &raster,
                                               const AttachmentFormat                            &unionFormat,
                                               uint32_t                                           activeColorMask,
                                               const std::array<uint32_t, MAX_COLOR_ATTACHMENTS> &colorSourceIndices,
                                               bool                                               subpassUsesDepth,
                                               bool                                               subpassDepthReadOnly,
                                               std::vector<CounterPtr<MetalImage>>               &views,
                                               std::vector<MetalStep>                            &steps,
                                               std::vector<MetalDraw>                            &out,
                                               FramePipelineCache                                &pipelines,
                                               MetalBindingCache                                 &groupCache,
                                               SampledDepthCopies                                &sampledDepthCopies,
                                               std::set<const MetalImage *>                      &refreshedCopies,
                                               uint64_t                                           epoch)
        {
            const uint32_t fullMask = unionFormat.numColors ? ((1u << unionFormat.numColors) - 1u) : 0u;
            uint64_t       scopeKey = 0;
            if (activeColorMask != fullMask || !subpassUsesDepth || subpassDepthReadOnly) {
                scopeKey = (uint64_t{activeColorMask} << 2) | (uint64_t{subpassUsesDepth ? 1u : 0u} << 1) |
                           uint64_t{subpassDepthReadOnly ? 1u : 0u};
                if (!scopeKey)
                    scopeKey = 1ull;
            }
            for (const auto &source : raster.draws) {
                const auto sourceBindings = ResolveRasterBindings(source);
                if (!source.shader || source.shader->GetDevice() != &device)
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal raster shader owner mismatch");
                for (const auto &sampler : sourceBindings.samplers)
                    if (!sampler.sampler || sampler.sampler->GetDevice() != &device)
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal raster sampler owner mismatch");
                const auto alignment = device.GetCapability().minUniformBufferOffsetAlignment;
                for (const auto &uniform : sourceBindings.uniforms)
                    if (!alignment || uniform.range.offset % alignment || uniform.dynamicOffset % alignment)
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Invalid Metal raster uniform offset alignment");
                MetalDraw draw;
                draw.command   = source.command;
                draw.indexed   = source.indexed ? source.indexed->command : CmdDrawIndexed{};
                draw.isIndexed = source.indexed.has_value();
                draw.scissor   = source.scissor;
                if (source.indirect) {
                    if (source.indirect->drawCount > 1 && !device.GetFeature().multiDrawIndirect)
                        return MakeError(FrameErrorCode::UNSUPPORTED, "Metal device does not support multi-draw indirect");
                    if (!device.GetFeature().firstInstanceIndirect)
                        return MakeError(FrameErrorCode::UNSUPPORTED, "Metal device does not support indirect first instance");
                    const auto layout = ResolveIndirectArgumentLayout(source.indexed ? IndirectCommandKind::DRAW_INDEXED : IndirectCommandKind::DRAW,
                                                                      source.indirect->drawCount, source.indirect->stride);
                    if (const auto *error = std::get_if<FrameError>(&layout))
                        return *error;
                    draw.indirectBuffer    = static_cast<MetalBuffer *>(bindings.buffers[source.indirect->arguments.buffer.index].Get());
                    draw.indirectOffset    = source.indirect->arguments.offset;
                    draw.indirectDrawCount = source.indirect->drawCount;
                    draw.indirectStride    = std::get<IndirectArgumentLayout>(layout).stride;
                }

                PipelineState state = RasterPipelineState(source, unionFormat.numColors);
                for (uint32_t u = 0; u < unionFormat.numColors; ++u) {
                    if (activeColorMask & (1u << u)) {
                        const uint32_t srcIdx = colorSourceIndices[u];
                        state.blendStates[u]  = ResolveDrawBlendState(source, srcIdx != UINT32_MAX ? srcIdx : u);
                    } else {
                        state.blendStates[u]           = BlendState{};
                        state.blendStates[u].blendEn   = false;
                        state.blendStates[u].writeMask = 0;
                    }
                }
                if (!subpassUsesDepth) {
                    state.depthStencil.depthTest  = false;
                    state.depthStencil.depthWrite = false;
                } else if (subpassDepthReadOnly) {
                    state.depthStencil.depthWrite = false;
                }
                GraphicsPipeline::Descriptor pipelineDesc{&state, source.shader.Get(), unionFormat};
                auto                         pipeline = pipelines.Acquire(
                    FramePipelineKey{source, unionFormat, epoch, scopeKey}, [&]() -> std::variant<FrameError, CounterPtr<GraphicsPipeline>> {
                        CounterPtr<GraphicsPipeline> created(device.CreatePipelineState(pipelineDesc));
                        if (!created)
                            return MakeError(FrameErrorCode::COMPILE_FAILED, "Metal raster pipeline creation failed");
                        return created;
                    });
                if (const auto *error = std::get_if<FrameError>(&pipeline))
                    return *error;
                draw.pipeline = std::move(std::get<CounterPtr<GraphicsPipeline>>(pipeline));

                auto groupFor = [&](uint32_t set) -> std::optional<FrameError> {
                    auto compiled = MaterializeRasterGroup(device, data, bindings, *source.groups[set].group, views, groupCache, sampledDepthCopies);
                    if (const auto *error = std::get_if<FrameError>(&compiled))
                        return *error;
                    const auto &materialized = *std::get<const CachedMetalGroup *>(compiled);
                    // The native group is immutable, but copied depth contents must be refreshed after intervening passes.
                    for (const auto &refresh : materialized.refreshCopies)
                        if (refreshedCopies.insert(refresh.destination).second)
                            steps.emplace_back(refresh);
                    std::vector<std::pair<uint32_t, uint32_t>> offsets;
                    for (const auto &resource : source.shader->GetReflection().resources) {
                        if (resource.set != set)
                            continue;
                        if (resource.type == ShaderResourceType::STORAGE_BUFFER_DYNAMIC)
                            return MakeError(FrameErrorCode::UNSUPPORTED, "Metal raster dynamic storage buffers are not supported");
                        if (resource.type != ShaderResourceType::UNIFORM_BUFFER_DYNAMIC)
                            continue;
                        const auto binding = std::find_if(sourceBindings.uniforms.begin(), sourceBindings.uniforms.end(),
                                                          [&](const auto &value) { return value.set == set && value.binding == resource.binding; });
                        if (binding == sourceBindings.uniforms.end())
                            return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Missing Metal raster dynamic uniform binding");
                        offsets.emplace_back(resource.binding, binding->dynamicOffset);
                    }
                    std::sort(offsets.begin(), offsets.end());
                    MetalSet nativeSet{set, materialized.group, {}};
                    for (const auto &[binding, offset] : offsets)
                        nativeSet.dynamicOffsets.push_back(offset);
                    draw.sets.push_back(std::move(nativeSet));
                    return {};
                };
                for (const auto &image : sourceBindings.images)
                    if (image.view.type != ImageViewType::VIEW_2D && image.view.type != ImageViewType::VIEW_2D_ARRAY)
                        return MakeError(FrameErrorCode::UNSUPPORTED, "Unsupported Metal raster image view type");
                for (uint32_t set = 0; set < MAX_SHADER_SETS; ++set) {
                    if (!source.groups[set].group)
                        continue;
                    if (auto error = groupFor(set))
                        return error;
                }

                for (const auto &stream : source.vertices) {
                    auto *buffer = static_cast<MetalBuffer *>(bindings.buffers[stream.range.buffer.index].Get());
                    draw.vertexBuffers.push_back({buffer, stream.range.offset, stream.range.size});
                }
                if (source.indexed) {
                    draw.indexBuffer = static_cast<MetalBuffer *>(bindings.buffers[source.indexed->range.buffer.index].Get());
                    draw.indexOffset = source.indexed->range.offset;
                    draw.indexType   = source.indexed->type;
                }
                out.push_back(std::move(draw));
            }
            return {};
        }
        class MetalPassCompiler final {
        public:
            MetalPassCompiler(MetalDevice                 *device,
                              const FrameGraphData        &data,
                              const FrameGraphAnalysis    &analysis,
                              const FrameResourceBindings &bindings,
                              MetalFrameEncoder           &plan,
                              uint64_t                     epoch)
                : device(device), data(data), analysis(analysis), bindings(bindings), plan(plan), epoch(epoch)
            {
            }
            void SetCurrentPass(uint32_t passIndex) noexcept
            {
                currentPass = passIndex;
            }
            std::optional<FrameError> Compile(const BufferCopyPass &copy)
            {
                auto *source      = static_cast<MetalBuffer *>(bindings.buffers[copy.source.index].Get());
                auto *destination = static_cast<MetalBuffer *>(bindings.buffers[copy.destination.index].Get());
                plan.steps.emplace_back(MetalCopyBufferStep{source, destination, copy.size, copy.sourceOffset, copy.destinationOffset});

                return {};
            }
            std::optional<FrameError> Compile(const BufferImageCopyPass &copy)
            {
                auto      *buffer = static_cast<MetalBuffer *>(bindings.buffers[copy.buffer.index].Get());
                auto      *image  = static_cast<MetalImage *>(bindings.images[copy.image.index].Get());
                const bool upload = copy.direction == ImageCopyDirection::BUFFER_TO_IMAGE;
                if (!image->GetDescriptor().usage.TestBit(upload ? ImageUsageFlagBit::TRANSFER_DST : ImageUsageFlagBit::TRANSFER_SRC))
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal image copy lacks declared transfer usage");
                plan.steps.emplace_back(MetalCopyImageStep{buffer, image, copy.region, upload});

                return {};
            }
            std::optional<FrameError> Compile(const ClearImagePass &clear)
            {
                auto       *image   = static_cast<MetalImage *>(bindings.images[clear.image.index].Get());
                const auto &desc    = data.images[clear.image.index].descriptor;
                const bool  isDepth = desc.format == PixelFormat::D32;
                if (isDepth ? !desc.usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL) : !desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET))
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal clear target lacks required attachment usage");
                for (uint32_t layer = clear.range.baseLayer; layer < clear.range.baseLayer + clear.range.layers; ++layer) {
                    for (uint32_t mip = clear.range.baseLevel; mip < clear.range.baseLevel + clear.range.levels; ++mip) {
                        auto *view = (mip || layer || desc.mipLevels > 1 || desc.arrayLayers > 1)
                                         ? MakeView(image, mip, 1, layer, 1, plan.views)
                                         : image;
                        if (!view)
                            return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal clear view creation failed");
                        MetalRasterStep step;
                        step.extent = {std::max(1u, desc.extent.width >> mip), std::max(1u, desc.extent.height >> mip)};
                        if (isDepth) {
                            step.depth                         = view;
                            step.depthLoad                     = LoadOp::CLEAR;
                            step.depthStore                    = StoreOp::STORE;
                            step.depthClear                    = ClearValue(0.f, 0.f, 0.f, 0.f);
                            step.depthClear.depthStencil.depth = clear.depth;
                        } else {
                            step.colorCount = 1;
                            step.colors[0]  = {view, LoadOp::CLEAR, StoreOp::STORE, clear.color};
                        }
                        plan.steps.emplace_back(std::move(step));
                    }
                }
                return {};
            }
            std::optional<FrameError> CompileRenderPass(const PlannedRenderPass &rp)
            {
                MetalRasterStep step;
                step.colorCount = rp.colorAttachmentCount;
                step.extent     = rp.extent;

                std::vector<uint8_t> writtenAsColor(rp.colorAttachmentCount, 0u);
                for (const auto &sub : rp.subpasses)
                    for (const uint32_t u : sub.colorAttachments)
                        if (u != UINT32_MAX)
                            writtenAsColor[u] = 1u;

                AttachmentFormat unionFormat{};
                unionFormat.numColors   = rp.colorAttachmentCount;
                unionFormat.sampleCount = rp.samples;

                for (uint32_t u = 0; u < rp.colorAttachmentCount; ++u) {
                    const auto &pa = rp.attachments[u];
                    if (pa.image == GraphImageHandle{}) {
                        step.colors[u]        = {};
                        unionFormat.colors[u] = PixelFormat::UNDEFINED;
                        continue;
                    }
                    const auto &desc = pa.image.index < bindings.effectiveImageDescriptors.size() ? bindings.effectiveImageDescriptors[pa.image.index]
                                                                                                  : data.images[pa.image.index].descriptor;
                    if (writtenAsColor[u] && !desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET))
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal color target lacks RENDER_TARGET usage");
                    if (pa.usedAsInput && !desc.usage.TestBit(ImageUsageFlagBit::INPUT_ATTACHMENT) &&
                        !desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET))
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal input attachment lacks required usage");
                    auto *base = static_cast<MetalImage *>(bindings.images[pa.image.index].Get());
                    auto *view = (pa.view.mip || pa.view.layer) ? MakeView(base, pa.view.mip, 1, pa.view.layer, 1, plan.views) : base;
                    if (!view)
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal color view creation failed");
                    step.colors[u]        = {view, pa.load, pa.store, pa.clear};
                    unionFormat.colors[u] = desc.format;
                }

                // Tail color resolves belong to the final subpass of the merged render pass.
                const auto &tailSub = rp.subpasses.back();
                for (size_t i = 0; i < tailSub.colorAttachments.size(); ++i) {
                    const uint32_t u    = tailSub.colorAttachments[i];
                    const uint32_t rIdx = tailSub.colorResolveAttachments[i];
                    if (u == UINT32_MAX || rIdx == UINT32_MAX)
                        continue;
                    const auto    &ra          = rp.attachments[rIdx];
                    auto          *resolveBase = static_cast<MetalImage *>(bindings.images[ra.image.index].Get());
                    step.resolves.colors[u] =
                        (ra.view.mip || ra.view.layer) ? MakeView(resolveBase, ra.view.mip, 1, ra.view.layer, 1, plan.views) : resolveBase;
                    if (!step.resolves.colors[u])
                        return MakeError(FrameErrorCode::OUT_OF_MEMORY, "Metal color resolve view creation failed");
                }

                uint32_t depthAttIdx = UINT32_MAX;
                for (uint32_t a = rp.colorAttachmentCount; a < rp.attachments.size(); ++a) {
                    if (rp.attachments[a].isDepth && !rp.attachments[a].isResolve) {
                        depthAttIdx = a;
                        break;
                    }
                }
                if (depthAttIdx != UINT32_MAX) {
                    const auto &da   = rp.attachments[depthAttIdx];
                    const auto &desc = data.images[da.image.index].descriptor;
                    if (!desc.usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL))
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal depth target lacks DEPTH_STENCIL usage");
                    auto *depthBase = static_cast<MetalImage *>(bindings.images[da.image.index].Get());
                    step.depth      = (da.view.mip || da.view.layer) ? MakeView(depthBase, da.view.mip, 1, da.view.layer, 1, plan.views) : depthBase;
                    if (!step.depth)
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal depth view creation failed");
                    step.depthReadOnly = da.isReadOnly;
                    step.depthLoad     = da.isReadOnly ? LoadOp::LOAD : da.load;
                    // On Apple TBDR, DontCare on an unmodified read-only depth skips DRAM writeback without altering backing.
                    const bool elideDepthStore = da.store == StoreOp::DONT_CARE || (da.isReadOnly && device->GetFeature().framebufferFetch);
                    step.depthStore            = elideDepthStore ? StoreOp::DONT_CARE : (da.isReadOnly ? StoreOp::STORE : da.store);
                    step.depthClear            = ClearValue(0.f, 0.f, 0.f, 0.f);
                    step.depthClear.depthStencil.depth = da.depthClear;
                    unionFormat.depthStencil           = desc.format;

                    if (tailSub.depthResolveAttachment != UINT32_MAX) {
                        const auto &ra             = rp.attachments[tailSub.depthResolveAttachment];
                        step.resolves.depthMaximum = ra.depthResolveMode == DepthResolveMode::MAXIMUM;
                        auto *resolveBase          = static_cast<MetalImage *>(bindings.images[ra.image.index].Get());
                        step.resolves.depth =
                            (ra.view.mip || ra.view.layer) ? MakeView(resolveBase, ra.view.mip, 1, ra.view.layer, 1, plan.views) : resolveBase;
                        if (!step.resolves.depth)
                            return MakeError(FrameErrorCode::OUT_OF_MEMORY, "Metal depth resolve view creation failed");
                    }
                }

                SampledDepthCopies           sampledDepthCopies;
                std::set<const MetalImage *> refreshedCopies;
                for (const auto &sub : rp.subpasses) {
                    const auto                                 &raster = std::get<FrameRasterPass>(data.passes[sub.logicalPass]);
                    uint32_t                                    activeColorMask = 0;
                    std::array<uint32_t, MAX_COLOR_ATTACHMENTS> colorSourceIndices{};
                    colorSourceIndices.fill(UINT32_MAX);
                    for (size_t loc = 0; loc < sub.colorAttachments.size(); ++loc) {
                        const uint32_t u = sub.colorAttachments[loc];
                        if (u == UINT32_MAX)
                            continue;
                        activeColorMask |= (1u << u);
                        if (loc < sub.colorAttachmentSources.size())
                            colorSourceIndices[u] = sub.colorAttachmentSources[loc];
                    }
                    if (auto error = ResolveDraws(*device, data, bindings, raster, unionFormat, activeColorMask, colorSourceIndices,
                                                  sub.depthAttachment != UINT32_MAX, sub.depthReadOnly, plan.views, plan.steps, step.draws,
                                                  device->GetFramePipelineCache(), groupCache, sampledDepthCopies, refreshedCopies, epoch))
                        return error;
                }
                plan.steps.emplace_back(std::move(step));
                return {};
            }
            std::optional<FrameError> Compile(const FrameRasterPass &)
            {
                return MakeError(FrameErrorCode::INVALID_STATE, "Metal raster passes compile via PlannedRenderPass");
            }
            std::optional<FrameError> Compile(const FrameComputePass &compute)
            {
                const auto computeBindings = ResolveComputeBindings(compute);
                if (const auto error = ValidateComputeInputs(*device, compute, bindings))
                    return *error;
                MetalComputeStep step;
                if (const auto *direct = std::get_if<CmdDispatch>(&compute.dispatch)) {
                    step.groupsX = direct->x;
                    step.groupsY = direct->y;
                    step.groupsZ = direct->z;
                } else {
                    const auto &arguments = std::get<ComputeIndirectDispatch>(compute.dispatch).arguments;
                    step.indirectBuffer   = static_cast<MetalBuffer *>(bindings.buffers[arguments.buffer.index].Get());
                    step.indirectOffset   = arguments.offset;
                }
                ComputePipeline::Descriptor pipelineDesc{compute.shader.Get()};
                auto                        cachedPipeline = device->GetFrameComputePipelineCache().Acquire(
                    FrameComputePipelineKey{compute.shader, epoch}, [&]() -> std::variant<FrameError, CounterPtr<ComputePipeline>> {
                        CounterPtr<ComputePipeline> created(device->CreatePipelineState(pipelineDesc));
                        if (!created)
                            return MakeError(FrameErrorCode::COMPILE_FAILED, "Metal compute pipeline creation failed");
                        return created;
                    });
                if (const auto *error = std::get_if<FrameError>(&cachedPipeline))
                    return *error;
                step.pipeline                                           = std::move(std::get<CounterPtr<ComputePipeline>>(cachedPipeline));
                const auto                              *pipeline       = static_cast<const MetalComputePipeline *>(step.pipeline.Get());
                const auto                               nativePipeline = (__bridge id<MTLComputePipelineState>)pipeline->GetNativeHandle();
                const auto                              &reflection     = compute.shader->GetReflection();
                const FrameBindingLookup<ShaderResource> resourceBindings(reflection.resources);
                uint64_t                                 threads = 1;
                for (const auto size : reflection.threadGroupSize) {
                    if (size > nativePipeline.maxTotalThreadsPerThreadgroup / threads)
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Compute threadgroup exceeds Metal pipeline limits");
                    threads *= size;
                }
                for (uint32_t set = 0; set < MAX_SHADER_SETS; ++set) {
                    if (!resourceBindings.HasSet(set))
                        continue;
                    const auto *setPlan = static_cast<const MetalShader *>(compute.shader.Get())->GetResourceSetPlan(set);
                    if (setPlan == nullptr)
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Missing linked Metal resource set");
                    const auto &slots = setPlan->stages[2];
                    for (const auto &binding : computeBindings.buffers) {
                        if (binding.set != set)
                            continue;
                        const auto slot = slots.buffer.find(binding.binding);
                        if (slot == slots.buffer.end())
                            return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Missing Metal compute buffer slot");
                        const auto alignment = pipeline->GetBufferAlignment(slot->second);
                        if (!alignment)
                            return MakeError(FrameErrorCode::UNSUPPORTED, "Metal compute buffer alignment reflection unavailable");
                        if (*alignment && (binding.range.offset % *alignment || binding.dynamicOffset % *alignment))
                            return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal compute buffer offset violates native alignment");
                    }
                    const auto *logical = compute.groups[set].group.get();
                    if (!logical)
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Missing Metal compute binding group");
                    if (const auto found = groupCache.find(logical); found != groupCache.end()) {
                        step.sets.push_back({set, found->second.group, ResolveComputeDynamicOffsets(compute, set)});
                        continue;
                    }
                    ResourceGroup::Descriptor groupDesc{compute.shader.Get(), set};
                    CounterPtr<ResourceGroup> group(device->CreateResourceGroup(groupDesc));
                    if (!group)
                        return MakeError(FrameErrorCode::UNSUPPORTED, "Metal compute resource group creation failed");
                    auto encoder = group->CreateEncoder();
                    if (!encoder)
                        return MakeError(FrameErrorCode::OUT_OF_MEMORY);
                    for (const auto &binding : computeBindings.buffers)
                        if (binding.set == set && !encoder->WriteBuffer(binding.binding, bindings.buffers[binding.range.buffer.index].Get(),
                                                                        binding.range.offset, binding.range.size, 0))
                            return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal compute buffer binding failed");
                    for (const auto &binding : computeBindings.images) {
                        if (binding.set != set)
                            continue;
                        auto       *base     = static_cast<MetalImage *>(bindings.images[binding.image.index].Get());
                        const auto &desc     = data.images[binding.image.index].descriptor;
                        const auto *resource = resourceBindings.Find(binding.set, binding.binding);
                        if (!resource)
                            return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Missing compute image reflection");
                        const bool storage  = resource->type == ShaderResourceType::STORAGE_IMAGE;
                        const auto resolved = ResolveFrameImageView(binding, desc, storage);
                        if (const auto *error = std::get_if<FrameError>(&resolved))
                            return *error;
                        const auto &range = std::get<RasterImageView>(resolved);
                        auto *view = (range.baseMip || range.mipCount != desc.mipLevels || range.baseLayer || range.layerCount != desc.arrayLayers ||
                                      (range.type == ImageViewType::VIEW_2D_ARRAY && desc.arrayLayers == 1))
                                         ? MakeView(base, range.baseMip, range.mipCount, range.baseLayer, range.layerCount, plan.views, range.type)
                                         : base;
                        if (!view)
                            return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal compute image view creation failed");
                        if (!encoder->WriteImage(binding.binding, view, storage ? ImageLayout::GENERAL : ImageLayout::SHADER_READ_ONLY, 0))
                            return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal compute image binding failed");
                    }
                    for (const auto &binding : computeBindings.samplers)
                        if (binding.set == set) {
                            if (!binding.sampler || binding.sampler->GetDevice() != device)
                                return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal compute sampler owner mismatch");
                            if (!encoder->WriteSampler(binding.binding, binding.sampler.Get(), 0))
                                return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal compute sampler binding failed");
                        }
                    if (!encoder->End())
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal compute descriptor commit failed");
                    groupCache.emplace(logical, CachedMetalGroup{group, {}});
                    step.sets.push_back({set, group, ResolveComputeDynamicOffsets(compute, set)});
                }
                plan.steps.emplace_back(std::move(step));

                return {};
            }
            std::optional<FrameError> Compile(const FrameCustomPass &custom)
            {
                MetalCustomStep step;
                step.encoder = custom.encoder;
                for (const auto &binding : custom.buffers) {
                    const auto *buffer  = static_cast<MetalBuffer *>(bindings.buffers[binding.range.buffer.index].Get());
                    const bool  uniform = binding.kind == FrameBufferBindingKind::UNIFORM;
                    if (!buffer->GetDescriptor().usage.TestBit(uniform ? BufferUsageFlagBit::UNIFORM : BufferUsageFlagBit::STORAGE))
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Custom buffer kind does not match usage");
                    step.buffers.push_back(bindings.buffers[binding.range.buffer.index].Get());
                }
                for (const auto &binding : custom.images) {
                    const auto *image   = static_cast<MetalImage *>(bindings.images[binding.image.index].Get());
                    const bool  storage = binding.kind == FrameImageBindingKind::STORAGE;
                    if (!image->GetDescriptor().usage.TestBit(storage ? ImageUsageFlagBit::STORAGE : ImageUsageFlagBit::SAMPLED))
                        return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Custom image kind does not match usage");
                    step.images.push_back(bindings.images[binding.image.index].Get());
                }
                plan.steps.emplace_back(std::move(step));

                return {};
            }

        private:
            MetalDevice                 *device;
            const FrameGraphData        &data;
            const FrameGraphAnalysis    &analysis;
            const FrameResourceBindings &bindings;
            MetalFrameEncoder           &plan;
            const uint64_t               epoch;
            uint32_t                     currentPass = UINT32_MAX;
            MetalBindingCache            groupCache;
        };
    } // namespace

    MetalCompileResult MetalFrameCompiler::Compile(std::shared_ptr<const FrozenFrameGraph> graph, uint64_t epoch)
    {
        auto analysis = AnalyzeFrameGraph(*graph);
        if (auto *error = std::get_if<FrameError>(&analysis))
            return *error;
        const auto &semantic = std::get<FrameGraphAnalysis>(analysis);
        if (semantic.livePasses.empty() && semantic.usedBuffers.empty() && semantic.usedImages.empty())
            return FrameNoWork{};
        const auto &data = graph->GetData();
        if (const auto error =
                ValidateFrameFormatFeatures(data, semantic, [&](PixelFormat format) { return device.GetFormatFeatureFlags(format); }))
            return *error;

        const auto           &caps = device.GetCapability();
        RenderPassMergePolicy metalPolicy{};
        metalPolicy.allowPassClustering             = true;
        metalPolicy.allowSubpassMerge               = true;
        metalPolicy.allowInputAttachments           = caps.supportsTileLocalRead;
        metalPolicy.allowDepthInputAttachment       = caps.supportsDepthTileLocalRead;
        metalPolicy.allowIndependentOutputRemapping = false;
        metalPolicy.allowSparseColorSlots           = true;
        metalPolicy.allowTailResolveMerge           = true;
        metalPolicy.supportsMemoryless              = caps.supportsMemoryless;
        metalPolicy.elideDeadTransientStores        = true;
        metalPolicy.maxColorAttachments             = MAX_COLOR_ATTACHMENTS;
        metalPolicy.maxTotalAttachments             = MAX_COLOR_ATTACHMENTS * 2 + 2;
        metalPolicy.maxTileColorBytesPerPixel       = caps.maxTileColorBytesPerPixel;
        auto planned = PlanRenderPasses(data, semantic, metalPolicy);
        if (auto *error = std::get_if<FrameError>(&planned))
            return std::move(*error);
        const auto &rpPlan = std::get<RenderPassPlan>(planned);

        FrameTransientAcquireHints hints{rpPlan.scheduledBufferLifetimes, rpPlan.scheduledImageLifetimes, rpPlan.memorylessImages,
                                         rpPlan.transientInputAttachmentImages};
        auto acquired = device.GetTransientPool().Acquire(data, semantic, epoch, &hints);
        if (auto *error = std::get_if<FrameError>(&acquired))
            return *error;
        auto bindings = std::move(std::get<FrameResourceBindings>(acquired));

        for (auto index : semantic.usedBuffers) {
            auto *buffer = bindings.buffers[index].Get();
            if (!buffer || buffer->GetDevice() != &device || buffer->GetSize() != data.buffers[index].size)
                return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal frame buffer owner or size mismatch");
        }
        for (auto index : semantic.usedImages) {
            auto *image = bindings.images[index].Get();
            if (!image || image->GetDevice() != &device)
                return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal frame image owner mismatch");
            const auto  native = (__bridge id<MTLTexture>)static_cast<MetalImage *>(image)->GetNativeHandle();
            const auto &desc   = index < bindings.effectiveImageDescriptors.size() ? bindings.effectiveImageDescriptors[index]
                                                                                   : data.images[index].descriptor;
            const auto  usage  = ToMetalTextureUsage(desc.usage);
            if (!native || native.pixelFormat != ToMetalPixelFormat(desc.format) || native.textureType != ToMetalTextureType(desc) ||
                native.width != desc.extent.width || native.height != desc.extent.height || native.depth != desc.extent.depth ||
                native.mipmapLevelCount != desc.mipLevels || native.arrayLength != desc.arrayLayers ||
                native.sampleCount != ToMetalSampleCount(desc.samples) || (native.usage & usage) != usage)
                return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal frame image descriptor does not match native storage");
            if (data.images[index].descriptor.usage.TestBit(ImageUsageFlagBit::TRANSIENT))
                return MakeError(FrameErrorCode::UNSUPPORTED, "Transient image usage flag is unsupported");
            auto validUsage = [&](ImageLayout state) {
                return state == ImageLayout::SHADER_READ_ONLY  ? desc.usage.TestBit(ImageUsageFlagBit::SAMPLED)
                       : state == ImageLayout::COLOR_ATTACHMENT ? desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET)
                       : (state == ImageLayout::DEPTH_STENCIL_ATTACHMENT || state == ImageLayout::DEPTH_STENCIL_READ_ONLY)
                           ? desc.usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL)
                       : state == ImageLayout::TRANSFER_SRC ? desc.usage.TestBit(ImageUsageFlagBit::TRANSFER_SRC)
                       : state == ImageLayout::TRANSFER_DST ? desc.usage.TestBit(ImageUsageFlagBit::TRANSFER_DST)
                                                            : true;
            };
            const auto subresourceCount = desc.mipLevels * desc.arrayLayers;
            for (uint32_t s = 0; s < subresourceCount; ++s) {
                if (!validUsage(data.images[index].initial.At(s)) || !validUsage(data.images[index].final.At(s)))
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal frame image boundary layout lacks required usage");
            }
        }

        for (const auto index : rpPlan.scheduledPasses) {
            for (const auto &use : semantic.passResourceUses[index].buffers)
                if (!bindings.buffers[use.range.buffer.index]->GetDescriptor().usage.TestBit(FrameBufferUseUsage(use.kind)))
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal frame buffer usage does not match the declared resource use");
            for (const auto &use : semantic.passResourceUses[index].images) {
                if (use.kind == FrameImageUseKind::SAMPLED && !bindings.images[use.image.index]->GetDescriptor().usage.TestBit(ImageUsageFlagBit::SAMPLED))
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal frame image lacks SAMPLED usage");
                if (use.kind == FrameImageUseKind::STORAGE && !bindings.images[use.image.index]->GetDescriptor().usage.TestBit(ImageUsageFlagBit::STORAGE))
                    return MakeError(FrameErrorCode::INVALID_ARGUMENT, "Metal frame image lacks STORAGE usage");
            }
        }

        auto plan                  = std::make_unique<MetalCompiledFrame>();
        plan->livePasses           = rpPlan.scheduledPasses;
        plan->finalImageContents   = semantic.finalImageContents;
        plan->mergedRenderPasses   = rpPlan.mergedRenderPasses;
        plan->mergedSubpasses      = rpPlan.mergedSubpasses;
        plan->memorylessImages     = rpPlan.memorylessImageCount;
        plan->memorylessSavedBytes = rpPlan.memorylessSavedBytes;
        plan->elidedStoreOps       = rpPlan.elidedStoreOps;
        plan->encoder              = std::make_unique<MetalFrameEncoder>();
        MetalPassCompiler     compiler(&device, data, semantic, bindings, *plan->encoder, epoch);
        std::vector<uint32_t> bufferRootFirstStep(data.buffers.size(), UINT32_MAX), bufferRootLastStep(data.buffers.size(), UINT32_MAX);
        std::vector<uint32_t> imageRootFirstStep(data.images.size(), UINT32_MAX), imageRootLastStep(data.images.size(), UINT32_MAX);
        auto                  recordStepSpan = [&](uint32_t logicalPass, uint32_t firstStep, uint32_t lastStep) {
            for (const auto &use : semantic.passResourceUses[logicalPass].buffers) {
                const uint32_t root       = bindings.bufferBacking[use.range.buffer.index];
                bufferRootFirstStep[root] = std::min(bufferRootFirstStep[root], firstStep);
                bufferRootLastStep[root]  = bufferRootLastStep[root] == UINT32_MAX ? lastStep : std::max(bufferRootLastStep[root], lastStep);
            }
            for (const auto &use : semantic.passResourceUses[logicalPass].images) {
                const uint32_t root      = bindings.imageBacking[use.image.index];
                imageRootFirstStep[root] = std::min(imageRootFirstStep[root], firstStep);
                imageRootLastStep[root]  = imageRootLastStep[root] == UINT32_MAX ? lastStep : std::max(imageRootLastStep[root], lastStep);
            }
        };
        for (const auto &plannedStep : rpPlan.steps) {
            const uint32_t firstStep = static_cast<uint32_t>(plan->encoder->steps.size());
            if (plannedStep.isRenderPass) {
                const auto &rp = rpPlan.renderPasses[plannedStep.index];
                if (auto error = compiler.CompileRenderPass(rp))
                    return *error;
                const uint32_t stepEnd = static_cast<uint32_t>(plan->encoder->steps.size());
                if (stepEnd == firstStep)
                    continue;
                const uint32_t lastStep = stepEnd - 1;
                for (const auto &sub : rp.subpasses)
                    recordStepSpan(sub.logicalPass, firstStep, lastStep);
            } else {
                const uint32_t index = plannedStep.index;
                compiler.SetCurrentPass(index);
                if (auto error = std::visit([&](const auto &pass) { return compiler.Compile(pass); }, data.passes[index]))
                    return *error;
                const uint32_t stepEnd = static_cast<uint32_t>(plan->encoder->steps.size());
                if (stepEnd == firstStep)
                    continue;
                recordStepSpan(index, firstStep, stepEnd - 1);
            }
        }
        plan->encoder->stepSyncs.resize(plan->encoder->steps.size());
        for (const auto &dep : bindings.heapAliasDependencies) {
            const uint32_t prevRoot = dep.prevIsImage ? bindings.imageBacking[dep.prevResource] : bindings.bufferBacking[dep.prevResource];
            const uint32_t nextRoot = dep.nextIsImage ? bindings.imageBacking[dep.nextResource] : bindings.bufferBacking[dep.nextResource];
            const uint32_t prevStep = dep.prevIsImage ? imageRootLastStep[prevRoot] : bufferRootLastStep[prevRoot];
            const uint32_t nextStep = dep.nextIsImage ? imageRootFirstStep[nextRoot] : bufferRootFirstStep[nextRoot];
            if (prevStep == UINT32_MAX || nextStep == UINT32_MAX || prevStep >= nextStep)
                continue;
            uint32_t &fenceId = plan->encoder->stepSyncs[prevStep].signalFence;
            if (fenceId == UINT32_MAX)
                fenceId = plan->encoder->aliasFenceCount++;
            auto &waits = plan->encoder->stepSyncs[nextStep].waitFences;
            if (std::find(waits.begin(), waits.end(), fenceId) == waits.end())
                waits.push_back(fenceId);
        }

        plan->resources = std::move(bindings);
        plan->graph     = std::move(graph);
        return plan;
    }

    std::optional<FrameError> MetalFrameEncoder::Encode(MetalDevice &device, MetalCommandBuffer &buffer) const
    {
        auto                     *command = &buffer;
        std::optional<FrameError> encodeError;
        command->PrepareAliasFences(aliasFenceCount);
        for (size_t stepIndex = 0; stepIndex < steps.size(); ++stepIndex) {
            if (command->GetRecordingError().code != GpuErrorCode::NONE)
                break;
            if (stepIndex < stepSyncs.size())
                command->SetStepAliasFences(stepSyncs[stepIndex].waitFences, stepSyncs[stepIndex].signalFence);
            const auto &step = steps[stepIndex];
            if (const auto *copy = std::get_if<MetalCopyBufferStep>(&step)) {
                auto encoder = command->CreateBlitEncoder();
                encoder->CopyBuffer(copy->source, copy->destination, copy->size, copy->sourceOffset, copy->destinationOffset);
            } else if (const auto *copy = std::get_if<MetalCopyImageStep>(&step)) {
                auto encoder = command->CreateBlitEncoder();
                if (copy->upload)
                    encoder->CopyBufferToImage(copy->buffer, copy->image, {copy->region});
                else
                    encoder->CopyImageToBuffer(copy->image, copy->buffer, {copy->region});
            } else if (const auto *copy = std::get_if<MetalSampledDepthCopyStep>(&step)) {
                const auto native  = (__bridge id<MTLCommandBuffer>)command->GetNativeHandle();
                auto       encoder = [native blitCommandEncoder];
                if (!encoder) {
                    encodeError = MakeError(FrameErrorCode::OUT_OF_MEMORY, "Metal sampled depth copy encoder creation failed");
                    command->ClearStepAliasFences();
                    break;
                }
                command->NotifyEncoderBegin(MetalCommandBuffer::ActiveEncoderKind::Blit, (__bridge void *)encoder);
                const auto source      = (__bridge id<MTLTexture>)copy->source->GetNativeHandle();
                const auto destination = (__bridge id<MTLTexture>)copy->destination->GetNativeHandle();
                for (uint32_t layer = 0; layer < copy->layerCount; ++layer)
                    for (uint32_t mip = 0; mip < copy->mipCount; ++mip)
                        [encoder copyFromTexture:source
                                     sourceSlice:copy->baseLayer + layer
                                     sourceLevel:copy->baseMip + mip
                                    sourceOrigin:MTLOriginMake(0, 0, 0)
                                      sourceSize:MTLSizeMake(std::max(1u, copy->extent.width >> mip), std::max(1u, copy->extent.height >> mip), 1)
                                       toTexture:destination
                                destinationSlice:layer
                                destinationLevel:mip
                               destinationOrigin:MTLOriginMake(0, 0, 0)];
                command->NotifyEncoderWillEnd();
                [encoder endEncoding];
                command->NotifyEncoderEnd();
            } else if (const auto *rasterPtr = std::get_if<MetalRasterStep>(&step)) {
                const auto   &raster  = *rasterPtr;
                auto          encoder = std::make_unique<MetalGraphicsEncoder>(device, command);
                RenderingInfo info;
                info.renderArea = {{0, 0}, raster.extent};
                info.numColors  = raster.colorCount;
                for (uint32_t i = 0; i < raster.colorCount; ++i) {
                    info.colors[i].image      = raster.colors[i].image;
                    info.colors[i].loadOp     = raster.colors[i].load;
                    info.colors[i].storeOp    = raster.colors[i].store;
                    info.colors[i].clearValue = raster.colors[i].clear;
                }
                if (raster.depth) {
                    info.depthStencil.image        = raster.depth;
                    info.depthStencil.depthLoadOp  = raster.depthLoad;
                    info.depthStencil.depthStoreOp = raster.depthStore;
                    info.depthStencil.clearValue   = raster.depthClear;
                }
                const auto begun = encoder->TryBeginRendering(info, raster.resolves);
                if (!begun.Succeeded()) {
                    encodeError = FrameError{FrameErrorCode::ENCODE_FAILED, "Metal raster encoder creation failed", begun.error};
                    break;
                }
                for (const auto &draw : raster.draws) {
                    encoder->BindPipeline(draw.pipeline.Get());
                    const auto scissor = draw.scissor.extent.width && draw.scissor.extent.height ? draw.scissor : Rect2D{{0, 0}, raster.extent};
                    encoder->SetScissor(1, &scissor);
                    for (const auto &set : draw.sets)
                        encoder->BindResourceGroup(set.set, set.group.Get(), static_cast<uint32_t>(set.dynamicOffsets.size()),
                                                   set.dynamicOffsets.data());
                    if (!draw.vertexBuffers.empty())
                        encoder->BindVertexBuffers(0, static_cast<uint32_t>(draw.vertexBuffers.size()), draw.vertexBuffers.data());
                    if (draw.isIndexed)
                        encoder->BindIndexBuffer(draw.indexBuffer, draw.indexOffset, draw.indexType);
                    if (draw.indirectBuffer) {
                        if (draw.isIndexed)
                            encoder->DrawIndexedIndirect(draw.indirectBuffer, draw.indirectOffset, draw.indirectDrawCount, draw.indirectStride);
                        else
                            encoder->DrawIndirect(draw.indirectBuffer, draw.indirectOffset, draw.indirectDrawCount, draw.indirectStride);
                    } else if (draw.isIndexed) {
                        encoder->DrawIndexed(draw.indexed);
                    } else {
                        encoder->Draw(draw.command);
                    }
                }
                encoder->EndRendering();
            } else if (const auto *compute = std::get_if<MetalComputeStep>(&step)) {
                auto encoder = command->CreateComputeEncoder();
                encoder->BindPipeline(compute->pipeline.Get());
                for (const auto &set : compute->sets)
                    encoder->BindResourceGroup(set.set, set.group.Get(), static_cast<uint32_t>(set.dynamicOffsets.size()), set.dynamicOffsets.data());
                if (compute->indirectBuffer)
                    encoder->DispatchIndirect(compute->indirectBuffer, compute->indirectOffset);
                else
                    encoder->Dispatch(compute->groupsX, compute->groupsY, compute->groupsZ);
            } else if (const auto *custom = std::get_if<MetalCustomStep>(&step)) {
                FrameCustomPassContext context{*command, std::span<Image *const>(custom->images), std::span<Buffer *const>(custom->buffers)};
                if (auto result = custom->encoder->Encode(context); auto *error = std::get_if<FrameError>(&result)) {
                    encodeError = std::move(*error);
                    break;
                }
            }
            command->ClearStepAliasFences();
            if (command->GetRecordingError().code != GpuErrorCode::NONE)
                break;
        }
        command->ClearStepAliasFences();
        return encodeError;
    }
} // namespace sky::aurora
