//
// Created on 2026/10/17.
//

#include "graph/FrameComposer.h"
#include "frame/ViewportMapping.h"
#include <algorithm>
#include <aurora/rdg/DeviceFrameContext.h>
#include <aurora/rhi/Device.h>
#include <bit>
#include <cmath>
#include <cstring>
#include <numeric>
#include <set>

namespace sky::aurora {
    FrameOperationResult FrameComposer::CollectImageStatistics(FrameImageStatisticsRequest request)
    {
        constexpr uint64_t budget = 64ull * 1024 * 1024;
        const uint64_t     pixels = uint64_t(request.extent.width) * request.extent.height;
        if (request.feature.Empty() || !request.view.IsValid() || !pixels || request.values.size() > 16)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid image statistics request"};
        if (pixels > budget / 4 || statisticsBytes > budget - pixels * 4 || imageStatistics.size() >= 64)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Image statistics readback budget exhausted"};
        // Reject before importing the readback buffer so a failed copy leaves no unbudgeted allocation.
        if (const auto error = builder.CheckPassCapacity())
            return *error;
        const auto source = builder.GetImageDescriptor(request.image);
        if (!source || source->format != PixelFormat::RGBA8_UNORM || source->samples != SampleCount::X1 ||
            source->extent.width != request.extent.width || source->extent.height != request.extent.height || source->extent.depth != 1 ||
            !source->usage.TestBit(ImageUsageFlagBit::TRANSFER_SRC))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Image statistics require a matching transferable RGBA8_UNORM image"};
        if (std::ranges::any_of(imageStatistics, [&](const auto &entry) {
                return entry.statistics.feature == request.feature && entry.statistics.view == request.view;
            }))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Duplicate image statistics request"};
        Buffer::Descriptor descriptor;
        descriptor.size   = pixels * 4;
        descriptor.usage  = BufferUsageFlagBit::TRANSFER_DST;
        descriptor.memory = device.GetAPI() == API::DX12 ? MemoryType::GPU_TO_CPU : MemoryType::CPU_ONLY;
        BufferPtr buffer(device.CreateBuffer(descriptor));
        if (!buffer)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Image statistics readback allocation failed"};
        const auto imported = builder.Import(buffer, CopyBufferState::HOST_READ, CopyBufferState::HOST_READ, false);
        if (const auto *error = std::get_if<FrameError>(&imported))
            return *error;
        BufferImageCopyPass copy;
        copy.buffer             = std::get<GraphBufferHandle>(imported);
        copy.image              = request.image;
        copy.direction          = ImageCopyDirection::IMAGE_TO_BUFFER;
        copy.region.subRange    = {0, 0, 1, AspectFlagBit::COLOR_BIT};
        copy.region.imageExtent = {request.extent.width, request.extent.height, 1};
        copy.sideEffect         = true;
        const auto copied       = builder.Copy(copy);
        if (const auto *error = std::get_if<FrameError>(&copied))
            return *error;
        FrameImageStatistics statistics;
        statistics.feature = request.feature;
        statistics.view    = request.view;
        statistics.extent  = request.extent;
        statistics.values  = std::move(request.values);
        imageStatistics.push_back({std::move(statistics), std::move(buffer)});
        statisticsBytes += pixels * 4;
        return FrameOperationComplete{};
    }

    std::vector<PendingImageStatistics> FrameComposer::TakeImageStatistics()
    {
        statisticsBytes = 0;
        std::vector<PendingImageStatistics> result;
        result.swap(imageStatistics);
        return result;
    }

    namespace {
        bool SupportedResource(ShaderResourceType type, bool compute)
        {
            switch (type) {
            case ShaderResourceType::UNIFORM_BUFFER:
            case ShaderResourceType::UNIFORM_BUFFER_DYNAMIC:
            case ShaderResourceType::SAMPLED_IMAGE:
            case ShaderResourceType::SAMPLER: return true;
            case ShaderResourceType::INPUT_ATTACHMENT: return !compute;
            case ShaderResourceType::STORAGE_BUFFER:
            case ShaderResourceType::STORAGE_BUFFER_DYNAMIC:
            case ShaderResourceType::STORAGE_IMAGE: return compute;
            default: return false;
            }
        }
    } // namespace
    std::optional<FrameError> ValidateFrameShader(const RenderTechniqueData &source)
    {
        const auto invalid = [](const char *message) { return FrameError{FrameErrorCode::INVALID_ARGUMENT, message}; };
        const bool compute = source.compute != nullptr;
        if ((compute ? source.vertex || source.fragment : !source.vertex || !source.fragment) || !source.reflection.pushConstants.empty()) {
            return invalid("Technique requires complete graphics or compute artifacts exclusively");
        }
        ShaderReflection linked;
        std::string      message;
        for (const auto &artifact : {source.vertex, source.fragment, source.compute}) {
            if (artifact && (!ValidateShaderArtifact(*artifact, message) || !MergeShaderReflections(artifact->reflection, linked, message))) {
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, std::move(message)};
            }
        }
        for (const auto &policy : source.bindingPolicies) {
            auto found = std::find_if(linked.resources.begin(), linked.resources.end(),
                                      [&](const auto &resource) { return resource.set == policy.set && resource.binding == policy.binding; });
            if (found == linked.resources.end() || found->type != ShaderResourceType::UNIFORM_BUFFER ||
                policy.type != ShaderResourceType::UNIFORM_BUFFER_DYNAMIC)
                return invalid("Invalid technique binding policy");
            found->type = policy.type;
        }
        if (ShaderReflectionFingerprint(linked) != ShaderReflectionFingerprint(source.reflection))
            return invalid("Technique reflection does not match its stage artifacts");
        std::set<std::pair<uint32_t, uint32_t>> resources, blocks;
        for (const auto &resource : source.reflection.resources) {
            if (resource.set >= MAX_SHADER_SETS || resource.count != 1 || resource.descriptorArray ||
                !resources.emplace(resource.set, resource.binding).second)
                return invalid("Technique resource declarations require unique scalar Global/Pass/Batch bindings");
            if (!SupportedResource(resource.type, compute) &&
                !(resource.type == ShaderResourceType::STORAGE_BUFFER && resource.access == ShaderResourceAccess::READ_ONLY &&
                  resource.bufferKind == ShaderBufferKind::STRUCTURED && resource.elementStride)) {
                return invalid("Unsupported technique resource binding type");
            }
        }
        for (const auto &block : source.reflection.blocks) {
            const auto resource = std::find_if(source.reflection.resources.begin(), source.reflection.resources.end(),
                                               [&](const auto &item) { return item.set == block.set && item.binding == block.binding; });
            if (!block.size || resource == source.reflection.resources.end() ||
                (resource->type != ShaderResourceType::UNIFORM_BUFFER && resource->type != ShaderResourceType::UNIFORM_BUFFER_DYNAMIC) ||
                !blocks.emplace(block.set, block.binding).second)
                return invalid("Technique block has no matching uniform resource");
            if (std::ranges::any_of(block.members, [&](const auto &member) {
                    return !member.size || member.offset > block.size || member.size > block.size - member.offset;
                })) {
                return invalid("Technique uniform member exceeds its reflected block");
            }
        }
        for (const auto &resource : source.reflection.resources)
            if ((resource.type == ShaderResourceType::UNIFORM_BUFFER || resource.type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC) &&
                !blocks.contains({resource.set, resource.binding}))
                return invalid("Technique uniform resource requires a reflected block");
        return {};
    }
    std::variant<FrameError, ShaderPtr> CreateFrameShader(Device &device, const RenderTechniqueData &source)
    {
        if (const auto error = ValidateFrameShader(source))
            return *error;
        const bool compute = source.compute != nullptr;
        if (source.backend != device.GetAPI()) {
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Shader artifact backend does not match the active device"};
        }
        const auto function = [&](ShaderStageFlagBit stage, const ShaderStageArtifactPtr &artifact) {
            ShaderFunction::Descriptor desc{};
            desc.stage    = stage;
            desc.artifact = artifact;
            return ShaderFunctionPtr(device.CreateShaderFunction(desc));
        };
        const auto vs = compute ? ShaderFunctionPtr{} : function(ShaderStageFlagBit::VS, source.vertex);
        const auto fs = compute ? ShaderFunctionPtr{} : function(ShaderStageFlagBit::FS, source.fragment);
        const auto cs = compute ? function(ShaderStageFlagBit::CS, source.compute) : ShaderFunctionPtr{};
        if (compute ? !cs : !vs || !fs) {
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Shader function creation failed"};
        }
        Shader::Descriptor desc{};
        desc.vs = vs.Get();
        desc.ps = fs.Get();
        if (compute) {
            desc.cs = cs.Get();
        }
        desc.reflection       = &source.reflection;
        desc.bindingPolicies  = source.bindingPolicies;
        desc.parameterAliases = source.parameterAliases;
        desc.specialization   = &source.specialization;
        ShaderPtr shader(device.CreateShader(desc));
        if (!shader)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Shader layout creation failed"};
        return shader;
    }
    bool FrameSamplerCache::Key::operator<(const Key &other) const noexcept
    {
        return std::tie(magFilter, minFilter, mipmapMode, addressModeU, addressModeV, addressModeW, minLodBits, maxLodBits, maxAnisotropyBits,
                        anisotropyEnable) <
               std::tie(other.magFilter, other.minFilter, other.mipmapMode, other.addressModeU, other.addressModeV, other.addressModeW,
                        other.minLodBits, other.maxLodBits, other.maxAnisotropyBits, other.anisotropyEnable);
    }

    std::variant<FrameError, SamplerPtr> FrameSamplerCache::Acquire(Device &device, uint64_t deviceEpoch, const Sampler::Descriptor &desc)
    {
        if (owner != &device || epoch != deviceEpoch) {
            entries.clear();
            lru.clear();
            owner = &device;
            epoch = deviceEpoch;
        }
        const auto  floatBits     = [](float v) { return std::bit_cast<uint32_t>(v == 0.f ? 0.f : v); };
        const float effectiveAniso = desc.anisotropyEnable ? desc.maxAnisotropy : 0.f;
        const bool  cacheable     = std::isfinite(desc.minLod) && std::isfinite(desc.maxLod) && std::isfinite(effectiveAniso);
        const Key   key{desc.magFilter,       desc.minFilter,           desc.mipmapMode,           desc.addressModeU,   desc.addressModeV,
                      desc.addressModeW,    floatBits(desc.minLod),   floatBits(desc.maxLod),    floatBits(effectiveAniso), desc.anisotropyEnable};
        if (cacheable) {
            if (const auto found = entries.find(key); found != entries.end()) {
                lru.splice(lru.begin(), lru, found->second);
                return found->second->second;
            }
        }
        SamplerPtr sampler(device.CreateSampler(desc));
        if (!sampler)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Feature sampler creation failed"};
        if (cacheable) {
            constexpr size_t kMaxEntries = 1024;
            if (entries.size() >= kMaxEntries && !lru.empty()) {
                entries.erase(lru.back().first);
                lru.pop_back();
            }
            lru.emplace_front(key, sampler);
            entries.emplace(key, lru.begin());
        }
        return sampler;
    }

    void FrameSamplerCache::Clear() noexcept
    {
        entries.clear();
        lru.clear();
        owner = nullptr;
        epoch = 0;
    }

    FrameComposer::FrameComposer(Device                 &device,
                                 DeviceFrameContext     &context,
                                 FrameGraphBuilder      &builder,
                                 const FrameBuildInputs &inputs,
                                 FrameSamplerCache      *samplers)
        : device(device), context(context), builder(builder), inputs(inputs), externalSamplers(samplers)
    {
    }
    void FrameComposer::AddImage(RenderResourceKey key, GraphImageHandle image)
    {
        images.emplace(key, image);
    }
    std::optional<GraphImageHandle> FrameComposer::ResolveImage(const RenderResourceKey &key) const
    {
        const auto found = images.find(key);
        return found == images.end() ? std::optional<GraphImageHandle>{} : found->second;
    }
    void FrameComposer::AddOutput(FrameRenderTarget target, bool sampleable)
    {
        target.logicalToClip = ViewportMapping{target.output.extent, target.transform}.ClipTransform();
        if (device.GetAPI() == API::DX12 || device.GetAPI() == API::METAL) {
            target.logicalToClip.v[1] *= -1;
            target.logicalToClip.v[5] *= -1;
        }
        outputs.push_back({target, sampleable});
    }
    const FrameBuildInputs &FrameComposer::GetInputs() const
    {
        return inputs;
    }
    std::optional<FrameRenderTarget> FrameComposer::GetOutput(ViewportId id) const
    {
        const auto found = std::find_if(outputs.begin(), outputs.end(), [&](const auto &output) { return output.target.output.viewport == id; });
        return found == outputs.end() ? std::optional<FrameRenderTarget>{} : found->target;
    }
    std::optional<GraphImageHandle> FrameComposer::ResolveViewOutput(ViewOutputRef ref) const
    {
        const auto found = std::find_if(outputs.begin(), outputs.end(), [&](const auto &output) {
            return output.sampleable && output.target.exportRequested && output.target.output.viewport == ref.viewport &&
                   output.target.revision == ref.revision;
        });
        return found == outputs.end() ? std::optional<GraphImageHandle>{} : found->target.color;
    }
    std::variant<FrameError, ShaderPtr> FrameComposer::CreateShader(const RenderTechniqueData &source)
    {
        return CreateFrameShader(device, source);
    }
    std::variant<FrameError, SamplerPtr> FrameComposer::CreateSampler(const Sampler::Descriptor &desc)
    {
        auto &cache = externalSamplers ? *externalSamplers : localSamplers;
        return cache.Acquire(device, inputs.lease.context.deviceEpoch, desc);
    }
    std::variant<FrameError, RasterBufferRange>
    FrameComposer::Upload(std::span<const std::byte> bytes, BufferUsageFlags usage, uint64_t requestedAlignment)
    {
        if (bytes.empty() || bytes.size() % 4 ||
            !(usage & (BufferUsageFlagBit::VERTEX | BufferUsageFlagBit::INDEX | BufferUsageFlagBit::STORAGE)) || requestedAlignment > 65536u)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Feature uploads require aligned vertex/index/storage bytes"};

        const uint64_t deviceStorageAlign = std::max<uint64_t>(4u, device.GetCapability().minStorageBufferOffsetAlignment);
        const uint64_t baseAlign          = usage.TestBit(BufferUsageFlagBit::STORAGE) ? std::max<uint64_t>(64u, deviceStorageAlign) : 16u;
        uint64_t       align              = baseAlign;
        if (requestedAlignment > 1) {
            const uint64_t g = std::gcd(baseAlign, requestedAlignment);
            if (baseAlign / g > 65536u / requestedAlignment)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Feature upload alignment exceeds supported page alignment"};
            align = (baseAlign / g) * requestedAlignment;
        }
        const auto alignUp = [](uint64_t value, uint64_t step) -> std::optional<uint64_t> {
            if (step <= 1)
                return value;
            const uint64_t rem = value % step;
            if (!rem)
                return value;
            const uint64_t add = step - rem;
            if (value > UINT64_MAX - add)
                return {};
            return value + add;
        };

        constexpr uint64_t         kDefaultUploadPageSize = 512ull * 1024;
        constexpr uint64_t         kLargePageGranularity  = 64ull * 1024;
        constexpr BufferUsageFlags kUploadPageUsage       = BufferUsageFlagBit::VERTEX | BufferUsageFlagBit::INDEX | BufferUsageFlagBit::STORAGE |
                                                            BufferUsageFlagBit::TRANSFER_DST | BufferUsageFlagBit::TRANSFER_SRC;

        bool     reusePage        = false;
        uint64_t alignedGpuOffset = 0;
        if (activeUploadPage) {
            const auto aligned = alignUp(activeUploadPage->gpuOffset, align);
            if (aligned && *aligned <= activeUploadPage->capacity && bytes.size() <= activeUploadPage->capacity - *aligned) {
                reusePage        = true;
                alignedGpuOffset = *aligned;
            }
        }

        const bool canExtendTail =
            reusePage && builder.CanExtendTailBufferCopy(activeUploadPage->stagingBuffer, activeUploadPage->gpuBuffer,
                                                         activeUploadPage->lastStagingEnd, activeUploadPage->gpuOffset);
        uint64_t coalescePad = 0;
        if (canExtendTail && activeUploadPage->gpuOffset < alignedGpuOffset) {
            const uint64_t pad       = alignedGpuOffset - activeUploadPage->gpuOffset;
            const auto     available = context.AvailableFrameBufferBytes(inputs.lease, FrameBufferKind::STAGING, 1);
            if (const auto *availBytes = std::get_if<uint64_t>(&available); availBytes && pad <= 4096 && *availBytes >= pad + bytes.size()) {
                constexpr std::array<std::byte, 256> kZeros{};
                uint64_t                             remaining  = pad;
                uint64_t                             expected   = activeUploadPage->lastStagingEnd;
                bool                                 contiguous = true;
                while (remaining > 0) {
                    const uint64_t chunk  = std::min<uint64_t>(remaining, kZeros.size());
                    auto           padded = context.WriteFrameBuffer(inputs.lease, FrameBufferKind::STAGING, std::span{kZeros}.first(chunk), 1);
                    if (const auto *error = std::get_if<FrameError>(&padded))
                        return *error;
                    const auto &padSlice = std::get<FrameBufferSlice>(padded);
                    if (padSlice.buffer.Get() != activeUploadPage->stagingRaw || padSlice.offset != expected) {
                        contiguous = false;
                        break;
                    }
                    expected += padSlice.size;
                    remaining -= chunk;
                }
                if (contiguous)
                    coalescePad = pad;
            }
        }

        auto written = context.WriteFrameBuffer(inputs.lease, FrameBufferKind::STAGING, bytes, canExtendTail ? 1u : 4u);
        if (const auto *error = std::get_if<FrameError>(&written))
            return *error;
        const auto &slice   = std::get<FrameBufferSlice>(written);
        auto        staging = builder.Import(slice.buffer, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true);
        if (const auto *error = std::get_if<FrameError>(&staging))
            return *error;
        const auto stagingHandle = std::get<GraphBufferHandle>(staging);

        if (!reusePage) {
            uint64_t pageSize = kDefaultUploadPageSize;
            if (bytes.size() > pageSize) {
                const auto rounded = alignUp(bytes.size(), kLargePageGranularity);
                if (!rounded)
                    return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Feature upload page size overflow"};
                pageSize = *rounded;
            }
            Buffer::Descriptor desc;
            desc.size   = pageSize;
            desc.usage  = kUploadPageUsage;
            desc.memory = MemoryType::GPU_ONLY;
            auto target = builder.CreateTransient(desc);
            if (const auto *error = std::get_if<FrameError>(&target))
                return *error;
            const auto handle = std::get<GraphBufferHandle>(target);
            auto       copied = builder.Copy(BufferCopyPass{stagingHandle, handle, slice.offset, 0, slice.size});
            if (const auto *error = std::get_if<FrameError>(&copied))
                return *error;
            ++uploadPagesCount;
            ++uploadCopyCount;
            uploadBytesTotal += bytes.size();
            const uint64_t newRemaining = pageSize - slice.size;
            const uint64_t oldRemaining = activeUploadPage ? (activeUploadPage->capacity - activeUploadPage->gpuOffset) : 0;
            if (!activeUploadPage || newRemaining >= oldRemaining)
                activeUploadPage = UploadPage{handle, stagingHandle, slice.buffer.Get(), pageSize, slice.size, slice.offset + slice.size};
            return RasterBufferRange{handle, 0, slice.size};
        }

        const bool coalesced = canExtendTail && stagingHandle == activeUploadPage->stagingBuffer &&
                               slice.offset == activeUploadPage->lastStagingEnd + coalescePad &&
                               builder.TryExtendTailBufferCopy(activeUploadPage->stagingBuffer, activeUploadPage->gpuBuffer,
                                                               activeUploadPage->lastStagingEnd, activeUploadPage->gpuOffset,
                                                               coalescePad + slice.size);
        if (!coalesced) {
            auto copied = builder.Copy(BufferCopyPass{stagingHandle, activeUploadPage->gpuBuffer, slice.offset, alignedGpuOffset, slice.size});
            if (const auto *error = std::get_if<FrameError>(&copied))
                return *error;
            ++uploadCopyCount;
        }
        uploadBytesTotal += bytes.size();
        activeUploadPage->stagingBuffer  = stagingHandle;
        activeUploadPage->stagingRaw     = slice.buffer.Get();
        activeUploadPage->gpuOffset      = alignedGpuOffset + slice.size;
        activeUploadPage->lastStagingEnd = slice.offset + slice.size;
        return RasterBufferRange{activeUploadPage->gpuBuffer, alignedGpuOffset, slice.size};
    }
    std::variant<FrameError, RasterUniformBinding>
    FrameComposer::WriteUniform(uint32_t set, uint32_t binding, std::span<const std::byte> bytes, ShaderResourceType type)
    {
        if (set >= MAX_SHADER_SETS || binding >= 32 ||
            (type != ShaderResourceType::UNIFORM_BUFFER && type != ShaderResourceType::UNIFORM_BUFFER_DYNAMIC))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Uniform allocation requires an explicit uniform binding type"};
        const auto available = context.AvailableFrameBufferBytes(inputs.lease, FrameBufferKind::UNIFORM);
        if (const auto *error = std::get_if<FrameError>(&available))
            return *error;
        if (const auto found = uniformUploads.find(UniformUploadView{set, binding, type, bytes}); found != uniformUploads.end())
            return found->second;
        if (bytes.empty())
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Uniform upload is empty"};
        if (bytes.size() > std::get<uint64_t>(available))
            return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Frame uniform allocation budget exhausted"};
        auto written = context.WriteFrameBuffer(inputs.lease, FrameBufferKind::UNIFORM, bytes);
        if (const auto *error = std::get_if<FrameError>(&written))
            return *error;
        const auto &slice   = std::get<FrameBufferSlice>(written);
        const bool  dynamic = type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC;
        if (dynamic && slice.offset > UINT32_MAX)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Uniform offset exceeds the dynamic offset range"};
        auto imported = builder.Import(slice.buffer, CopyBufferState::HOST_WRITE, CopyBufferState::HOST_WRITE, true);
        if (const auto *error = std::get_if<FrameError>(&imported))
            return *error;
        RasterUniformBinding result{set,
                                    binding,
                                    {std::get<GraphBufferHandle>(imported), dynamic ? 0 : slice.offset, bytes.size()},
                                    dynamic ? static_cast<uint32_t>(slice.offset) : 0};
        if (uniformUploads.size() < 1024)
            uniformUploads.emplace(UniformUploadKey{set, binding, type, {bytes.begin(), bytes.end()}}, result);
        return result;
    }
    bool FrameComposer::ParameterGroupLess::operator()(const ParameterGroupKey &a, const ParameterGroupKey &b) const
    {
        if (a.shader.Get() != b.shader.Get())
            return std::less<const Shader *>{}(a.shader.Get(), b.shader.Get());
        if (a.set != b.set)
            return a.set < b.set;
        if (a.fields != b.fields)
            return a.fields < b.fields;
        return FrameBindingGroupLess{}(a.resources.get(), b.resources.get());
    }
    std::variant<FrameError, FrameBindingGroupUse>
    FrameComposer::MaterializeParameters(ShaderPtr shader, uint32_t set, const ShaderParameterTransactionState &state, RasterBindingDraft resources)
    {
        if (!shader || shader->GetDevice() != &device || set >= MAX_SHADER_SETS)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid parameter group shader/set"};
        const auto available = context.AvailableFrameBufferBytes(inputs.lease, FrameBufferKind::UNIFORM);
        if (const auto *error = std::get_if<FrameError>(&available))
            return *error;
        FrameBindingGroupUse resourceKey;
        if (auto error = ValidateParameterResources(shader, set, state, resources, &resourceKey))
            return *error;
        ParameterGroupKey cacheKey{shader, set, state.fields, resourceKey.group};
        if (const auto entry = parameterGroups.find(cacheKey); entry != parameterGroups.end()) {
            auto result = entry->second;
            if (resourceKey.group) {
                const auto &buffers = resourceKey.group->GetData().buffers;
                std::erase_if(result.bufferUses, [&](const auto &use) {
                    return std::ranges::any_of(buffers, [&](const auto &buffer) { return buffer.binding == use.binding; });
                });
            }
            result.bufferUses.insert(result.bufferUses.end(), resourceKey.bufferUses.begin(), resourceKey.bufferUses.end());
            result.imageUses = resourceKey.imageUses;
            return result;
        }
        // Parameters were already validated above; materialize directly without re-validating.
        ShaderParameterTransaction                   update(*shader, set, state);
        std::shared_ptr<const ShaderParameterPacket> packet;
        if (!update.Finalize(packet))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, update.GetError()};
        for (const auto &uniform : packet->uniforms) {
            const auto allocated = WriteUniform(set, uniform.binding, uniform.bytes, uniform.type);
            if (const auto *error = std::get_if<FrameError>(&allocated))
                return *error;
            resources.uniforms.push_back(std::get<RasterUniformBinding>(allocated));
        }
        RasterDraw staged;
        staged.shader          = std::move(shader);
        const auto stagedBound = SetRasterBindings(staged, std::move(resources));
        if (const auto *error = std::get_if<FrameError>(&stagedBound))
            return *error;
        auto result = std::move(staged.groups[set]);
        if (result.group) {
            if (const auto found = internedGroups.find(result.group); found != internedGroups.end())
                result.group = found->second;
            else if (internedGroups.size() < 2048)
                internedGroups.emplace(result.group, result.group);
        }
        if (parameterGroups.size() < 1024)
            parameterGroups.emplace(std::move(cacheKey), result);
        return result;
    }
    std::variant<FrameError, FrameBindingGroupUse>
    FrameComposer::InternBindingGroup(ShaderPtr shader, uint32_t set, RasterBindingDraft resources)
    {
        if (!shader || shader->GetDevice() != &device || set >= MAX_SHADER_SETS)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid binding group shader/set"};
        auto built = FrameGraphServices::InternBindingGroup(std::move(shader), set, std::move(resources));
        if (const auto *error = std::get_if<FrameError>(&built))
            return *error;
        auto &result = std::get<FrameBindingGroupUse>(built);
        if (result.group) {
            if (const auto found = internedGroups.find(result.group); found != internedGroups.end())
                result.group = found->second;
            else if (internedGroups.size() < 2048)
                internedGroups.emplace(result.group, result.group);
        }
        return std::move(result);
    }
    void FrameComposer::SetPreparedView(const PreparedViewData *prepared, const PreparedRasterIndex *index)
    {
        view        = prepared;
        rasterIndex = index;
    }
    std::variant<FrameError, std::vector<ResolvedRasterDraw>>
    FrameComposer::ResolveDraws(Name tag, Rect2D scissor, PreparedDrawList list, const ShaderVariant *pipelineValues)
    {
        if (!view || !rasterIndex)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Prepared draws require an active BuildView snapshot"};
        if (tag.Empty() || list >= PreparedDrawList::END)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Scene queue requires a Tag and a known draw list"};
        const auto         &packets  = list == PreparedDrawList::VISIBLE ? view->draws : view->shadowCasters;
        const auto          skinning  = view->skinning ? std::span<const std::shared_ptr<const RenderSkinningData>>{*view->skinning}
                                                       : std::span<const std::shared_ptr<const RenderSkinningData>>{};
        const auto          instances = view->instances ? std::span<const std::shared_ptr<const RenderInstanceData>>{*view->instances}
                                                        : std::span<const std::shared_ptr<const RenderInstanceData>>{};
        const ShaderVariant empty;
        auto resolved = ResolvePreparedRaster(device, context, inputs.lease, builder, view->view.scene, packets, skinning, *rasterIndex, tag, scissor,
                                              pipelineValues ? *pipelineValues : empty, instances);
        if (const auto *error = std::get_if<FrameError>(&resolved))
            return *error;
        return std::move(std::get<PreparedRasterView>(resolved).draws);
    }
    std::variant<FrameError, GraphBufferHandle> FrameComposer::CreateBuffer(const Buffer::Descriptor &desc)
    {
        return builder.CreateTransient(desc);
    }
    std::variant<FrameError, GraphBufferHandle>
    FrameComposer::ImportBuffer(BufferPtr buffer, CopyBufferState initial, CopyBufferState final, bool initialized)
    {
        if (!buffer || buffer->GetDevice() != &device)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Imported feature buffer belongs to another device"};
        return builder.Import(std::move(buffer), initial, final, initialized);
    }
    std::variant<FrameError, GraphImageHandle> FrameComposer::CreateImage(const Image::Descriptor &desc)
    {
        return builder.CreateTransient(desc);
    }
    DeviceCapability FrameComposer::GetDeviceCapability() const noexcept
    {
        return device.GetCapability();
    }
    std::optional<Image::Descriptor> FrameComposer::GetImageDescriptor(GraphImageHandle image) const noexcept
    {
        return builder.GetImageDescriptor(image);
    }
    bool FrameComposer::IsTransientImage(GraphImageHandle image) const noexcept
    {
        return builder.IsTransientImage(image);
    }
    std::variant<FrameError, FramePersistentImage> FrameComposer::CreatePersistentImage(const Image::Descriptor &desc)
    {
        if (!desc.extent.width || !desc.extent.height || !desc.extent.depth || !desc.mipLevels || !desc.arrayLayers ||
            desc.format == PixelFormat::UNDEFINED || !desc.usage.TestBit(ImageUsageFlagBit::SAMPLED))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Persistent image requires valid sampled storage"};
        if (desc.memory != MemoryType::GPU_ONLY || desc.usage.TestBit(ImageUsageFlagBit::TRANSIENT))
            return FrameError{FrameErrorCode::UNSUPPORTED, "Persistent image requires non-transient device storage"};
        ImagePtr image(device.CreateImage(desc));
        if (!image)
            return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Persistent image allocation failed"};
        auto tracked = context.TrackOwnedResource(FrameResource{image}, ImageLayout::UNDEFINED);
        if (const auto *error = std::get_if<FrameError>(&tracked))
            return *error;
        return FramePersistentImage{std::move(image), std::move(std::get<std::shared_ptr<const FrameResourceTracking>>(tracked)),
                                    context.GetIdentity()};
    }
    std::variant<FrameError, FrameImportedImage> FrameComposer::ImportPersistentImage(const FramePersistentImage &persistent, ImageLayout finalLayout)
    {
        if (const auto error = ValidateImageBoundaryState(ImageBoundaryState{finalLayout}, 1, true))
            return *error;
        if (!persistent.image || !persistent.tracking || persistent.image->GetDevice() != &device)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Persistent image requires its original device and tracking owner"};
        if (persistent.context != context.GetIdentity())
            return FrameError{FrameErrorCode::WRONG_CONTEXT, "Persistent image belongs to another frame context"};
        const auto tracked = context.GetResourceState(FrameResource{persistent.image});
        if (const auto *error = std::get_if<FrameError>(&tracked))
            return *error;
        const auto &accepted = std::get<FrameResourceStateSnapshot>(tracked).accepted;
        const auto *initial  = std::get_if<ImageBoundaryState>(&accepted.state);
        if (!initial)
            return FrameError{FrameErrorCode::INVALID_STATE, "Persistent image has no image boundary state"};
        FrameGraphImage image;
        image.image      = persistent.image;
        image.descriptor = persistent.image->GetDescriptor();
        image.initial    = *initial;
        image.final      = finalLayout;
        if (!accepted.imageContents)
            return FrameError{FrameErrorCode::INVALID_STATE, "Persistent image has no tracked content state"};
        image.initializedContents = accepted.imageContents;
        const auto contents       = ResolveInitializedImageContents(image);
        if (const auto *error = std::get_if<FrameError>(&contents))
            return *error;
        const auto &resolved = std::get<ResolvedImageContents>(contents);
        const bool  initialized =
            resolved.ranges.size() == 1 && resolved.ranges.front().begin == 0 && resolved.ranges.front().end == resolved.subresourceOffsets.back();
        const auto imported = builder.Import(std::move(image));
        if (const auto *error = std::get_if<FrameError>(&imported))
            return *error;
        const auto retained = builder.KeepAlive(persistent.tracking);
        if (const auto *error = std::get_if<FrameError>(&retained))
            return *error;
        return FrameImportedImage{std::get<GraphImageHandle>(imported), initialized};
    }
    FrameOperationResult FrameComposer::Copy(BufferCopyPass pass)
    {
        return builder.Copy(pass);
    }
    FrameOperationResult FrameComposer::Copy(BufferImageCopyPass pass)
    {
        return builder.Copy(pass);
    }
    FrameOperationResult FrameComposer::Raster(FrameRasterPass pass)
    {
        return builder.Raster(std::move(pass));
    }
    FrameOperationResult FrameComposer::Compute(FrameComputePass pass)
    {
        return builder.Compute(std::move(pass));
    }
    FrameOperationResult FrameComposer::Custom(FrameCustomPass pass)
    {
        return builder.Custom(std::move(pass));
    }
    FrameOperationResult FrameComposer::ClearImage(ClearImagePass pass)
    {
        return builder.ClearImage(std::move(pass));
    }
    FrameOperationResult FrameComposer::Export(GraphBufferExport value)
    {
        return builder.Export(value);
    }
    FrameOperationResult FrameComposer::Export(GraphImageHandle value)
    {
        const auto result = builder.Export(value);
        if (std::holds_alternative<FrameOperationComplete>(result))
            for (auto &output : outputs)
                if (output.target.color == value)
                    output.target.exportRequested = true;
        return result;
    }
} // namespace sky::aurora
