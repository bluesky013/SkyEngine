//
// Created on 2026/10/27.
//

#include <aurora/renderer/IRenderFeature.h>

#include <algorithm>

namespace sky::aurora {
    std::optional<FrameError> FrameGraphServices::ValidateParameterResources(ShaderPtr                              owner,
                                                                             uint32_t                               set,
                                                                             const ShaderParameterTransactionState &state,
                                                                             const RasterBindingDraft              &resources,
                                                                             FrameBindingGroupUse                  *outGroup)
    {
        const auto invalid = [](const char *message) { return FrameError{FrameErrorCode::INVALID_ARGUMENT, message}; };
        if (!owner || set >= MAX_SHADER_SETS)
            return invalid("Invalid parameter group set");
        const auto &shader = *owner;
        std::string error;
        if (!ValidateShaderParameterState(shader, set, state, error))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, std::move(error)};
        if (resources.uniforms.size() > 32 || resources.storage.size() > 32 ||
            resources.images.size() + resources.inputAttachments.size() > 32 || resources.samplers.size() > 32)
            return invalid("Parameter resource count exceeds the group binding limit");
        ShaderReflection target;
        target.pushConstants = shader.GetReflection().pushConstants;
        for (const auto &resource : shader.GetReflection().resources)
            if (resource.set == set) {
                if (!IsRasterResourceSupported(resource))
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Unsupported parameter resource shape"};
                if (state.resources.contains({resource.binding, 0}))
                    target.resources.push_back(resource);
            }
        for (const auto &block : shader.GetReflection().blocks)
            if (block.set == set) {
                if (!block.size || block.size > 65536)
                    return invalid("Parameter block exceeds the supported uniform range");
                if (state.resources.contains({block.binding, 0}))
                    target.blocks.push_back(block);
            }
        const auto wrongSet = [&](const auto &values) { return std::ranges::any_of(values, [&](const auto &value) { return value.set != set; }); };
        if (wrongSet(resources.uniforms) || wrongSet(resources.storage) || wrongSet(resources.images) ||
            wrongSet(resources.inputAttachments) || wrongSet(resources.samplers))
            return invalid("Parameter resources contain another logical set");
        const auto validBuffer = [](const RasterUniformBinding &value) {
            return value.range.buffer.graph && value.range.buffer.index != UINT32_MAX && value.range.size &&
                   value.range.offset <= UINT64_MAX - value.range.size && value.dynamicOffset <= UINT64_MAX - value.range.offset - value.range.size;
        };
        if (!std::ranges::all_of(resources.uniforms, validBuffer) || !std::ranges::all_of(resources.storage, validBuffer) ||
            std::ranges::any_of(resources.images, [](const auto &value) { return !value.image.graph || value.image.index == UINT32_MAX; }) ||
            std::ranges::any_of(resources.inputAttachments, [](const auto &value) { return !value.image.graph || value.image.index == UINT32_MAX; }) ||
            std::ranges::any_of(resources.samplers, [&](const auto &value) {
                return !value.sampler || (shader.GetDevice() && value.sampler->GetDevice() != shader.GetDevice());
            }))
            return invalid("Parameter resources contain an invalid range, handle or sampler owner");
        RasterDraw candidate;
        candidate.shader = std::move(owner);
        const auto bound = SetRasterBindings(candidate, resources);
        if (const auto *error = std::get_if<FrameError>(&bound))
            return *error;
        if (auto error = ValidateRasterBindings(candidate, target)) {
            if (error->code == FrameErrorCode::COMPILE_FAILED)
                error->code = FrameErrorCode::INVALID_ARGUMENT;
            return error;
        }
        if (outGroup)
            *outGroup = std::move(candidate.groups[set]);
        return {};
    }

    std::variant<FrameError, FrameBindingGroupUse> FrameGraphServices::MaterializeParameters(ShaderPtr                              shader,
                                                                                             uint32_t                               set,
                                                                                             const ShaderParameterTransactionState &state,
                                                                                             RasterBindingDraft                     resources)
    {
        if (!shader || set >= MAX_SHADER_SETS)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Parameter group requires a shader and valid set"};
        if (auto error = ValidateParameterResources(shader, set, state, resources))
            return *error;
        ShaderParameterTransaction                   update(*shader, set, state);
        std::shared_ptr<const ShaderParameterPacket> packet;
        if (!update.Finalize(packet))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, update.GetError()};
        for (const auto &uniform : packet->uniforms) {
            auto allocated = WriteUniform(set, uniform.binding, uniform.bytes, uniform.type);
            if (const auto *error = std::get_if<FrameError>(&allocated))
                return *error;
            resources.uniforms.push_back(std::get<RasterUniformBinding>(allocated));
        }
        RasterDraw staged;
        staged.shader = std::move(shader);
        auto bound    = SetRasterBindings(staged, std::move(resources));
        if (const auto *error = std::get_if<FrameError>(&bound))
            return *error;
        return std::move(staged.groups[set]);
    }

    std::variant<FrameError, FrameBindingGroupUse>
    FrameGraphServices::InternBindingGroup(ShaderPtr shader, uint32_t set, RasterBindingDraft resources)
    {
        const auto invalid = [](const char *message) { return FrameError{FrameErrorCode::INVALID_ARGUMENT, message}; };
        if (!shader || set >= MAX_SHADER_SETS)
            return invalid("Binding group requires a shader and valid set");
        if (resources.uniforms.size() > 32 || resources.storage.size() > 32 ||
            resources.images.size() + resources.inputAttachments.size() > 32 || resources.samplers.size() > 32)
            return invalid("Parameter resource count exceeds the group binding limit");
        const auto validBuffer = [](const RasterUniformBinding &value) {
            return value.range.buffer.graph && value.range.buffer.index != UINT32_MAX && value.range.size &&
                   value.range.offset <= UINT64_MAX - value.range.size && value.dynamicOffset <= UINT64_MAX - value.range.offset - value.range.size;
        };
        const auto           *device           = shader->GetDevice();
        const auto           &shaderResources  = shader->GetReflection().resources;
        uint32_t              occupiedMask     = 0;
        const auto            occupy           = [&](uint32_t binding) -> bool {
            if (binding >= 32 || (occupiedMask & (1u << binding)) != 0u)
                return false;
            occupiedMask |= (1u << binding);
            return true;
        };
        FrameBindingGroupData data;
        data.layoutOwner = shader;
        data.set         = set;
        data.buffers.reserve(resources.uniforms.size() + resources.storage.size());
        data.images.reserve(resources.images.size() + resources.inputAttachments.size());
        data.samplers.reserve(resources.samplers.size());
        FrameBindingGroupUse use;
        const auto           appendBuffers = [&](const std::vector<RasterUniformBinding> &values, FrameBufferBindingKind kind) -> std::optional<FrameError> {
            for (const auto &value : values) {
                if (value.set != set)
                    return invalid("Parameter resources contain another logical set");
                if (!validBuffer(value))
                    return invalid("Parameter resources contain an invalid range, handle or sampler owner");
                if (!occupy(value.binding))
                    return invalid("Invalid or duplicate buffer group binding");
                FrameGroupBufferBinding entry{value.binding, value.range, kind};
                const auto              found = std::ranges::find_if(shaderResources, [&](const auto &item) {
                    return item.set == set && item.binding == value.binding;
                });
                if (found != shaderResources.end()) {
                    entry.resourceAccess = found->access;
                    entry.bufferKind     = found->bufferKind;
                    entry.elementStride  = found->elementStride;
                }
                data.buffers.push_back(entry);
                if (value.dynamicOffset != 0u)
                    use.bufferUses.push_back({value.binding, value.dynamicOffset, FrameAccessMode::READ});
            }
            return {};
        };
        if (auto error = appendBuffers(resources.uniforms, FrameBufferBindingKind::UNIFORM))
            return *error;
        if (auto error = appendBuffers(resources.storage, FrameBufferBindingKind::STORAGE))
            return *error;
        for (const auto &value : resources.images) {
            if (value.set != set)
                return invalid("Parameter resources contain another logical set");
            if (!value.image.graph || value.image.index == UINT32_MAX)
                return invalid("Parameter resources contain an invalid range, handle or sampler owner");
            if (!occupy(value.binding))
                return invalid("Invalid or duplicate image group binding");
            data.images.push_back({value.binding, value.image, value.view, FrameImageBindingKind::SAMPLED});
        }
        for (const auto &value : resources.inputAttachments) {
            if (value.set != set)
                return invalid("Parameter resources contain another logical set");
            if (!value.image.graph || value.image.index == UINT32_MAX)
                return invalid("Parameter resources contain an invalid range, handle or sampler owner");
            if (!occupy(value.binding))
                return invalid("Invalid or duplicate image group binding");
            data.images.push_back({value.binding, value.image, value.view, FrameImageBindingKind::INPUT_ATTACHMENT});
        }
        for (auto &value : resources.samplers) {
            if (value.set != set)
                return invalid("Parameter resources contain another logical set");
            if (!value.sampler || (device && value.sampler->GetDevice() != device))
                return invalid("Parameter resources contain an invalid range, handle or sampler owner");
            if (!occupy(value.binding))
                return invalid("Invalid or duplicate sampler group binding");
            data.samplers.push_back({value.binding, std::move(value.sampler)});
        }
        if (!data.buffers.empty() || !data.images.empty() || !data.samplers.empty())
            use.group = std::make_shared<const FrameBindingGroup>(std::move(data));
        return use;
    }
} // namespace sky::aurora
