#include <aurora/renderer/IRenderFeature.h>
#include <aurora/renderer/PassResourceBindings.h>

#include <algorithm>
#include <array>
#include <map>
#include <tuple>

namespace sky::aurora {
    namespace {
        constexpr uint32_t kAllSetsMask = (1u << MAX_SHADER_SETS) - 1u;

        FrameError Invalid(const char *message)
        {
            return {FrameErrorCode::INVALID_ARGUMENT, message};
        }
        ShaderResourceType BaseType(ShaderResourceType type)
        {
            return type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC ? ShaderResourceType::UNIFORM_BUFFER : type;
        }
        bool IsDualModeFetchCompatible(const ShaderResource &actual, const ShaderResource &declared) noexcept
        {
            const bool dualTypes =
                (actual.type == ShaderResourceType::INPUT_ATTACHMENT && declared.type == ShaderResourceType::SAMPLED_IMAGE) ||
                (actual.type == ShaderResourceType::SAMPLED_IMAGE && declared.type == ShaderResourceType::INPUT_ATTACHMENT);
            if (!dualTypes)
                return false;
            return actual.texture.dimension == ShaderTextureDimension::D2 && declared.texture.dimension == ShaderTextureDimension::D2 &&
                   !actual.texture.arrayed && !declared.texture.arrayed && actual.texture.scalarType == ShaderScalarType::FLOAT &&
                   declared.texture.scalarType == ShaderScalarType::FLOAT;
        }
        const ShaderBlockLayout *Block(const ShaderReflection &reflection, uint32_t set, uint32_t binding)
        {
            const auto it = std::find_if(reflection.blocks.begin(), reflection.blocks.end(),
                                         [&](const auto &block) { return block.set == set && block.binding == binding; });
            return it == reflection.blocks.end() ? nullptr : &*it;
        }
        const ShaderBlockLayout *DeclaredOrActiveBlock(const ShaderReflection &reflection, uint32_t set, uint32_t binding, bool active)
        {
            const auto &blocks = active ? reflection.blocks : reflection.declaredBlocks;
            const auto  found  = std::ranges::find_if(blocks, [&](const auto &item) { return item.set == set && item.binding == binding; });
            return found == blocks.end() ? nullptr : &*found;
        }
    } // namespace

    PassResourceBindings::PassResourceBindings(const ShaderReflection &schema) : schema(schema)
    {
    }
    FrameOperationResult PassResourceBindings::Fail(FrameError error) const
    {
        if (!failure)
            failure = error;
        return error;
    }
    FrameOperationResult PassResourceBindings::UniformData(ShaderResourceSlot<ShaderResourceType::UNIFORM_BUFFER> slot,
                                                           const ShaderCpuSchema                                 &cpu,
                                                           std::span<const std::byte>                             bytes,
                                                           ShaderResourceType                                     type)
    {
        if (const auto error = Check(slot.set, slot.binding, type))
            return Fail(*error);
        if ((type != ShaderResourceType::UNIFORM_BUFFER && type != ShaderResourceType::UNIFORM_BUFFER_DYNAMIC) || bytes.size() != cpu.size ||
            !cpu.size)
            return Fail(Invalid("CPU uniform data requires its exact typed schema"));
        cpuUniforms.push_back({slot.set, slot.binding, type, nullptr, 0, cpu, {bytes.begin(), bytes.end()}});
        return FrameOperationComplete{};
    }
    FrameOperationResult PassResourceBindings::UniformDataStatic(ShaderResourceSlot<ShaderResourceType::UNIFORM_BUFFER> slot,
                                                                 const ShaderCpuSchema                                 &cpu,
                                                                 uint64_t                                               fingerprint,
                                                                 std::span<const std::byte>                             bytes,
                                                                 ShaderResourceType                                     type)
    {
        if (const auto error = Check(slot.set, slot.binding, type))
            return Fail(*error);
        if ((type != ShaderResourceType::UNIFORM_BUFFER && type != ShaderResourceType::UNIFORM_BUFFER_DYNAMIC) || bytes.size() != cpu.size ||
            !cpu.size)
            return Fail(Invalid("CPU uniform data requires its exact typed schema"));
        cpuUniforms.push_back({slot.set, slot.binding, type, &cpu, fingerprint, {}, {bytes.begin(), bytes.end()}});
        return FrameOperationComplete{};
    }
    FrameOperationResult PassResourceBindings::Data(Name name, const ShaderDataValue &value)
    {
        if (failure)
            return *failure;
        std::string error;
        if (name.Empty() || !ValidateShaderData(value, error))
            return Fail(Invalid("Invalid named shader data"));
        data.emplace_back(name, value);
        return FrameOperationComplete{};
    }
    FrameOperationResult PassResourceBindings::Image(Name name, GraphImageHandle image, RasterImageView view)
    {
        if (failure)
            return *failure;
        if (name.Empty() || !image.graph || image.index == UINT32_MAX)
            return Fail(Invalid("Named image requires an exact graph image"));
        namedImages.push_back({name, image, view});
        return FrameOperationComplete{};
    }
    FrameOperationResult PassResourceBindings::Fetch(Name name, GraphImageHandle image, RasterAttachmentView view)
    {
        if (failure)
            return *failure;
        if (name.Empty() || !image.graph || image.index == UINT32_MAX)
            return Fail(Invalid("Attachment fetch requires an exact graph image"));
        namedFetches.push_back({name, image, view});
        return FrameOperationComplete{};
    }
    FrameOperationResult PassResourceBindings::Sampler(Name name, SamplerPtr sampler)
    {
        if (failure)
            return *failure;
        if (name.Empty() || !sampler)
            return Fail(Invalid("Named sampler is missing"));
        namedSamplers.push_back({name, std::move(sampler)});
        return FrameOperationComplete{};
    }

    std::optional<FrameError> PassResourceBindings::Check(uint32_t set, uint32_t binding, ShaderResourceType type) const
    {
        if (failure)
            return failure;
        const auto fail = [&](FrameError error) {
            Fail(error);
            return std::optional<FrameError>(std::move(error));
        };
        const auto matches  = [&](const auto &value) { return value.set == set && value.binding == binding; };
        const auto declared = std::find_if(schema.resources.begin(), schema.resources.end(), matches);
        const bool dualFetch = declared != schema.resources.end() &&
                               ((declared->type == ShaderResourceType::INPUT_ATTACHMENT && type == ShaderResourceType::SAMPLED_IMAGE) ||
                                (declared->type == ShaderResourceType::SAMPLED_IMAGE && type == ShaderResourceType::INPUT_ATTACHMENT));
        if (declared == schema.resources.end() || (BaseType(declared->type) != BaseType(type) && !dualFetch))
            return fail(Invalid("Binding slot does not match its shared declaration"));
        if (declared->count != 1 || declared->descriptorArray)
            return fail(FrameError{FrameErrorCode::UNSUPPORTED, "Raster binding arrays are not implemented"});
        if (std::any_of(uniforms.begin(), uniforms.end(), [&](const auto &value) { return matches(value.binding); }) ||
            std::any_of(cpuUniforms.begin(), cpuUniforms.end(), matches) || std::any_of(storage.begin(), storage.end(), matches) ||
            std::any_of(images.begin(), images.end(), matches) || std::any_of(fetches.begin(), fetches.end(), matches) ||
            std::any_of(samplers.begin(), samplers.end(), matches))
            return fail(Invalid("Binding slot already has a value"));
        return {};
    }

    FrameOperationResult PassResourceBindings::Uniform(ShaderResourceSlot<ShaderResourceType::UNIFORM_BUFFER> slot,
                                                       RasterBufferRange                                      range,
                                                       ShaderResourceType                                     type,
                                                       uint32_t                                               dynamicOffset)
    {
        if (type != ShaderResourceType::UNIFORM_BUFFER && type != ShaderResourceType::UNIFORM_BUFFER_DYNAMIC)
            return Fail(Invalid("Uniform requires an explicit uniform binding type"));
        if (const auto error = Check(slot.set, slot.binding, type))
            return Fail(*error);
        const auto *block = Block(schema, slot.set, slot.binding);
        if (!block || !block->size || range.size < block->size || !range.buffer.graph || range.buffer.index == UINT32_MAX ||
            range.offset > UINT64_MAX - range.size || dynamicOffset > UINT64_MAX - range.offset - range.size ||
            (type == ShaderResourceType::UNIFORM_BUFFER && dynamicOffset))
            return Fail(Invalid("Uniform range does not cover its shared block"));
        uniforms.push_back({{slot.set, slot.binding, range, dynamicOffset}, type});
        return FrameOperationComplete{};
    }

    FrameOperationResult
    PassResourceBindings::Image(ShaderResourceSlot<ShaderResourceType::SAMPLED_IMAGE> slot, GraphImageHandle image, RasterImageView view)
    {
        if (const auto error = Check(slot.set, slot.binding, ShaderResourceType::SAMPLED_IMAGE))
            return Fail(*error);
        if (!image.graph || image.index == UINT32_MAX)
            return Fail(Invalid("Sampled binding requires a graph image"));
        images.push_back({slot.set, slot.binding, image, view});
        return FrameOperationComplete{};
    }

    FrameOperationResult
    PassResourceBindings::Fetch(ShaderResourceSlot<ShaderResourceType::INPUT_ATTACHMENT> slot, GraphImageHandle image, RasterAttachmentView view)
    {
        if (const auto error = Check(slot.set, slot.binding, ShaderResourceType::INPUT_ATTACHMENT))
            return Fail(*error);
        if (!image.graph || image.index == UINT32_MAX)
            return Fail(Invalid("Attachment fetch requires a graph image"));
        fetches.push_back({slot.set, slot.binding, image, {ImageViewType::VIEW_2D, view.mip, 1, view.layer, 1}});
        return FrameOperationComplete{};
    }

    FrameOperationResult
    PassResourceBindings::Fetch(ShaderResourceSlot<ShaderResourceType::SAMPLED_IMAGE> slot, GraphImageHandle image, RasterAttachmentView view)
    {
        if (const auto error = Check(slot.set, slot.binding, ShaderResourceType::INPUT_ATTACHMENT))
            return Fail(*error);
        if (!image.graph || image.index == UINT32_MAX)
            return Fail(Invalid("Attachment fetch requires a graph image"));
        fetches.push_back({slot.set, slot.binding, image, {ImageViewType::VIEW_2D, view.mip, 1, view.layer, 1}});
        return FrameOperationComplete{};
    }

    FrameOperationResult PassResourceBindings::Sampler(ShaderResourceSlot<ShaderResourceType::SAMPLER> slot, SamplerPtr sampler)
    {
        if (const auto error = Check(slot.set, slot.binding, ShaderResourceType::SAMPLER))
            return Fail(*error);
        if (!sampler)
            return Fail(Invalid("Sampler binding is missing"));
        samplers.push_back({slot.set, slot.binding, std::move(sampler)});
        return FrameOperationComplete{};
    }

    FrameOperationResult PassResourceBindings::Storage(ShaderResourceSlot<ShaderResourceType::STORAGE_BUFFER> slot, RasterBufferRange range)
    {
        if (const auto error = Check(slot.set, slot.binding, ShaderResourceType::STORAGE_BUFFER)) {
            return *error;
        }
        const auto resource =
            std::ranges::find_if(schema.resources, [&](const auto &value) { return value.set == slot.set && value.binding == slot.binding; });
        if (resource->access != ShaderResourceAccess::READ_ONLY || resource->bufferKind != ShaderBufferKind::STRUCTURED || !resource->elementStride ||
            !range.size || range.size % resource->elementStride || range.offset % resource->elementStride || !range.buffer.graph ||
            range.buffer.index == UINT32_MAX || range.offset > UINT64_MAX - range.size) {
            return Fail(Invalid("Read-only storage range does not match its element stride"));
        }
        storage.push_back({slot.set, slot.binding, range, 0});
        return FrameOperationComplete{};
    }

    FrameOperationResult
    PassResourceBindings::Apply(FrameGraphServices &context, RasterDraw &draw, std::span<const PassResourceBindings *const> groups)
    {
        return ApplyTransaction(context, draw.shader, kAllSetsMask, groups, draw.groups, nullptr, nullptr);
    }

    FrameOperationResult PassResourceBindings::Apply(FrameGraphServices                          &context,
                                                     RasterDraw                                  &draw,
                                                     std::span<const PassResourceBindings *const> groups,
                                                     ImageHandleRemap                             remap,
                                                     const void                                  *remapUser)
    {
        return ApplyTransaction(context, draw.shader, kAllSetsMask, groups, draw.groups, remap, remapUser);
    }

    FrameOperationResult PassResourceBindings::ApplySets(FrameGraphServices                          &context,
                                                         const ShaderPtr                             &shader,
                                                         uint32_t                                     setMask,
                                                         std::span<const PassResourceBindings *const> groups,
                                                         FrameBindingGroups                          &out)
    {
        if (setMask == 0u || (setMask & ~kAllSetsMask) != 0u)
            return Invalid("Binding set mask is empty or out of range");
        return ApplyTransaction(context, shader, setMask, groups, out, nullptr, nullptr);
    }

    FrameOperationResult PassResourceBindings::ApplyTransaction(FrameGraphServices                          &context,
                                                                const ShaderPtr                             &shaderPtr,
                                                                uint32_t                                     setMask,
                                                                std::span<const PassResourceBindings *const> groups,
                                                                FrameBindingGroups                          &out,
                                                                ImageHandleRemap                             remap,
                                                                const void                                  *remapUser)
    {
        if (!shaderPtr || !shaderPtr->GetParameterTable().generation)
            return Invalid("Parameter transactions require the linked shader interface");
        const auto &shader       = *shaderPtr;
        const auto &reflection   = shader.GetReflection();
        const bool  fullApply    = (setMask & kAllSetsMask) == kAllSetsMask;
        const auto  setInScope   = [&](uint32_t set) noexcept { return set < MAX_SHADER_SETS && ((setMask & (1u << set)) != 0u); };

        struct DeclSlot {
            const PassResourceBindings *group    = nullptr;
            const ShaderResource       *resource = nullptr;
        };
        std::array<std::array<DeclSlot, 32>, MAX_SHADER_SETS> declTable{};
        struct ExtraDecl {
            uint32_t set     = 0;
            uint32_t binding = 0;
            DeclSlot slot;
        };
        std::vector<ExtraDecl> extraDecls;
        const auto             findDecl = [&](uint32_t set, uint32_t binding) -> const DeclSlot * {
            if (set < MAX_SHADER_SETS && binding < 32) {
                const auto &slot = declTable[set][binding];
                return slot.group ? &slot : nullptr;
            }
            for (const auto &extra : extraDecls)
                if (extra.set == set && extra.binding == binding)
                    return &extra.slot;
            return nullptr;
        };
        const auto insertDecl = [&](uint32_t set, uint32_t binding, const PassResourceBindings *group, const ShaderResource *resource) -> bool {
            if (set < MAX_SHADER_SETS && binding < 32) {
                auto &slot = declTable[set][binding];
                if (slot.group)
                    return false;
                slot = {group, resource};
                return true;
            }
            for (const auto &extra : extraDecls)
                if (extra.set == set && extra.binding == binding)
                    return false;
            extraDecls.push_back({set, binding, {group, resource}});
            return true;
        };
        for (const auto *group : groups) {
            if (!group || group->failure)
                return group ? *group->failure : Invalid("Missing pass bindings group");
            for (const auto &resource : group->schema.resources)
                if (!insertDecl(resource.set, resource.binding, group, &resource))
                    return Invalid("Pass declarations overlap at the same binding");
        }

        uint32_t activeSetMask = 0;
        for (const auto &resource : reflection.resources) {
            if (!fullApply && !setInScope(resource.set))
                continue;
            const auto *found = findDecl(resource.set, resource.binding);
            if (!found)
                return Invalid("Shader binding is absent from the pass declarations");
            const auto &expected   = *found->resource;
            const bool  dualFetch  = IsDualModeFetchCompatible(resource, expected);
            if ((!dualFetch && BaseType(resource.type) != BaseType(expected.type)) || resource.count != expected.count ||
                resource.descriptorArray != expected.descriptorArray ||
                (!dualFetch && (resource.type == ShaderResourceType::SAMPLED_IMAGE || resource.type == ShaderResourceType::STORAGE_IMAGE) &&
                 resource.texture != expected.texture) ||
                resource.sampler != expected.sampler || resource.bufferKind != expected.bufferKind ||
                resource.elementStride != expected.elementStride || resource.access != expected.access)
                return Invalid("Shader resource shape differs from the pass declarations");
            if (!IsRasterResourceSupported(resource))
                return FrameError{FrameErrorCode::UNSUPPORTED, "Unsupported parameter resource shape"};
            if (resource.set >= MAX_SHADER_SETS || resource.binding >= 32)
                return Invalid("Shader resource set or binding exceeds the supported limit");
            if (BaseType(resource.type) == ShaderResourceType::UNIFORM_BUFFER) {
                const auto *block = Block(reflection, resource.set, resource.binding);
                if (!block || !block->size || block->size > 65536)
                    return Invalid("Parameter block exceeds the supported uniform range");
            }
            activeSetMask |= (1u << resource.set);
        }

        std::array<std::unique_ptr<ShaderParameterTransaction>, MAX_SHADER_SETS> transactions;
        uint32_t                                                                 namedDataSetMask = 0;
        const auto transaction = [&](uint32_t set) -> ShaderParameterTransaction & {
            auto &value = transactions[set];
            if (!value)
                value = std::make_unique<ShaderParameterTransaction>(shader, set);
            return *value;
        };
        using GraphValue = std::variant<RasterUniformBinding, RasterImageBinding, RasterSamplerBinding>;
        std::vector<GraphValue> registry;
        const auto              add = [&](GraphValue value) {
            const auto token = static_cast<uint32_t>(registry.size());
            registry.push_back(std::move(value));
            return token;
        };
        const auto resolve = [&](const PassResourceBindings &group, Name name) -> const ShaderParameterEntry * {
            uint32_t              groupSetMask = 0;
            std::vector<uint32_t> extraSets;
            for (const auto &resource : group.schema.resources) {
                if (resource.set < 32)
                    groupSetMask |= (1u << resource.set);
                else if (std::ranges::find(extraSets, resource.set) == extraSets.end())
                    extraSets.push_back(resource.set);
            }
            const ShaderParameterEntry *result = nullptr;
            const auto                  checkSet = [&](uint32_t set) -> bool {
                ShaderParameterHandle handle;
                const auto            status = shader.GetParameterTable().Resolve(name, set, handle);
                if (status == ShaderParameterLookup::UNKNOWN)
                    return true;
                if ((status != ShaderParameterLookup::READY && status != ShaderParameterLookup::INACTIVE) || result)
                    return false;
                shader.GetParameterTable().Resolve(handle, result);
                if (!result)
                    return false;
                const auto *owner = findDecl(result->set, result->binding);
                return owner && owner->group == &group;
            };
            for (uint32_t set = 0; set < 32; ++set)
                if ((groupSetMask & (1u << set)) != 0u && !checkSet(set))
                    return nullptr;
            for (const uint32_t set : extraSets)
                if (!checkSet(set))
                    return nullptr;
            return result;
        };
        struct ResolvedResource {
            const ShaderResource *resource = nullptr;
            bool                  active   = false;
        };
        const auto resourceFor = [&](const PassResourceBindings &group, uint32_t set, uint32_t binding) -> ResolvedResource {
            const auto *declared = findDecl(set, binding);
            if (!declared || declared->group != &group)
                return {};
            const auto matches = [&](const auto &item) { return item.set == set && item.binding == binding; };
            const auto active  = std::ranges::find_if(reflection.resources, matches);
            if (active != reflection.resources.end())
                return {&*active, true};
            const auto inactive = std::ranges::find_if(reflection.declarations, matches);
            return inactive == reflection.declarations.end() ? ResolvedResource{} : ResolvedResource{&*inactive, false};
        };

        // Pass 1: route any sets that contain named field overrides through ShaderParameterTransaction.
        for (const auto *group : groups) {
            for (const auto &[name, value] : group->data) {
                const auto *entry = resolve(*group, name);
                if (!entry || !setInScope(entry->set))
                    return Invalid("Named parameter is unknown, ambiguous or owned by another provider");
                namedDataSetMask |= (1u << entry->set);
                auto &update = transaction(entry->set);
                if (!update.WriteData(name, value))
                    return Invalid(update.GetError().c_str());
            }
        }

        struct DirectCpuUniform {
            uint32_t                                 set     = 0;
            uint32_t                                 binding = 0;
            ShaderResourceType                       type    = ShaderResourceType::UNIFORM_BUFFER;
            std::shared_ptr<const UniformUploadPlan> plan;
            const std::vector<std::byte>            *bytes = nullptr;
        };
        std::vector<DirectCpuUniform>                    directCpuUniforms;
        std::array<RasterBindingDraft, MAX_SHADER_SETS>  directDrafts;
        std::array<uint32_t, MAX_SHADER_SETS>            directBoundMask{};
        const auto                                       claimDirect = [&](uint32_t set, uint32_t binding) -> bool {
            if (set >= MAX_SHADER_SETS || binding >= 32 || (directBoundMask[set] & (1u << binding)) != 0u)
                return false;
            directBoundMask[set] |= (1u << binding);
            return true;
        };

        // Pass 2: validate all remaining bindings before performing any uniform buffer uploads.
        for (const auto *group : groups) {
            for (const auto &value : group->cpuUniforms) {
                if (!setInScope(value.set))
                    continue;
                const auto [resource, active] = resourceFor(*group, value.set, value.binding);
                if (!resource)
                    continue;
                if (active ? resource->type != value.type : BaseType(resource->type) != BaseType(value.type))
                    return Invalid("CPU block has an incompatible binding policy");
                if ((namedDataSetMask & (1u << value.set)) != 0u) {
                    auto &update = transaction(value.set);
                    if (!update.WriteBlock(Name(resource->name.c_str()), value.Schema(), value.bytes))
                        return Invalid(update.GetError().c_str());
                    continue;
                }
                const auto &cpu = value.Schema();
                if (value.bytes.size() != cpu.size)
                    return Invalid("CPU block schema or byte range is incompatible");
                if (!claimDirect(value.set, value.binding))
                    return Invalid("Duplicate parameter target or overlapping block and field update");
                std::string planError;
                if (active) {
                    auto plan = shader.GetUniformPlan(value.set, value.binding, cpu, value.schemaFingerprint, planError);
                    if (!plan)
                        return Invalid(planError.empty() ? "CPU block schema is incompatible" : planError.c_str());
                    directCpuUniforms.push_back({value.set, value.binding, resource->type, std::move(plan), &value.bytes});
                } else {
                    const auto *block = DeclaredOrActiveBlock(reflection, value.set, value.binding, false);
                    UniformUploadPlan checked;
                    if (!block || !BuildUniformUploadPlan(cpu, *block, shader.GetParameterTable().generation, checked, planError))
                        return Invalid(planError.empty() ? "CPU block schema is incompatible" : planError.c_str());
                }
            }
            for (const auto &value : group->uniforms) {
                const auto &binding = value.binding;
                if (!setInScope(binding.set))
                    continue;
                const auto [resource, active] = resourceFor(*group, binding.set, binding.binding);
                if (!resource)
                    continue;
                const auto *actual    = DeclaredOrActiveBlock(reflection, binding.set, binding.binding, active);
                const auto *expected  = DeclaredOrActiveBlock(group->schema, binding.set, binding.binding, Block(group->schema, binding.set, binding.binding) != nullptr);
                const bool  typeMatch = active ? resource->type == value.type : BaseType(resource->type) == BaseType(value.type);
                if (!typeMatch || !actual || !expected || actual->size != expected->size || actual->members != expected->members)
                    return Invalid("Explicit uniform range requires its exact encoded target layout");
                if ((namedDataSetMask & (1u << binding.set)) != 0u) {
                    auto &update = transaction(binding.set);
                    if (!update.WriteResource(Name(resource->name.c_str()), resource->type, add(binding)))
                        return Invalid(update.GetError().c_str());
                    continue;
                }
                if (!claimDirect(binding.set, binding.binding))
                    return Invalid("Duplicate parameter target or overlapping block and field update");
                if (active)
                    directDrafts[binding.set].uniforms.push_back(binding);
            }
            for (const auto &value : group->storage) {
                if (!setInScope(value.set))
                    continue;
                const auto [resource, active] = resourceFor(*group, value.set, value.binding);
                if (!resource)
                    continue;
                if ((namedDataSetMask & (1u << value.set)) != 0u) {
                    auto &update = transaction(value.set);
                    if (!update.WriteResource(Name(resource->name.c_str()), ShaderResourceType::STORAGE_BUFFER, add(value)))
                        return Invalid(update.GetError().c_str());
                    continue;
                }
                if (!claimDirect(value.set, value.binding))
                    return Invalid("Duplicate parameter target or overlapping block and field update");
                if (active)
                    directDrafts[value.set].storage.push_back(value);
            }
            for (const auto &value : group->images) {
                if (!setInScope(value.set))
                    continue;
                const auto [resource, active] = resourceFor(*group, value.set, value.binding);
                if (!resource)
                    continue;
                auto bound = value;
                if (remap)
                    bound.image = remap(bound.image, remapUser);
                if ((namedDataSetMask & (1u << value.set)) != 0u) {
                    auto &update = transaction(value.set);
                    if (!update.WriteResource(Name(resource->name.c_str()), ShaderResourceType::SAMPLED_IMAGE, add(bound)))
                        return Invalid(update.GetError().c_str());
                    continue;
                }
                if (!claimDirect(value.set, value.binding))
                    return Invalid("Duplicate parameter target or overlapping block and field update");
                if (active)
                    directDrafts[value.set].images.push_back(bound);
            }
            for (const auto &value : group->fetches) {
                if (!setInScope(value.set))
                    continue;
                const auto [resource, active] = resourceFor(*group, value.set, value.binding);
                if (!resource)
                    continue;
                if (resource->type != ShaderResourceType::INPUT_ATTACHMENT && resource->type != ShaderResourceType::SAMPLED_IMAGE)
                    return Invalid("Attachment fetch requires INPUT_ATTACHMENT or SAMPLED_IMAGE reflection");
                auto bound = value;
                if (remap)
                    bound.image = remap(bound.image, remapUser);
                if ((namedDataSetMask & (1u << value.set)) != 0u) {
                    auto &update = transaction(value.set);
                    if (!update.WriteResource(Name(resource->name.c_str()), resource->type, add(bound)))
                        return Invalid(update.GetError().c_str());
                    continue;
                }
                if (!claimDirect(value.set, value.binding))
                    return Invalid("Duplicate parameter target or overlapping block and field update");
                if (active) {
                    if (resource->type == ShaderResourceType::INPUT_ATTACHMENT)
                        directDrafts[value.set].inputAttachments.push_back(bound);
                    else
                        directDrafts[value.set].images.push_back(bound);
                }
            }
            for (const auto &value : group->samplers) {
                if (!setInScope(value.set))
                    continue;
                const auto [resource, active] = resourceFor(*group, value.set, value.binding);
                if (!resource)
                    continue;
                if (!value.sampler || value.sampler->GetDevice() != shader.GetDevice())
                    return Invalid("Sampler binding has an invalid interface or device owner");
                if ((namedDataSetMask & (1u << value.set)) != 0u) {
                    auto &update = transaction(value.set);
                    if (!update.WriteResource(Name(resource->name.c_str()), ShaderResourceType::SAMPLER, add(value)))
                        return Invalid(update.GetError().c_str());
                    continue;
                }
                if (!claimDirect(value.set, value.binding))
                    return Invalid("Duplicate parameter target or overlapping block and field update");
                if (active)
                    directDrafts[value.set].samplers.push_back(value);
            }
            for (const auto &value : group->namedImages) {
                const auto *entry = resolve(*group, value.name);
                if (!entry || !setInScope(entry->set))
                    return Invalid("Named image is outside this provider's shader interface");
                const GraphImageHandle resolvedImg = remap ? remap(value.image, remapUser) : value.image;
                if ((namedDataSetMask & (1u << entry->set)) != 0u) {
                    auto &update = transaction(entry->set);
                    if (!update.WriteResource(value.name, ShaderResourceType::SAMPLED_IMAGE,
                                              add(RasterImageBinding{entry->set, entry->binding, resolvedImg, value.view})))
                        return Invalid(update.GetError().c_str());
                    continue;
                }
                if (entry->kind != ShaderParameterKind::RESOURCE || entry->resourceType != ShaderResourceType::SAMPLED_IMAGE)
                    return Invalid("Invalid named resource semantic type, element or token");
                if (!claimDirect(entry->set, entry->binding))
                    return Invalid("Duplicate parameter target or overlapping block and field update");
                if (entry->active)
                    directDrafts[entry->set].images.push_back({entry->set, entry->binding, resolvedImg, value.view});
            }
            for (const auto &value : group->namedFetches) {
                const auto *entry = resolve(*group, value.name);
                if (!entry || !setInScope(entry->set))
                    return Invalid("Attachment fetch is outside this provider's shader interface");
                if (entry->kind != ShaderParameterKind::RESOURCE ||
                    (entry->resourceType != ShaderResourceType::INPUT_ATTACHMENT && entry->resourceType != ShaderResourceType::SAMPLED_IMAGE))
                    return Invalid("Attachment fetch requires INPUT_ATTACHMENT or SAMPLED_IMAGE reflection");
                const GraphImageHandle resolvedImg = remap ? remap(value.image, remapUser) : value.image;
                const RasterImageView  imgView{ImageViewType::VIEW_2D, value.view.mip, 1, value.view.layer, 1};
                if ((namedDataSetMask & (1u << entry->set)) != 0u) {
                    auto &update = transaction(entry->set);
                    if (!update.WriteResource(value.name, entry->resourceType,
                                              add(RasterImageBinding{entry->set, entry->binding, resolvedImg, imgView})))
                        return Invalid(update.GetError().c_str());
                    continue;
                }
                if (!claimDirect(entry->set, entry->binding))
                    return Invalid("Duplicate parameter target or overlapping block and field update");
                if (entry->active) {
                    if (entry->resourceType == ShaderResourceType::INPUT_ATTACHMENT)
                        directDrafts[entry->set].inputAttachments.push_back({entry->set, entry->binding, resolvedImg, imgView});
                    else
                        directDrafts[entry->set].images.push_back({entry->set, entry->binding, resolvedImg, imgView});
                }
            }
            for (const auto &value : group->namedSamplers) {
                const auto *entry = resolve(*group, value.name);
                if (!entry || !setInScope(entry->set) || !value.sampler || value.sampler->GetDevice() != shader.GetDevice())
                    return Invalid("Named sampler has an invalid interface or device owner");
                if ((namedDataSetMask & (1u << entry->set)) != 0u) {
                    auto &update = transaction(entry->set);
                    if (!update.WriteResource(value.name, ShaderResourceType::SAMPLER,
                                              add(RasterSamplerBinding{entry->set, entry->binding, value.sampler})))
                        return Invalid(update.GetError().c_str());
                    continue;
                }
                if (entry->kind != ShaderParameterKind::RESOURCE || entry->resourceType != ShaderResourceType::SAMPLER)
                    return Invalid("Invalid named resource semantic type, element or token");
                if (!claimDirect(entry->set, entry->binding))
                    return Invalid("Duplicate parameter target or overlapping block and field update");
                if (entry->active)
                    directDrafts[entry->set].samplers.push_back({entry->set, entry->binding, value.sampler});
            }
        }

        // Verify completeness and range invariants across every active set before uploading any bytes.
        for (uint32_t set = 0; set < MAX_SHADER_SETS; ++set)
            if (transactions[set] && !transactions[set]->Complete())
                return Invalid(transactions[set]->GetError().c_str());
        for (const auto &resource : reflection.resources) {
            if (!setInScope(resource.set) || (namedDataSetMask & (1u << resource.set)) != 0u)
                continue;
            if ((directBoundMask[resource.set] & (1u << resource.binding)) == 0u)
                return Invalid("Required parameter resource is missing or has an incompatible type");
        }
        const auto validBuffer = [](const RasterUniformBinding &value) {
            return value.range.buffer.graph && value.range.buffer.index != UINT32_MAX && value.range.size &&
                   value.range.offset <= UINT64_MAX - value.range.size && value.dynamicOffset <= UINT64_MAX - value.range.offset - value.range.size;
        };
        for (uint32_t set = 0; set < MAX_SHADER_SETS; ++set) {
            if ((activeSetMask & (1u << set)) == 0u || (namedDataSetMask & (1u << set)) != 0u)
                continue;
            const auto &draft = directDrafts[set];
            if (!std::ranges::all_of(draft.uniforms, validBuffer) || !std::ranges::all_of(draft.storage, validBuffer) ||
                std::ranges::any_of(draft.images, [](const auto &v) { return !v.image.graph || v.image.index == UINT32_MAX; }) ||
                std::ranges::any_of(draft.inputAttachments, [](const auto &v) { return !v.image.graph || v.image.index == UINT32_MAX; }) ||
                std::ranges::any_of(draft.samplers, [&](const auto &v) { return !v.sampler || v.sampler->GetDevice() != shader.GetDevice(); }))
                return Invalid("Parameter resources contain an invalid range, handle or sampler owner");
        }

        std::vector<std::byte> encoded;
        for (const auto &u : directCpuUniforms) {
            std::span<const std::byte> payload;
            if (u.plan->wholeCopy) {
                payload = *u.bytes;
            } else {
                std::string encodeError;
                if (!EncodeShaderUniform(*u.plan, *u.bytes, encoded, encodeError))
                    return Invalid(encodeError.c_str());
                payload = encoded;
            }
            auto allocated = context.WriteUniform(u.set, u.binding, payload, u.type);
            if (const auto *error = std::get_if<FrameError>(&allocated))
                return *error;
            directDrafts[u.set].uniforms.push_back(std::get<RasterUniformBinding>(allocated));
        }

        RasterDraw staged;
        staged.shader = shaderPtr;
        for (uint32_t set = 0; set < MAX_SHADER_SETS; ++set) {
            if (!setInScope(set))
                continue;
            if (transactions[set]) {
                RasterBindingDraft resources;
                for (const auto &[key, resource] : transactions[set]->GetState().resources) {
                    if (resource.token >= registry.size())
                        return Invalid("Invalid parameter resource token");
                    const auto &value = registry[resource.token];
                    if (const auto *buffer = std::get_if<RasterUniformBinding>(&value)) {
                        if (resource.type == ShaderResourceType::STORAGE_BUFFER)
                            resources.storage.push_back(*buffer);
                        else
                            resources.uniforms.push_back(*buffer);
                    } else if (const auto *image = std::get_if<RasterImageBinding>(&value)) {
                        if (resource.type == ShaderResourceType::INPUT_ATTACHMENT)
                            resources.inputAttachments.push_back(*image);
                        else
                            resources.images.push_back(*image);
                    } else
                        resources.samplers.push_back(std::get<RasterSamplerBinding>(value));
                }
                auto materialized = context.MaterializeParameters(shaderPtr, set, transactions[set]->GetState(), std::move(resources));
                if (const auto *error = std::get_if<FrameError>(&materialized))
                    return *error;
                staged.groups[set] = std::move(std::get<FrameBindingGroupUse>(materialized));
            } else if ((activeSetMask & (1u << set)) != 0u) {
                auto interned = context.InternBindingGroup(shaderPtr, set, std::move(directDrafts[set]));
                if (const auto *error = std::get_if<FrameError>(&interned))
                    return *error;
                staged.groups[set] = std::move(std::get<FrameBindingGroupUse>(interned));
            }
        }
        if (fullApply) {
            if (const auto error = ValidateRasterBindings(staged, reflection))
                return *error;
            out = std::move(staged.groups);
        } else {
            if (const auto error = ValidateBindingGroups(shaderPtr.Get(), staged.groups))
                return *error;
            for (uint32_t set = 0; set < MAX_SHADER_SETS; ++set)
                if (setInScope(set))
                    out[set] = std::move(staged.groups[set]);
        }
        return FrameOperationComplete{};
    }
} // namespace sky::aurora
