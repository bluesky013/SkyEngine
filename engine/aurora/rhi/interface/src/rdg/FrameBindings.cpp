//
// Created on 2026/10/27.
//

#include <aurora/rdg/FrameBindings.h>

#include <algorithm>
#include <functional>
#include <initializer_list>
#include <map>
#include <tuple>

namespace sky::aurora {
    namespace {
        FrameError InvalidBindingGroup(const char *message)
        {
            return {FrameErrorCode::INVALID_ARGUMENT, message};
        }
        template <class Binding>
        const Binding *FindBinding(const std::vector<Binding> &bindings, uint32_t binding)
        {
            const auto found = std::ranges::find_if(bindings, [&](const auto &value) { return value.binding == binding; });
            return found == bindings.end() ? nullptr : &*found;
        }
        bool FitsBindingBudget(std::initializer_list<size_t> counts)
        {
            uint32_t remaining = MAX_SHADER_SETS * 32;
            for (const auto count : counts) {
                if (count > remaining)
                    return false;
                remaining -= static_cast<uint32_t>(count);
            }
            return true;
        }
        FrameOperationResult FreezeGroups(ShaderPtr shader, ComputeBindingDraft draft, FrameBindingGroups &out)
        {
            if (!shader)
                return InvalidBindingGroup("Binding groups require a shader layout owner");
            if (!FitsBindingBudget({draft.buffers.size(), draft.images.size(), draft.samplers.size()}))
                return InvalidBindingGroup("Binding group declaration budget exceeded");
            bool       occupied[MAX_SHADER_SETS][32]{};
            const auto occupy = [&](uint32_t set, uint32_t binding) {
                if (set >= MAX_SHADER_SETS || binding >= 32 || occupied[set][binding])
                    return false;
                occupied[set][binding] = true;
                return true;
            };
            std::array<FrameBindingGroupData, MAX_SHADER_SETS> data;
            FrameBindingGroups                                 groups;
            for (uint32_t set = 0; set < MAX_SHADER_SETS; ++set) {
                data[set].layoutOwner = shader;
                data[set].set         = set;
            }
            for (auto &binding : draft.buffers) {
                if (!occupy(binding.set, binding.binding) || binding.kind >= FrameBufferBindingKind::END || binding.access >= FrameAccessMode::END)
                    return InvalidBindingGroup("Invalid or duplicate buffer group binding");
                data[binding.set].buffers.push_back(
                    {binding.binding, binding.range, binding.kind, binding.resourceAccess, binding.bufferKind, binding.elementStride});
                if (binding.dynamicOffset || binding.access != FrameAccessMode::READ)
                    groups[binding.set].bufferUses.push_back({binding.binding, binding.dynamicOffset, binding.access});
            }
            for (auto &binding : draft.images) {
                if (!occupy(binding.set, binding.binding) || binding.kind >= FrameImageBindingKind::END || binding.access >= FrameAccessMode::END)
                    return InvalidBindingGroup("Invalid or duplicate image group binding");
                data[binding.set].images.push_back({binding.binding, binding.image, binding.view, binding.kind});
                if (binding.access != FrameAccessMode::READ)
                    groups[binding.set].imageUses.push_back({binding.binding, binding.access});
            }
            for (auto &binding : draft.samplers) {
                if (!occupy(binding.set, binding.binding))
                    return InvalidBindingGroup("Invalid or duplicate sampler group binding");
                data[binding.set].samplers.push_back({binding.binding, std::move(binding.sampler)});
            }
            for (uint32_t set = 0; set < MAX_SHADER_SETS; ++set)
                if (!data[set].buffers.empty() || !data[set].images.empty() || !data[set].samplers.empty())
                    groups[set].group = std::make_shared<const FrameBindingGroup>(std::move(data[set]));
            if (const auto error = ValidateBindingGroups(shader.Get(), groups))
                return *error;
            out = std::move(groups);
            return FrameOperationComplete{};
        }
    } // namespace

    FrameBindingGroupData FrameBindingGroup::Canonicalize(FrameBindingGroupData data)
    {
        const auto less = [](const auto &left, const auto &right) { return left.binding < right.binding; };
        std::sort(data.buffers.begin(), data.buffers.end(), less);
        std::sort(data.images.begin(), data.images.end(), less);
        std::sort(data.samplers.begin(), data.samplers.end(), less);
        return data;
    }

    std::optional<FrameError> ValidateBindingGroups(const Shader *shader, const FrameBindingGroups &groups) noexcept
    {
        for (uint32_t set = 0; set < MAX_SHADER_SETS; ++set) {
            const auto &use = groups[set];
            if (!use.group) {
                if (!use.bufferUses.empty() || !use.imageUses.empty())
                    return InvalidBindingGroup("Binding overrides require a group snapshot");
                continue;
            }
            const auto &data = use.group->GetData();
            if (!shader || data.layoutOwner.Get() != shader || data.set != set)
                return InvalidBindingGroup("Binding group layout owner or set does not match its use");
            bool       occupied[32]{};
            const auto occupy = [&](uint32_t binding) {
                if (binding >= 32 || occupied[binding])
                    return false;
                occupied[binding] = true;
                return true;
            };
            for (const auto &binding : data.buffers)
                if (!occupy(binding.binding) || binding.kind >= FrameBufferBindingKind::END)
                    return InvalidBindingGroup("Invalid or duplicate buffer group binding");
            for (const auto &binding : data.images)
                if (!occupy(binding.binding) || binding.kind >= FrameImageBindingKind::END)
                    return InvalidBindingGroup("Invalid or duplicate image group binding");
            for (const auto &binding : data.samplers)
                if (!occupy(binding.binding))
                    return InvalidBindingGroup("Invalid or duplicate sampler group binding");
            bool bufferOverrides[32]{}, imageOverrides[32]{};
            for (const auto &binding : use.bufferUses) {
                if (binding.binding >= 32 || bufferOverrides[binding.binding] || binding.access >= FrameAccessMode::END ||
                    !FindBinding(data.buffers, binding.binding))
                    return InvalidBindingGroup("Invalid or duplicate buffer group use");
                bufferOverrides[binding.binding] = true;
            }
            for (const auto &binding : use.imageUses) {
                if (binding.binding >= 32 || imageOverrides[binding.binding] || binding.access >= FrameAccessMode::END ||
                    !FindBinding(data.images, binding.binding))
                    return InvalidBindingGroup("Invalid or duplicate image group use");
                imageOverrides[binding.binding] = true;
            }
        }
        return {};
    }

    FrameOperationResult SetRasterBindings(RasterDraw &draw, RasterBindingDraft draft)
    {
        if (!draw.shader)
            return InvalidBindingGroup("Binding groups require a shader layout owner");
        if (!FitsBindingBudget({draft.uniforms.size(), draft.storage.size(), draft.images.size() + draft.inputAttachments.size(),
                                draft.samplers.size()}))
            return InvalidBindingGroup("Binding group declaration budget exceeded");
        ComputeBindingDraft bindings;
        const auto          append = [&](const auto &values, FrameBufferBindingKind kind) {
            for (const auto &value : values) {
                FrameBufferBinding binding;
                binding.set           = value.set;
                binding.binding       = value.binding;
                binding.range         = value.range;
                binding.dynamicOffset = value.dynamicOffset;
                binding.kind          = kind;
                if (draw.shader) {
                    const auto &resources = draw.shader->GetReflection().resources;
                    const auto  resource =
                        std::ranges::find_if(resources, [&](const auto &item) { return item.set == value.set && item.binding == value.binding; });
                    if (resource != resources.end()) {
                        binding.resourceAccess = resource->access;
                        binding.bufferKind     = resource->bufferKind;
                        binding.elementStride  = resource->elementStride;
                    }
                }
                bindings.buffers.push_back(binding);
            }
        };
        append(draft.uniforms, FrameBufferBindingKind::UNIFORM);
        append(draft.storage, FrameBufferBindingKind::STORAGE);
        for (const auto &value : draft.images)
            bindings.images.push_back({value.set, value.binding, value.image, value.view, FrameAccessMode::READ, FrameImageBindingKind::SAMPLED});
        for (const auto &value : draft.inputAttachments)
            bindings.images.push_back(
                {value.set, value.binding, value.image, value.view, FrameAccessMode::READ, FrameImageBindingKind::INPUT_ATTACHMENT});
        bindings.samplers = std::move(draft.samplers);
        return FreezeGroups(draw.shader, std::move(bindings), draw.groups);
    }

    FrameOperationResult SetComputeBindings(FrameComputePass &pass, ComputeBindingDraft draft)
    {
        return FreezeGroups(pass.shader, std::move(draft), pass.groups);
    }

    static ComputeBindingDraft ResolveGroups(const FrameBindingGroups &groups)
    {
        ComputeBindingDraft result;
        for (uint32_t set = 0; set < MAX_SHADER_SETS; ++set) {
            const auto &use = groups[set];
            if (!use.group)
                continue;
            const auto &data = use.group->GetData();
            for (const auto &binding : data.buffers) {
                const auto *useOverride = FindBinding(use.bufferUses, binding.binding);
                result.buffers.push_back({set, binding.binding, binding.range, useOverride ? useOverride->dynamicOffset : 0,
                                          useOverride ? useOverride->access : FrameAccessMode::READ, binding.kind, binding.resourceAccess,
                                          binding.bufferKind, binding.elementStride});
            }
            for (const auto &binding : data.images) {
                const auto *useOverride = FindBinding(use.imageUses, binding.binding);
                result.images.push_back(
                    {set, binding.binding, binding.image, binding.view, useOverride ? useOverride->access : FrameAccessMode::READ, binding.kind});
            }
            for (const auto &binding : data.samplers)
                result.samplers.push_back({set, binding.binding, binding.sampler});
        }
        return result;
    }

    ComputeBindingDraft ResolveComputeBindings(const FrameComputePass &pass)
    {
        return ResolveGroups(pass.groups);
    }

    RasterBindingDraft ResolveRasterBindings(const RasterDraw &draw)
    {
        const auto         bindings = ResolveGroups(draw.groups);
        RasterBindingDraft result;
        for (const auto &binding : bindings.buffers) {
            auto &values = binding.kind == FrameBufferBindingKind::UNIFORM ? result.uniforms : result.storage;
            values.push_back({binding.set, binding.binding, binding.range, binding.dynamicOffset});
        }
        for (const auto &binding : bindings.images) {
            if (binding.kind == FrameImageBindingKind::INPUT_ATTACHMENT)
                result.inputAttachments.push_back({binding.set, binding.binding, binding.image, binding.view});
            else
                result.images.push_back({binding.set, binding.binding, binding.image, binding.view});
        }
        result.samplers = bindings.samplers;
        return result;
    }

    std::optional<FrameError> ValidateFrameFormatFeatures(const FrameGraphData                                      &data,
                                                          const FrameGraphAnalysis                                  &analysis,
                                                          const std::function<PixelFormatFeatureFlags(PixelFormat)> &query)
    {
        if (!query)
            return InvalidBindingGroup("Format capability query is unavailable");
        std::map<PixelFormat, PixelFormatFeatureFlags> cache;
        const auto                                     features = [&](PixelFormat format) {
            const auto [entry, inserted] = cache.try_emplace(format);
            if (inserted)
                entry->second = query(format);
            return entry->second;
        };
        const auto sampling = [&](const Shader &shader, const FrameBindingGroups &groups) -> std::optional<FrameError> {
            const auto &resources = shader.GetReflection().resources;
            for (const auto &image : resources) {
                if (image.type != ShaderResourceType::SAMPLED_IMAGE)
                    continue;
                if (image.set >= MAX_SHADER_SETS || !groups[image.set].group)
                    return InvalidBindingGroup("Missing sampled image binding group");
                const auto &group = groups[image.set].group->GetData();
                const auto *bound = FindBinding(group.images, image.binding);
                if (!bound || bound->image.index >= data.images.size())
                    return InvalidBindingGroup("Missing or out-of-range sampled image binding");
                const auto format = data.images[bound->image.index].descriptor.format;
                if ((format != PixelFormat::RGBA32_SFLOAT && format != PixelFormat::RG32_SFLOAT && format != PixelFormat::R32_SFLOAT &&
                     format != PixelFormat::D32) ||
                    features(format).TestBit(PixelFormatFeatureFlagBit::SAMPLE_FILTER))
                    continue;
                bool hasStageSampler  = false;
                bool hasPointSampler  = false;
                bool hasFilterSampler = false;
                for (const auto &sampler : resources) {
                    if (sampler.type != ShaderResourceType::SAMPLER || (image.stages && sampler.stages && !(image.stages & sampler.stages)))
                        continue;
                    if (sampler.set >= MAX_SHADER_SETS || !groups[sampler.set].group)
                        return InvalidBindingGroup("Missing sampler binding group");
                    const auto &samplerGroup = groups[sampler.set].group->GetData();
                    const auto *binding      = FindBinding(samplerGroup.samplers, sampler.binding);
                    if (!binding || !binding->sampler)
                        return InvalidBindingGroup("Missing sampler binding");
                    const auto *descriptor = binding->sampler->GetDescriptor();
                    if (!descriptor)
                        return InvalidBindingGroup("32-bit float sampling requires a known sampler descriptor");
                    hasStageSampler = true;
                    const bool filtering = descriptor->minFilter == Filter::LINEAR || descriptor->magFilter == Filter::LINEAR ||
                                           descriptor->mipmapMode == MipFilter::LINEAR || descriptor->anisotropyEnable;
                    hasFilterSampler |= filtering;
                    hasPointSampler |= !filtering;
                }
                // Only reject when every overlapping stage sampler requires filtering (avoid false positives on mixed stages).
                if (hasStageSampler && hasFilterSampler && !hasPointSampler)
                    return FrameError{FrameErrorCode::UNSUPPORTED,
                                      "32-bit float filtering is unavailable for an active image/sampler stage combination"};
            }
            return {};
        };
        for (const auto index : analysis.livePasses) {
            if (index >= data.passes.size())
                return InvalidBindingGroup("Live pass index exceeds graph passes");
            if (const auto *raster = std::get_if<FrameRasterPass>(&data.passes[index])) {
                const auto resolvedColors = ResolveColorAttachments(*raster);
                if (const auto *error = std::get_if<FrameError>(&resolvedColors))
                    return *error;
                const auto &colors = std::get<ResolvedRasterColors>(resolvedColors);
                for (uint32_t i = 0; i < colors.count; ++i)
                    if (colors.attachments[i].image.index >= data.images.size())
                        return InvalidBindingGroup("Raster color image handle is out of range");
                for (const auto &draw : raster->draws) {
                    if (!draw.shader)
                        return InvalidBindingGroup("Raster draw is missing a shader");
                    for (uint32_t i = 0; i < colors.count; ++i) {
                        const auto &blend = ResolveDrawBlendState(draw, i);
                        if (blend.blendEn &&
                            !features(data.images[colors.attachments[i].image.index].descriptor.format).TestBit(PixelFormatFeatureFlagBit::BLEND))
                            return FrameError{FrameErrorCode::UNSUPPORTED, "Color attachment blending is unavailable for this draw"};
                    }
                    if (auto error = sampling(*draw.shader, draw.groups))
                        return error;
                }
            } else if (const auto *compute = std::get_if<FrameComputePass>(&data.passes[index])) {
                if (!compute->shader)
                    return InvalidBindingGroup("Compute pass is missing a shader");
                if (auto error = sampling(*compute->shader, compute->groups))
                    return error;
            } else if (const auto *custom = std::get_if<FrameCustomPass>(&data.passes[index])) {
                for (const auto &image : custom->images) {
                    if (image.image.index >= data.images.size())
                        return InvalidBindingGroup("Custom pass image handle is out of range");
                    const auto format = data.images[image.image.index].descriptor.format;
                    if (image.kind == FrameImageBindingKind::SAMPLED && !features(format).TestBit(PixelFormatFeatureFlagBit::SAMPLE))
                        return FrameError{FrameErrorCode::UNSUPPORTED, "Custom pass sampled image format lacks sampling support"};
                }
            }
        }
        return {};
    }

    bool FrameBindingGroupLess::operator()(const FrameBindingGroup *a, const FrameBindingGroup *b) const noexcept
    {
        if (a == b)
            return false;
        if (!a || !b)
            return std::less<const FrameBindingGroup *>{}(a, b);
        const auto &x = a->GetData();
        const auto &y = b->GetData();
        if (x.layoutOwner.Get() != y.layoutOwner.Get())
            return std::less<const Shader *>{}(x.layoutOwner.Get(), y.layoutOwner.Get());
        if (x.set != y.set)
            return x.set < y.set;
        const auto compare = [](const auto &left, const auto &right, const auto &key) {
            return std::lexicographical_compare(left.begin(), left.end(), right.begin(), right.end(),
                                                [&](const auto &l, const auto &r) { return key(l) < key(r); });
        };
        const auto bufferKey = [](const FrameGroupBufferBinding &v) {
            return std::tie(v.binding, v.range.buffer.graph, v.range.buffer.index, v.range.offset, v.range.size, v.kind, v.resourceAccess,
                            v.bufferKind, v.elementStride);
        };
        if (compare(x.buffers, y.buffers, bufferKey))
            return true;
        if (compare(y.buffers, x.buffers, bufferKey))
            return false;
        const auto imageKey = [](const FrameGroupImageBinding &v) {
            return std::tie(v.binding, v.image.graph, v.image.index, v.view.type, v.view.baseMip, v.view.mipCount, v.view.baseLayer,
                            v.view.layerCount, v.kind);
        };
        if (compare(x.images, y.images, imageKey))
            return true;
        if (compare(y.images, x.images, imageKey))
            return false;
        return std::lexicographical_compare(x.samplers.begin(), x.samplers.end(), y.samplers.begin(), y.samplers.end(),
                                            [](const auto &l, const auto &r) {
                                                if (l.binding != r.binding)
                                                    return l.binding < r.binding;
                                                return std::less<const Sampler *>{}(l.sampler.Get(), r.sampler.Get());
                                            });
    }
} // namespace sky::aurora
