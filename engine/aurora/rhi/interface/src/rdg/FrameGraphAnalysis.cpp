#include <aurora/rdg/FrozenFrameGraph.h>

#include <aurora/rdg/FrameBindings.h>

#include <algorithm>
#include <aurora/rdg/FrameBindingLookup.h>
#include <bit>
#include <cmath>
#include <tuple>

namespace sky::aurora {
    std::variant<FrameError, ResolvedRasterColors> ResolveColorAttachments(const FrameRasterPass &pass) noexcept
    {
        const bool hasLegacy    = pass.color != GraphImageHandle{};
        const bool hasLegacyAux = pass.colorResolve.has_value() || pass.colorView != RasterAttachmentView{};
        ResolvedRasterColors result;
        if (!pass.colors.empty()) {
            if (hasLegacy || hasLegacyAux)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Raster pass cannot mix colors with legacy color fields"};
            if (pass.colors.size() > MAX_COLOR_ATTACHMENTS)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Raster pass exceeds MAX_COLOR_ATTACHMENTS"};
            result.count = static_cast<uint32_t>(pass.colors.size());
            bool usedSlots[MAX_COLOR_ATTACHMENTS]{};
            for (uint32_t i = 0; i < result.count; ++i) {
                auto       att  = pass.colors[i];
                const auto slot = att.slot == UINT32_MAX ? i : att.slot;
                if (slot >= MAX_COLOR_ATTACHMENTS || usedSlots[slot])
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid or duplicate color attachment slot"};
                usedSlots[slot]       = true;
                att.slot              = slot;
                result.attachments[i] = std::move(att);
            }
            return result;
        }
        if (hasLegacy) {
            result.count          = 1;
            result.attachments[0] = RasterColorAttachment{pass.color, pass.load, pass.store, pass.clear, pass.colorView, pass.colorResolve, 0};
            return result;
        }
        if (hasLegacyAux)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Depth-only raster pass cannot declare color view or resolve"};
        return result;
    }

    bool HasColorLocalRead(const FrameRasterPass &pass) noexcept
    {
        if (pass.inputAttachments.empty())
            return false;
        const auto  resolved = ResolveColorAttachments(pass);
        const auto *colors   = std::get_if<ResolvedRasterColors>(&resolved);
        if (!colors)
            return false;
        for (const auto &in : pass.inputAttachments) {
            for (uint32_t i = 0; i < colors->count; ++i) {
                const auto &c = colors->attachments[i];
                if (c.image == in.image && c.view == in.view)
                    return true;
            }
        }
        return false;
    }

    namespace {
        std::optional<FrameError> ValidateRasterBindingsImpl(const RasterDraw &, const ShaderReflection &, const RasterBindingDraft &);
        using Range = ImageContentSpan;
        bool ColorFormat(PixelFormat format)
        {
            return format == PixelFormat::R8_UNORM || format == PixelFormat::R16_SFLOAT || format == PixelFormat::RG16_SFLOAT ||
                   format == PixelFormat::RG32_SFLOAT || format == PixelFormat::RGBA8_UNORM || format == PixelFormat::RGBA8_SRGB ||
                   format == PixelFormat::BGRA8_UNORM || format == PixelFormat::BGRA8_SRGB || format == PixelFormat::RGBA16_SFLOAT ||
                   format == PixelFormat::RGBA32_SFLOAT || format == PixelFormat::R32_SFLOAT;
        }
        bool Overlaps(const std::vector<Range> &ranges, Range requested)
        {
            const auto found =
                std::lower_bound(ranges.begin(), ranges.end(), requested.begin, [](auto range, auto begin) { return range.end <= begin; });
            return found != ranges.end() && found->begin < requested.end;
        }
        void Include(std::vector<Range> &ranges, Range added)
        {
            auto first = std::lower_bound(ranges.begin(), ranges.end(), added.begin, [](auto range, auto begin) { return range.end < begin; });
            auto last  = first;
            while (last != ranges.end() && last->begin <= added.end) {
                added.begin = std::min(added.begin, last->begin);
                added.end   = std::max(added.end, last->end);
                ++last;
            }
            ranges.insert(ranges.erase(first, last), added);
        }
        void Remove(std::vector<Range> &ranges, Range written)
        {
            auto first = std::lower_bound(ranges.begin(), ranges.end(), written.begin, [](auto range, auto begin) { return range.end <= begin; });
            auto last  = first;
            while (last != ranges.end() && last->begin < written.end)
                ++last;
            if (first == last)
                return;
            const auto begin = first->begin, end = (last - 1)->end;
            auto       position = ranges.erase(first, last);
            if (end > written.end)
                position = ranges.insert(position, {written.end, end});
            if (begin < written.begin)
                ranges.insert(position, {begin, written.begin});
        }
        bool Covered(const std::vector<Range> &ranges, Range requested)
        {
            const auto found =
                std::lower_bound(ranges.begin(), ranges.end(), requested.begin, [](auto range, auto begin) { return range.end <= begin; });
            return found != ranges.end() && found->begin <= requested.begin && found->end >= requested.end;
        }
        FrameError Invalid(const char *reason)
        {
            return {FrameErrorCode::COMPILE_FAILED, reason};
        }
        std::variant<FrameError, RasterImageView> NormalizeImageView(RasterImageView view, const Image::Descriptor &image, const char *rangeError)
        {
            if (view.baseMip >= image.mipLevels || view.baseLayer >= image.arrayLayers || !view.layerCount ||
                view.layerCount > image.arrayLayers - view.baseLayer || view.mipCount > image.mipLevels - view.baseMip)
                return Invalid(rangeError);
            if (view.type == ImageViewType::VIEW_2D && (image.arrayLayers != 1 || view.layerCount != 1))
                return FrameError{FrameErrorCode::UNSUPPORTED, "Array images require an array view even for a single layer"};
            if (!view.mipCount)
                view.mipCount = image.mipLevels - view.baseMip;
            return view;
        }
    } // namespace

    std::variant<FrameError, IndirectArgumentLayout> ResolveIndirectArgumentLayout(IndirectCommandKind kind, uint32_t count, uint32_t stride) noexcept
    {
        uint32_t commandSize = 0;
        switch (kind) {
        case IndirectCommandKind::DRAW: commandSize = sizeof(CmdDrawLinear); break;
        case IndirectCommandKind::DRAW_INDEXED: commandSize = sizeof(CmdDrawIndexed); break;
        case IndirectCommandKind::DISPATCH: commandSize = sizeof(CmdDispatch); break;
        default: return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid indirect command kind"};
        }
        if (!count || (kind == IndirectCommandKind::DISPATCH && count != 1))
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid indirect command count"};
        const uint32_t effectiveStride = stride ? stride : commandSize;
        if (effectiveStride < commandSize || effectiveStride % 4)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid indirect command stride"};
        if (count - 1 > (UINT64_MAX - commandSize) / effectiveStride)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Indirect command range overflows"};
        return IndirectArgumentLayout{effectiveStride, uint64_t(count - 1) * effectiveStride + commandSize};
    }

    std::variant<FrameError, std::vector<BufferContentRange>> ResolveInitializedBufferContents(const FrameGraphBuffer &buffer) noexcept
    {
        if (!buffer.size || !IsValidFrameBufferState(buffer.initial) || !IsValidFrameBufferState(buffer.final) ||
            buffer.initializedRanges.size() > MAX_BUFFER_INITIAL_RANGES || (buffer.initialized && !buffer.initializedRanges.empty()) ||
            (buffer.transient && (buffer.initialized || !buffer.initializedRanges.empty())))
            return Invalid("Invalid buffer initialization declaration");
        if (buffer.initialized)
            return std::vector<BufferContentRange>{{0, buffer.size}};
        auto ranges = buffer.initializedRanges;
        for (const auto &range : ranges)
            if (!range.size || range.offset >= buffer.size || range.size > buffer.size - range.offset)
                return Invalid("Invalid initialized buffer range");
        std::sort(ranges.begin(), ranges.end(), [](auto a, auto b) { return std::tie(a.offset, a.size) < std::tie(b.offset, b.size); });
        size_t merged = 0;
        for (const auto range : ranges) {
            if (merged && ranges[merged - 1].offset + ranges[merged - 1].size >= range.offset) {
                auto &previous = ranges[merged - 1];
                previous.size  = std::max(previous.offset + previous.size, range.offset + range.size) - previous.offset;
            } else {
                ranges[merged++] = range;
            }
        }
        ranges.resize(merged);
        return ranges;
    }

    bool ImageBoundaryState::operator==(const ImageBoundaryState &other) const noexcept
    {
        if (layouts.index() == other.layouts.index())
            return layouts == other.layouts;
        const auto *uniform  = std::get_if<ImageLayout>(&layouts);
        const auto &values   = std::get<std::vector<ImageLayout>>(uniform ? other.layouts : layouts);
        const auto  expected = uniform ? *uniform : std::get<ImageLayout>(other.layouts);
        return !values.empty() && std::all_of(values.begin(), values.end(), [&](auto value) { return value == expected; });
    }
    std::optional<FrameError> ValidateImageBoundaryState(const ImageBoundaryState &state, uint64_t count, bool final) noexcept
    {
        if (!count || count > MAX_FRAME_IMAGE_SUBRESOURCES)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Image boundary subresource budget exceeded"};
        const auto valid = [&](ImageLayout layout) { return layout < ImageLayout::END && (!final || layout != ImageLayout::UNDEFINED); };
        if (const auto *uniform = std::get_if<ImageLayout>(&state.layouts)) {
            if (!valid(*uniform))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid image boundary layout"};
        } else {
            const auto &values = std::get<std::vector<ImageLayout>>(state.layouts);
            if (values.size() != count || !std::all_of(values.begin(), values.end(), valid))
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Image boundary table must define every mip and layer with a valid layout"};
        }
        return {};
    }

    std::variant<FrameError, ResolvedImageContents> ResolveInitializedImageContents(const FrameGraphImage &image, uint32_t rangeBudget) noexcept
    {
        rangeBudget          = std::min(rangeBudget, MAX_FRAME_IMAGE_INITIAL_RANGES);
        const auto    &desc  = image.descriptor;
        const uint64_t count = uint64_t(desc.mipLevels) * desc.arrayLayers;
        if (!count || count > MAX_FRAME_IMAGE_SUBRESOURCES || image.initializedRanges.size() + image.initializedRegions.size() > 256)
            return Invalid("Image subresource or initialization declaration budget exceeded");
        if (!desc.extent.width || !desc.extent.height || uint64_t(desc.extent.width) * desc.extent.height > UINT64_MAX / 4 ||
            desc.mipLevels > std::bit_width(std::max(desc.extent.width, desc.extent.height)))
            return Invalid("Invalid image content dimensions");
        if (auto error = ValidateImageBoundaryState(image.initial, count))
            return *error;
        if (auto error = ValidateImageBoundaryState(image.final, count, true))
            return *error;
        const bool partial = !image.initializedRanges.empty() || !image.initializedRegions.empty();
        if (image.initializedContents && (image.initialized || partial || image.transient))
            return Invalid("Normalized image contents exclude other initialization declarations");
        if ((partial && image.initialized) || ((image.initialized || partial) && (image.transient || image.initial == ImageLayout::UNDEFINED)))
            return Invalid("Invalid image initialization declaration");
        ResolvedImageContents result;
        auto                 &offsets = result.subresourceOffsets;
        offsets.reserve(static_cast<size_t>(count) + 1);
        offsets.push_back(0);
        for (uint32_t layer = 0; layer < desc.arrayLayers; ++layer)
            for (uint32_t mip = 0; mip < desc.mipLevels; ++mip) {
                const uint64_t texels = uint64_t(std::max(1u, desc.extent.width >> mip)) * std::max(1u, desc.extent.height >> mip);
                if (texels > UINT64_MAX - offsets.back())
                    return Invalid("Image content address overflow");
                offsets.push_back(offsets.back() + texels);
            }
        auto reserveRanges = [&](uint32_t ranges) {
            if (ranges > rangeBudget - result.expandedRanges)
                return false;
            result.expandedRanges += ranges;
            return true;
        };
        if (image.initializedContents) {
            const auto &ranges = *image.initializedContents;
            if (ranges.size() > rangeBudget || !reserveRanges(static_cast<uint32_t>(ranges.size())))
                return Invalid("Initial image content range budget exceeded");
            uint64_t previousEnd = 0;
            for (size_t i = 0; i < ranges.size(); ++i) {
                const auto range = ranges[i];
                if (range.begin >= range.end || range.end > offsets.back() || (i && range.begin <= previousEnd))
                    return Invalid("Invalid normalized image content range");
                previousEnd = range.end;
            }
            result.ranges = ranges;
        }
        if (image.initialized) {
            if (!reserveRanges(1))
                return Invalid("Initial image content range budget exceeded");
            result.ranges.push_back({0, offsets.back()});
        }
        const AspectFlags aspect = desc.format == PixelFormat::D32 ? AspectFlagBit::DEPTH_BIT : AspectFlagBit::COLOR_BIT;
        for (const auto &range : image.initializedRanges) {
            if (range.aspectMask != aspect || !range.levels || !range.layers || range.baseLevel >= desc.mipLevels ||
                range.levels > desc.mipLevels - range.baseLevel || range.baseLayer >= desc.arrayLayers ||
                range.layers > desc.arrayLayers - range.baseLayer)
                return Invalid("Invalid initialized image range");
            if (!reserveRanges(range.layers))
                return Invalid("Initial image content range budget exceeded");
            for (uint32_t layer = range.baseLayer; layer < range.baseLayer + range.layers; ++layer) {
                const auto first = layer * desc.mipLevels + range.baseLevel;
                result.ranges.push_back({offsets[first], offsets[first + range.levels]});
            }
        }
        if (!image.initializedRegions.empty() &&
            (desc.imageType != ImageType::IMAGE_2D || !ColorFormat(desc.format) || desc.extent.depth != 1 || desc.samples != SampleCount::X1))
            return FrameError{FrameErrorCode::UNSUPPORTED,
                              "Partial image contents require single-sample RGBA8/BGRA8/RGBA16_FLOAT/RGBA32_FLOAT/R32_FLOAT 2D images"};
        for (const auto &region : image.initializedRegions) {
            if (region.mip >= desc.mipLevels || region.layer >= desc.arrayLayers)
                return Invalid("Invalid initialized image region subresource");
            const auto  width = std::max(1u, desc.extent.width >> region.mip), height = std::max(1u, desc.extent.height >> region.mip);
            const auto &rect = region.rectangle;
            if (rect.offset.x < 0 || rect.offset.y < 0 || !rect.extent.width || !rect.extent.height || uint32_t(rect.offset.x) >= width ||
                uint32_t(rect.offset.y) >= height || rect.extent.width > width - uint32_t(rect.offset.x) ||
                rect.extent.height > height - uint32_t(rect.offset.y))
                return Invalid("Invalid initialized image rectangle");
            const bool fullWidth = rect.extent.width == width;
            if (!reserveRanges(fullWidth ? 1u : rect.extent.height))
                return Invalid("Initial image content range budget exceeded");
            const auto first = offsets[region.layer * desc.mipLevels + region.mip] + uint64_t(rect.offset.y) * width + rect.offset.x;
            if (fullWidth)
                result.ranges.push_back({first, first + uint64_t(width) * rect.extent.height});
            else
                for (uint32_t row = 0; row < rect.extent.height; ++row)
                    result.ranges.push_back({first + uint64_t(row) * width, first + uint64_t(row) * width + rect.extent.width});
        }
        auto &ranges = result.ranges;
        std::sort(ranges.begin(), ranges.end(), [](auto a, auto b) { return std::tie(a.begin, a.end) < std::tie(b.begin, b.end); });
        size_t merged = 0;
        for (auto range : ranges) {
            if (merged && ranges[merged - 1].end >= range.begin)
                ranges[merged - 1].end = std::max(ranges[merged - 1].end, range.end);
            else
                ranges[merged++] = range;
        }
        ranges.resize(merged);
        auto span = ranges.begin();
        for (uint32_t subresource = 0; span != ranges.end() && subresource < count; ++subresource) {
            while (span != ranges.end() && span->end <= offsets[subresource])
                ++span;
            if (span != ranges.end() && span->begin < offsets[subresource + 1] && image.initial.At(subresource) == ImageLayout::UNDEFINED)
                return Invalid("Initialized texels require a defined initial layout on their subresource");
        }
        return result;
    }

    std::variant<FrameError, RasterBufferRange> ResolveFrameBufferRange(const FrameBufferBinding &binding, uint64_t bufferSize) noexcept
    {
        auto range = binding.range;
        if (binding.access >= FrameAccessMode::END || binding.kind >= FrameBufferBindingKind::END || !range.size || range.offset >= bufferSize ||
            binding.dynamicOffset > bufferSize - range.offset)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid declared buffer range/access"};
        range.offset += binding.dynamicOffset;
        if (range.size > bufferSize - range.offset)
            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Declared buffer range exceeds storage"};
        if (binding.kind == FrameBufferBindingKind::STORAGE) {
            const auto stride = binding.bufferKind == ShaderBufferKind::RAW ? 4u : binding.elementStride;
            if ((binding.resourceAccess != ShaderResourceAccess::READ_ONLY && binding.resourceAccess != ShaderResourceAccess::READ_WRITE) ||
                (binding.resourceAccess == ShaderResourceAccess::READ_ONLY && binding.access != FrameAccessMode::READ) ||
                (binding.bufferKind != ShaderBufferKind::RAW && binding.bufferKind != ShaderBufferKind::STRUCTURED) ||
                (binding.bufferKind == ShaderBufferKind::RAW && binding.elementStride) || !stride || stride % 4 || range.offset % stride ||
                range.size % stride)
                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid explicit storage buffer view or read-only access"};
        }
        return range;
    }

    std::variant<FrameError, RasterImageView>
    ResolveFrameImageView(const FrameImageBinding &binding, const Image::Descriptor &desc, bool storage) noexcept
    {
        if (binding.access >= FrameAccessMode::END || binding.kind >= FrameImageBindingKind::END ||
            (binding.view.type != ImageViewType::VIEW_2D && binding.view.type != ImageViewType::VIEW_2D_ARRAY))
            return Invalid("Invalid declared image view range/access");
        const auto resolved = NormalizeImageView(binding.view, desc, "Invalid declared image view range/access");
        if (const auto *error = std::get_if<FrameError>(&resolved))
            return *error;
        const auto &view = std::get<RasterImageView>(resolved);
        if (storage && (view.mipCount != 1 || desc.samples != SampleCount::X1))
            return Invalid("Compute storage images require a single mip and sample");
        return view;
    }

    std::vector<uint32_t> ResolveComputeDynamicOffsets(const FrameComputePass &pass, uint32_t set)
    {
        const auto                                   bindings = ResolveComputeBindings(pass);
        const FrameBindingLookup<FrameBufferBinding> buffers(bindings.buffers);
        std::vector<std::pair<uint32_t, uint32_t>>   ordered;
        for (const auto &resource : pass.shader->GetReflection().resources) {
            if (resource.set != set ||
                (resource.type != ShaderResourceType::UNIFORM_BUFFER_DYNAMIC && resource.type != ShaderResourceType::STORAGE_BUFFER_DYNAMIC))
                continue;
            const auto *found = buffers.Find(set, resource.binding);
            if (found != nullptr)
                ordered.emplace_back(resource.binding, found->dynamicOffset);
        }
        std::sort(ordered.begin(), ordered.end());
        std::vector<uint32_t> offsets;
        offsets.reserve(ordered.size());
        for (const auto &[binding, offset] : ordered)
            offsets.push_back(offset);
        return offsets;
    }

    namespace {
        std::optional<FrameError> ValidatePassKinds(const FrameGraphData &data, const FramePassResourceUses &uses, bool allowOverlappingWrites = false)
        {
            const auto isWritable = [](const FrameBufferUse &use) {
                return use.access != FrameAccessMode::READ ||
                       (use.kind == FrameBufferUseKind::STORAGE && use.resourceAccess != ShaderResourceAccess::READ_ONLY);
            };
            bool anyWritableBuffer = false;
            for (const auto &buf : uses.buffers) {
                if (isWritable(buf)) {
                    anyWritableBuffer = true;
                    break;
                }
            }
            if (anyWritableBuffer) {
                for (size_t i = 0; i < uses.buffers.size(); ++i) {
                    const auto &a      = uses.buffers[i];
                    const bool  aWrite = isWritable(a);
                    for (size_t j = 0; j < i; ++j) {
                        const auto &b = uses.buffers[j];
                        if (a.range.buffer.index != b.range.buffer.index)
                            continue;
                        const bool bWrite = isWritable(b);
                        if (!aWrite && !bWrite)
                            continue;
                        if (a.kind != b.kind)
                            return Invalid("A pass cannot combine writable storage with another buffer state");
                        if (a.resourceAccess != b.resourceAccess)
                            return Invalid("A pass cannot combine read-only and writable storage on one buffer");
                        if (!allowOverlappingWrites && a.range.offset < b.range.offset + b.range.size &&
                            b.range.offset < a.range.offset + a.range.size)
                            return Invalid("A pass has conflicting overlapping writable storage buffer accesses");
                    }
                }
            }
            struct ImageCellUse {
                FrameImageUseKind kind     = FrameImageUseKind::END;
                bool              hasWrite = false;
            };
            std::vector<std::vector<ImageCellUse>> imageKinds(data.images.size());
            for (const auto &use : uses.images) {
                const auto &desc  = data.images[use.image.index].descriptor;
                const auto &range = use.range;
                auto       &cells = imageKinds[use.image.index];
                if (cells.empty())
                    cells.resize(uint64_t(desc.mipLevels) * desc.arrayLayers);
                const bool writes = use.access != FrameAccessMode::READ;
                for (uint32_t layer = range.baseLayer; layer < range.baseLayer + range.layers; ++layer)
                    for (uint32_t mip = range.baseLevel; mip < range.baseLevel + range.levels; ++mip) {
                        auto &previous = cells[uint64_t(layer) * desc.mipLevels + mip];
                        if (previous.kind != FrameImageUseKind::END) {
                            if (previous.kind != use.kind)
                                return Invalid("A pass cannot use overlapping image views as both sampled and storage");
                            if (!allowOverlappingWrites && (previous.hasWrite || writes))
                                return Invalid("A pass has conflicting overlapping writable storage image accesses");
                        }
                        previous.kind     = use.kind;
                        previous.hasWrite = previous.hasWrite || writes;
                    }
            }
            return {};
        }
        std::optional<FrameError>
        ValidateComputeBindings(const FrameComputePass &pass, const ShaderReflection &reflection, const ComputeBindingDraft &bindings)
        {
            if (!pass.shader)
                return Invalid("Compute pass requires a shader");
            if (const auto *indirect = std::get_if<ComputeIndirectDispatch>(&pass.dispatch)) {
                const auto &arguments = indirect->arguments;
                const auto  layout    = std::get<IndirectArgumentLayout>(ResolveIndirectArgumentLayout(IndirectCommandKind::DISPATCH));
                if (arguments.offset % 4 || arguments.size < layout.size)
                    return Invalid("Invalid indirect dispatch argument range");
            } else {
                const auto &direct = std::get<CmdDispatch>(pass.dispatch);
                if (!direct.x || !direct.y || !direct.z)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Compute dispatch dimensions must be nonzero"};
            }
            if (!reflection.pushConstants.empty())
                return FrameError{FrameErrorCode::UNSUPPORTED, "Compute push constants are not implemented"};
            if (bindings.buffers.size() + bindings.images.size() + bindings.samplers.size() != reflection.resources.size())
                return Invalid("Compute bindings do not match shader reflection");
            const FrameBindingLookup<FrameBufferBinding>   buffers(bindings.buffers);
            const FrameBindingLookup<FrameImageBinding>    images(bindings.images);
            const FrameBindingLookup<RasterSamplerBinding> samplers(bindings.samplers);
            for (size_t i = 0; i < reflection.resources.size(); ++i) {
                const auto &resource = reflection.resources[i];
                if (resource.count != 1 || resource.descriptorArray || resource.set >= MAX_SHADER_SETS || resource.binding >= 32)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Unsupported compute descriptor shape"};
                for (size_t j = 0; j < i; ++j)
                    if (reflection.resources[j].set == resource.set && reflection.resources[j].binding == resource.binding)
                        return Invalid("Duplicate reflected compute binding");
                switch (resource.type) {
                case ShaderResourceType::SAMPLER: {
                    const auto *found = samplers.Find(resource.set, resource.binding);
                    if (!found || !found->sampler || resource.sampler != ShaderSamplerType::REGULAR)
                        return Invalid("Missing compute sampler binding");
                    break;
                }
                case ShaderResourceType::SAMPLED_IMAGE: {
                    const auto *found = images.Find(resource.set, resource.binding);
                    if (!found || found->access != FrameAccessMode::READ ||
                        (found->kind != FrameImageBindingKind::REFLECTED && found->kind != FrameImageBindingKind::SAMPLED) ||
                        resource.texture.dimension != ShaderTextureDimension::D2 || resource.texture.multisampled ||
                        resource.texture.arrayed != (found->view.type == ImageViewType::VIEW_2D_ARRAY))
                        return Invalid("Invalid compute sampled image binding");
                    break;
                }
                case ShaderResourceType::STORAGE_IMAGE: {
                    const auto *found = images.Find(resource.set, resource.binding);
                    if (!found ||
                        (resource.access != ShaderResourceAccess::READ_ONLY && resource.access != ShaderResourceAccess::READ_WRITE) ||
                        (resource.access == ShaderResourceAccess::READ_ONLY && found->access != FrameAccessMode::READ) ||
                        resource.texture.dimension != ShaderTextureDimension::D2 || resource.texture.multisampled ||
                        (found->kind != FrameImageBindingKind::REFLECTED && found->kind != FrameImageBindingKind::STORAGE) ||
                        resource.texture.arrayed != (found->view.type == ImageViewType::VIEW_2D_ARRAY))
                        return Invalid("Invalid compute storage image binding");
                    break;
                }
                case ShaderResourceType::UNIFORM_BUFFER:
                case ShaderResourceType::UNIFORM_BUFFER_DYNAMIC: {
                    const auto *found = buffers.Find(resource.set, resource.binding);
                    if (!found || found->access != FrameAccessMode::READ ||
                        (found->kind != FrameBufferBindingKind::REFLECTED && found->kind != FrameBufferBindingKind::UNIFORM) ||
                        (resource.type == ShaderResourceType::UNIFORM_BUFFER && found->dynamicOffset))
                        return Invalid("Invalid compute uniform buffer binding");
                    break;
                }
                case ShaderResourceType::STORAGE_BUFFER:
                case ShaderResourceType::STORAGE_BUFFER_DYNAMIC: {
                    const auto *found = buffers.Find(resource.set, resource.binding);
                    if (!found || (found->kind != FrameBufferBindingKind::REFLECTED && found->kind != FrameBufferBindingKind::STORAGE) ||
                        (resource.type == ShaderResourceType::STORAGE_BUFFER && found->dynamicOffset) ||
                        (resource.access == ShaderResourceAccess::READ_ONLY && found->access != FrameAccessMode::READ) ||
                        (resource.access != ShaderResourceAccess::READ_ONLY && resource.access != ShaderResourceAccess::READ_WRITE))
                        return Invalid("Invalid compute storage buffer binding");
                    const auto stride = resource.bufferKind == ShaderBufferKind::RAW ? 4u : resource.elementStride;
                    if ((resource.bufferKind != ShaderBufferKind::RAW && resource.bufferKind != ShaderBufferKind::STRUCTURED) ||
                        (resource.bufferKind == ShaderBufferKind::RAW && resource.elementStride) || !stride || stride % 4 ||
                        found->range.offset % stride || found->dynamicOffset % stride || found->range.size % stride)
                        return Invalid("Compute storage buffer range does not match the shader storage shape");
                    break;
                }
                default: return FrameError{FrameErrorCode::UNSUPPORTED, "Unsupported compute resource type"};
                }
            }
            for (const auto &block : reflection.blocks) {
                const auto *found = buffers.Find(block.set, block.binding);
                if (!found || found->access != FrameAccessMode::READ || !block.size || block.size > found->range.size)
                    return Invalid("Compute uniform range does not cover reflected block");
            }
            return {};
        }
    } // namespace

    namespace {
        struct Use {
            uint32_t resource;
            Range    range;
        };
        struct Accesses {
            std::vector<Use>      reads, writes, defines;
            bool                  sideEffect              = false;
            bool                  preservesPreviousWrites = false;
            FramePassResourceUses resources;
        };
        void NormalizeUses(std::vector<Use> &uses)
        {
            std::sort(uses.begin(), uses.end(), [](const auto &a, const auto &b) {
                return std::tie(a.resource, a.range.begin, a.range.end) < std::tie(b.resource, b.range.begin, b.range.end);
            });
            size_t merged = 0;
            for (const auto use : uses) {
                if (merged && uses[merged - 1].resource == use.resource && uses[merged - 1].range.end >= use.range.begin)
                    uses[merged - 1].range.end = std::max(uses[merged - 1].range.end, use.range.end);
                else
                    uses[merged++] = use;
            }
            uses.resize(merged);
        }
        FrameError WithPass(FrameError error, uint32_t pass)
        {
            error.message = "pass=" + std::to_string(pass) + ": " + error.message;
            return error;
        }
        FrameError WithBuffer(FrameError error, GraphBufferHandle buffer, uint64_t offset, uint64_t size)
        {
            error.message += " buffer=" + std::to_string(buffer.index) + " graph=" + std::to_string(buffer.graph) +
                             " offset=" + std::to_string(offset) + " size=" + std::to_string(size);
            return error;
        }
        FrameError WithImage(FrameError error, GraphImageHandle image, const RasterImageView &view = {})
        {
            error.message += " image=" + std::to_string(image.index) + " graph=" + std::to_string(image.graph) +
                             " mip=" + std::to_string(view.baseMip) + " mipCount=" + std::to_string(view.mipCount) +
                             " layer=" + std::to_string(view.baseLayer) + " layerCount=" + std::to_string(view.layerCount);
            return error;
        }

        class FrameGraphAnalyzer {
        public:
            explicit FrameGraphAnalyzer(const FrozenFrameGraph &graph)
                : graph(graph), data(graph.GetData()), imageBase(static_cast<uint32_t>(data.buffers.size()))
            {
            }

            FrameGraphAnalysisResult Analyze()
            {
                if (auto error = ValidateResources())
                    return *error;
                if (auto error = CollectPassAccesses())
                    return *error;
                if (auto error = CollectExports())
                    return *error;
                return ValidateContents(CullPasses());
            }

        private:
            bool ChargeDeclarations(uint64_t count)
            {
                if (count > declarationsRemaining)
                    return false;
                declarationsRemaining -= count;
                return true;
            }
            bool CountGroups(const FrameBindingGroups &groups)
            {
                for (const auto &use : groups) {
                    if (!ChargeDeclarations(use.bufferUses.size()) || !ChargeDeclarations(use.imageUses.size()))
                        return false;
                    if (use.group) {
                        const auto &group = use.group->GetData();
                        if (!ChargeDeclarations(group.buffers.size()) || !ChargeDeclarations(group.images.size()) ||
                            !ChargeDeclarations(group.samplers.size()))
                            return false;
                    }
                }
                return true;
            }
            bool CountDeclarations(const BufferCopyPass &)
            {
                return ChargeDeclarations(2);
            }
            bool CountDeclarations(const BufferImageCopyPass &)
            {
                return ChargeDeclarations(2);
            }
            bool CountDeclarations(const FrameCustomPass &pass)
            {
                return ChargeDeclarations(pass.buffers.size()) && ChargeDeclarations(pass.images.size());
            }
            bool CountDeclarations(const FrameComputePass &pass)
            {
                return CountGroups(pass.groups) && ChargeDeclarations(std::holds_alternative<ComputeIndirectDispatch>(pass.dispatch) ? 1 : 0);
            }
            bool CountDeclarations(const ClearImagePass &)
            {
                return ChargeDeclarations(1);
            }
            bool CountDeclarations(const FrameRasterPass &pass)
            {
                uint64_t attachments = (pass.depth ? 1 : 0) + (pass.depth && pass.depth->resolve ? 1 : 0) + pass.inputAttachments.size();
                if (!pass.colors.empty()) {
                    attachments += pass.colors.size();
                    for (const auto &att : pass.colors)
                        if (att.resolve)
                            ++attachments;
                } else {
                    attachments += (pass.color != GraphImageHandle{} ? 1 : 0) + (pass.colorResolve ? 1 : 0);
                }
                if (!ChargeDeclarations(attachments) || !ChargeDeclarations(pass.draws.size()))
                    return false;
                for (const auto &draw : pass.draws)
                    if (!ChargeDeclarations(draw.vertices.size()) || !ChargeDeclarations(draw.attributes.size()) ||
                        !ChargeDeclarations(draw.blendStates.size()) || !ChargeDeclarations((draw.indexed ? 1 : 0) + (draw.indirect ? 1 : 0)) ||
                        !CountGroups(draw.groups))
                        return false;
                return true;
            }
            std::optional<FrameError> ChargeAccessWork(uint64_t count)
            {
                if (count > accessWorkRemaining)
                    return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Frame access work budget exceeded"};
                accessWorkRemaining -= count;
                return {};
            }
            bool ValidBuffer(GraphBufferHandle handle, uint64_t offset, uint64_t size) const
            {
                return handle.graph == graph.GetId() && handle.index < data.buffers.size() && size && offset < data.buffers[handle.index].size &&
                       size <= data.buffers[handle.index].size - offset;
            }

            bool ValidImage(GraphImageHandle handle) const
            {
                return handle.graph == graph.GetId() && handle.index < data.images.size();
            }

            std::optional<FrameError> ValidateResources()
            {
                if (!graph.GetId() || data.buffers.size() > MAX_GRAPH_BUFFERS || data.images.size() > MAX_GRAPH_IMAGES ||
                    data.passes.size() > MAX_GRAPH_PASSES || data.exports.size() > MAX_GRAPH_EXPORTS || data.imageExports.size() > MAX_GRAPH_EXPORTS)
                    return Invalid("Invalid graph identity or graph budget exceeded");
                initialBuffers.resize(data.buffers.size());
                for (size_t i = 0; i < data.buffers.size(); ++i) {
                    const auto &buffer = data.buffers[i];
                    if (bool(buffer.buffer) == bool(buffer.transient) || !buffer.size || !IsValidFrameBufferState(buffer.initial) ||
                        !IsValidFrameBufferState(buffer.final))
                        return WithBuffer(Invalid("Invalid buffer import"), {graph.GetId(), static_cast<uint32_t>(i)}, 0, buffer.size);
                    if (!buffer.initializedRanges.empty()) {
                        const auto contents = ResolveInitializedBufferContents(buffer);
                        if (const auto *error = std::get_if<FrameError>(&contents))
                            return WithBuffer(*error, {graph.GetId(), static_cast<uint32_t>(i)}, 0, buffer.size);
                        for (const auto &range : std::get<std::vector<BufferContentRange>>(contents))
                            initialBuffers[i].push_back({range.offset, range.offset + range.size});
                    }
                    if (buffer.transient) {
                        if (buffer.initialized || buffer.initial != CopyBufferState::COMMON || buffer.final != CopyBufferState::COMMON ||
                            buffer.size != buffer.transient->size || !buffer.transient->usage)
                            return WithBuffer(Invalid("Invalid transient buffer declaration"), {graph.GetId(), static_cast<uint32_t>(i)}, 0,
                                              buffer.size);
                        if (buffer.transient->memory != MemoryType::GPU_ONLY)
                            return WithBuffer({FrameErrorCode::UNSUPPORTED}, {graph.GetId(), static_cast<uint32_t>(i)}, 0, buffer.size);
                    }
                    for (size_t j = 0; j < i; ++j)
                        if (buffer.buffer && data.buffers[j].buffer.Get() == buffer.buffer.Get())
                            return WithBuffer(Invalid("Duplicate physical buffer import"), {graph.GetId(), static_cast<uint32_t>(i)}, 0, buffer.size);
                }
                initialContents.resize(data.images.size());
                uint32_t initialRangeBudget = MAX_FRAME_IMAGE_INITIAL_RANGES;
                imageOffsets.resize(data.images.size());
                uint64_t imageSubresources = 0;
                for (size_t i = 0; i < data.images.size(); ++i) {
                    const auto &image = data.images[i];
                    const auto &desc  = image.descriptor;
                    if (bool(image.image) == image.transient || !desc.extent.width || !desc.extent.height ||
                        uint64_t(desc.extent.width) * desc.extent.height > UINT64_MAX / 4 || !desc.mipLevels || !desc.arrayLayers ||
                        desc.mipLevels > std::bit_width(std::max(desc.extent.width, desc.extent.height)) ||
                        uint64_t(desc.mipLevels) * desc.arrayLayers > UINT32_MAX || (image.initial == ImageLayout::UNDEFINED && image.initialized))
                        return WithImage(Invalid("Invalid image import"), {graph.GetId(), static_cast<uint32_t>(i)});
                    if (!image.image.HasOwner() ||
                        (image.image.IsBorrowed() &&
                         (image.transient || image.initialized || desc.samples != SampleCount::X1 || desc.mipLevels != 1 || desc.arrayLayers != 1 ||
                          image.initial != ImageLayout::UNDEFINED || image.final != ImageLayout::PRESENT)))
                        return WithImage(Invalid("Presentation images require a borrowed output lease"), {graph.GetId(), static_cast<uint32_t>(i)});
                    if (!image.image.IsBorrowed())
                        for (const auto *boundary : {&image.initial, &image.final}) {
                            const auto *uniform = std::get_if<ImageLayout>(&boundary->layouts);
                            if (uniform ? *uniform == ImageLayout::PRESENT
                                        : std::ranges::find(std::get<std::vector<ImageLayout>>(boundary->layouts), ImageLayout::PRESENT) !=
                                              std::get<std::vector<ImageLayout>>(boundary->layouts).end())
                                return WithImage(FrameError{FrameErrorCode::UNSUPPORTED, "PRESENT requires a borrowed output lease"},
                                                 {graph.GetId(), static_cast<uint32_t>(i)});
                        }
                    imageSubresources += uint64_t(desc.mipLevels) * desc.arrayLayers;
                    if (imageSubresources > MAX_FRAME_IMAGE_SUBRESOURCES)
                        return WithImage(Invalid("Frame image subresource budget exceeded"), {graph.GetId(), static_cast<uint32_t>(i)});
                    auto contents = ResolveInitializedImageContents(image, initialRangeBudget);
                    if (const auto *error = std::get_if<FrameError>(&contents))
                        return WithImage(*error, {graph.GetId(), static_cast<uint32_t>(i)});
                    auto &resolved = std::get<ResolvedImageContents>(contents);
                    initialRangeBudget -= resolved.expandedRanges;
                    initialContents[i] = std::move(resolved.ranges);
                    imageOffsets[i]    = std::move(resolved.subresourceOffsets);
                    if (image.transient) {
                        if (image.initialized || image.initial != ImageLayout::UNDEFINED || image.final != ImageLayout::GENERAL || !desc.usage)
                            return WithImage(Invalid("Invalid transient image declaration"), {graph.GetId(), static_cast<uint32_t>(i)});
                        if (desc.memory != MemoryType::GPU_ONLY || desc.usage.TestBit(ImageUsageFlagBit::TRANSIENT))
                            return WithImage(FrameError{FrameErrorCode::UNSUPPORTED}, {graph.GetId(), static_cast<uint32_t>(i)});
                    }
                    if (desc.arrayLayers > UINT16_MAX)
                        return WithImage(FrameError{FrameErrorCode::UNSUPPORTED}, {graph.GetId(), static_cast<uint32_t>(i)});
                    if (desc.viewUsage.TestBit(ImageViewUsageFlagBit::CUBE_MAP_COMPATIBLE) &&
                        (desc.extent.width != desc.extent.height || desc.arrayLayers < 6 || desc.arrayLayers % 6))
                        return WithImage(Invalid("Invalid cube image declaration"), {graph.GetId(), static_cast<uint32_t>(i)});
                    if ((desc.format == PixelFormat::D32 &&
                         (desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET) || desc.usage.TestBit(ImageUsageFlagBit::STORAGE))) ||
                        (ColorFormat(desc.format) && desc.usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL)))
                        return WithImage(Invalid("Image format/usage mismatch"), {graph.GetId(), static_cast<uint32_t>(i)});
                    if (desc.imageType != ImageType::IMAGE_2D ||
                        (image.image.IsBorrowed() ? !ColorFormat(desc.format)
                                                  : (!ColorFormat(desc.format) && desc.format != PixelFormat::D32)) ||
                        desc.extent.depth != 1)
                        return WithImage(
                            FrameError{FrameErrorCode::UNSUPPORTED, "Only RGBA8/BGRA8/RGBA16_FLOAT/RGBA32_FLOAT/R32_FLOAT/D32 2D images are supported"},
                            {graph.GetId(), static_cast<uint32_t>(i)});
                    if (desc.samples != SampleCount::X1 &&
                        ((desc.samples != SampleCount::X2 && desc.samples != SampleCount::X4 && desc.samples != SampleCount::X8) ||
                         (desc.format == PixelFormat::RGBA32_SFLOAT || desc.format == PixelFormat::RG32_SFLOAT ||
                          desc.format == PixelFormat::R32_SFLOAT) ||
                         desc.mipLevels != 1 || desc.memory != MemoryType::GPU_ONLY || desc.viewUsage ||
                         desc.usage !=
                             ImageUsageFlags(desc.format == PixelFormat::D32 ? ImageUsageFlagBit::DEPTH_STENCIL : ImageUsageFlagBit::RENDER_TARGET)))
                        return WithImage(FrameError{FrameErrorCode::UNSUPPORTED,
                                                    "MSAA requires 2/4/8-sample RGBA8/RGBA16_FLOAT color or D32 depth storage with one mip"},
                                         {graph.GetId(), static_cast<uint32_t>(i)});
                    for (size_t j = 0; j < i; ++j)
                        if (image.image && data.images[j].image.Get() == image.image.Get())
                            return WithImage(Invalid("Duplicate physical image import"), {graph.GetId(), static_cast<uint32_t>(i)});
                }

                return {};
            }

            std::optional<FrameError> AddDeclaredBuffer(Accesses                 &out,
                                                        const FrameBufferBinding &binding,
                                                        bool                      descriptor,
                                                        FrameBufferBindingKind    kind,
                                                        const ShaderResource     *resource = nullptr)
            {
                if ((descriptor && (binding.set >= MAX_SHADER_SETS || binding.binding >= 32)) || binding.range.buffer.graph != graph.GetId() ||
                    binding.range.buffer.index >= data.buffers.size())
                    return WithBuffer(Invalid("Invalid declared buffer binding"), binding.range.buffer, binding.range.offset, binding.range.size);
                const auto &input    = data.buffers[binding.range.buffer.index];
                const auto  resolved = ResolveFrameBufferRange(binding, input.size);
                if (const auto *error = std::get_if<FrameError>(&resolved))
                    return WithBuffer(*error, binding.range.buffer, binding.range.offset, binding.range.size);
                const auto &range = std::get<RasterBufferRange>(resolved);
                const bool  read  = binding.access != FrameAccessMode::WRITE;
                const bool  write = binding.access != FrameAccessMode::READ;
                const auto usage = input.transient ? input.transient->usage : input.buffer->GetDescriptor().usage;
                if (usage && !usage.TestBit(kind == FrameBufferBindingKind::UNIFORM ? BufferUsageFlagBit::UNIFORM : BufferUsageFlagBit::STORAGE))
                    return WithBuffer(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Declared buffer kind does not match usage"},
                                      binding.range.buffer, binding.range.offset, binding.range.size);
                if (const auto error = ChargeAccessWork(1))
                    return WithBuffer(*error, range.buffer, range.offset, range.size);
                out.resources.buffers.push_back(
                    {range, kind == FrameBufferBindingKind::UNIFORM ? FrameBufferUseKind::UNIFORM : FrameBufferUseKind::STORAGE, binding.access,
                     resource ? resource->stages : ShaderStageFlags{}, resource ? resource->access : binding.resourceAccess,
                     resource ? resource->bufferKind : binding.bufferKind, resource ? resource->elementStride : binding.elementStride});
                const Use use{range.buffer.index, {range.offset, range.offset + range.size}};
                if (read)
                    out.reads.push_back(use);
                if (write) {
                    out.writes.push_back(use);
                    out.defines.push_back(use);
                }
                return {};
            }

            std::optional<FrameError>
            AddDeclaredImage(Accesses &out, const FrameImageBinding &binding, bool descriptor, bool storage, ShaderStageFlags stages = {})
            {
                if ((descriptor && (binding.set >= MAX_SHADER_SETS || binding.binding >= 32)) || !ValidImage(binding.image))
                    return WithImage(Invalid("Invalid declared image binding"), binding.image, binding.view);
                const auto &input = data.images[binding.image.index];
                const auto &desc  = input.descriptor;
                // Custom may span mips; the graph-wide MSAA usage check already excludes storage images.
                const auto resolved = ResolveFrameImageView(binding, desc, storage && descriptor);
                if (const auto *error = std::get_if<FrameError>(&resolved))
                    return WithImage(*error, binding.image, binding.view);
                const auto &view  = std::get<RasterImageView>(resolved);
                const bool  read  = binding.access != FrameAccessMode::WRITE;
                const bool  write = binding.access != FrameAccessMode::READ;
                if (read && !storage && !desc.usage.TestBit(ImageUsageFlagBit::SAMPLED))
                    return WithImage(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Declared image read lacks sampled usage"}, binding.image,
                                     binding.view);
                if ((write || storage) && !desc.usage.TestBit(ImageUsageFlagBit::STORAGE))
                    return WithImage(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Declared image write lacks storage usage"}, binding.image,
                                     binding.view);
                if (const auto error = ChargeAccessWork(uint64_t(view.layerCount) * view.mipCount))
                    return WithImage(*error, binding.image, view);
                out.resources.images.push_back({binding.image,
                                                {view.baseMip, view.mipCount, view.baseLayer, view.layerCount},
                                                storage ? FrameImageUseKind::STORAGE : FrameImageUseKind::SAMPLED,
                                                binding.access,
                                                stages});
                for (uint32_t layer = view.baseLayer; layer < view.baseLayer + view.layerCount; ++layer) {
                    const auto  first   = uint64_t(layer) * desc.mipLevels + view.baseMip;
                    const auto &offsets = imageOffsets[binding.image.index];
                    const Use   use{static_cast<uint32_t>(imageBase) + binding.image.index, {offsets[first], offsets[first + view.mipCount]}};
                    if (read)
                        out.reads.push_back(use);
                    if (write) {
                        out.writes.push_back(use);
                        out.defines.push_back(use);
                    }
                }
                return {};
            }

            struct PassDrawCache {
                struct DynamicSlot {
                    uint32_t              set      = 0;
                    uint32_t              binding  = 0;
                    RasterBufferRange     range;
                    ShaderStageFlags      stages;
                    const ShaderResource *resource = nullptr;
                };
                struct ValidatedBindings {
                    const Shader                                          *shader = nullptr;
                    std::array<const FrameBindingGroup *, MAX_SHADER_SETS> groups{};
                    std::array<uint32_t, MAX_SHADER_SETS>                  dynamicAllowedMask{};
                    std::vector<DynamicSlot>                               dynamicSlots;
                    uint64_t                                               workCharge   = 0;
                    size_t                                                 bindingCount = 0;
                };
                std::vector<ValidatedBindings>                                           validatedBindings;
                std::vector<std::pair<const Shader *, FrameBindingLookup<ShaderResource>>> shaderLookups;
                const RasterDraw                                                        *lastStaticGeoDraw = nullptr;
            };

            std::optional<FrameError> CollectDraw(const RasterDraw           &draw,
                                                  const FrameRasterPass      &raster,
                                                  const ResolvedRasterColors &colors,
                                                  Extent2D                    extent,
                                                  Accesses                   &access,
                                                  PassDrawCache              &passCache)
            {
                bool cacheableBindings = draw.shader != nullptr;
                for (size_t i = 0; cacheableBindings && i < MAX_SHADER_SETS; ++i) {
                    const auto &use = draw.groups[i];
                    if (!use.imageUses.empty() || (!use.group && !use.bufferUses.empty())) {
                        cacheableBindings = false;
                        break;
                    }
                    for (const auto &bu : use.bufferUses) {
                        if (bu.access != FrameAccessMode::READ) {
                            cacheableBindings = false;
                            break;
                        }
                    }
                }
                std::array<const FrameBindingGroup *, MAX_SHADER_SETS> groupPtrs{};
                if (cacheableBindings) {
                    for (size_t i = 0; i < MAX_SHADER_SETS; ++i)
                        groupPtrs[i] = draw.groups[i].group.get();
                }
                const PassDrawCache::ValidatedBindings *cachedBinding = nullptr;
                if (cacheableBindings) {
                    for (const auto &entry : passCache.validatedBindings) {
                        if (entry.shader == draw.shader.Get() && entry.groups == groupPtrs) {
                            bool overridesValid = true;
                            for (size_t set = 0; set < MAX_SHADER_SETS && overridesValid; ++set) {
                                uint32_t seen = 0;
                                for (const auto &bu : draw.groups[set].bufferUses) {
                                    if (bu.binding >= 32 || (seen & (1u << bu.binding)) != 0u ||
                                        (entry.dynamicAllowedMask[set] & (1u << bu.binding)) == 0u) {
                                        overridesValid = false;
                                        break;
                                    }
                                    seen |= (1u << bu.binding);
                                }
                            }
                            if (overridesValid) {
                                cachedBinding = &entry;
                                break;
                            }
                        }
                    }
                }
                std::optional<RasterBindingDraft> bindingsOpt;
                size_t                            bindingCount = 0;
                if (cachedBinding) {
                    bindingCount = cachedBinding->bindingCount;
                    if (const auto error = ChargeAccessWork(draw.vertices.size() + cachedBinding->workCharge +
                                                            (draw.indexed ? 1 : 0) + (draw.indirect ? 1 : 0)))
                        return *error;
                } else {
                    if (const auto error = ValidateBindingGroups(draw.shader.Get(), draw.groups))
                        return *error;
                    bindingsOpt  = ResolveRasterBindings(draw);
                    const auto &bindings = *bindingsOpt;
                    bindingCount = bindings.uniforms.size() + bindings.storage.size() + bindings.images.size() + bindings.samplers.size();
                    if (const auto error = ChargeAccessWork(draw.vertices.size() + bindings.uniforms.size() + bindings.storage.size() +
                                                            (draw.indexed ? 1 : 0) + (draw.indirect ? 1 : 0)))
                        return *error;
                }
                auto readBuffer = [&](const RasterBufferRange &range, FrameBufferUseKind kind, uint64_t extra = 0,
                                      ShaderStageFlags stages = ShaderStageFlagBit::VS, const ShaderResource *resource = nullptr) {
                    if (extra > UINT64_MAX - range.offset || !ValidBuffer(range.buffer, range.offset + extra, range.size))
                        return false;
                    const auto &input = data.buffers[range.buffer.index];
                    const auto  usage = input.transient ? input.transient->usage : input.buffer->GetDescriptor().usage;
                    if (usage && !usage.TestBit(FrameBufferUseUsage(kind)))
                        return false;
                    access.reads.push_back({range.buffer.index, {range.offset + extra, range.offset + extra + range.size}});
                    access.resources.buffers.push_back({{range.buffer, range.offset + extra, range.size},
                                                        kind,
                                                        FrameAccessMode::READ,
                                                        stages,
                                                        resource ? resource->access : ShaderResourceAccess::READ_ONLY,
                                                        resource ? resource->bufferKind : ShaderBufferKind::NONE,
                                                        resource ? resource->elementStride : 0});
                    return true;
                };
                const auto &r        = draw.scissor;
                const bool  indirect = draw.indirect.has_value();
                if (!draw.shader || (!indirect && !draw.indexed && (!draw.command.vertexCount || !draw.command.instanceCount)))
                    return Invalid("Invalid raster draw");
                if (draw.vertices.size() > MAX_VERTEX_BINDINGS || draw.attributes.size() > 16 || bindingCount > 32 ||
                    draw.depth.compare > CompareOp::ALWAYS || (draw.depth.write && !draw.depth.test) ||
                    ((draw.depth.test || draw.depth.write) && !raster.depth))
                    return Invalid("Invalid raster input budget or depth state");
                if (draw.depth.test && raster.depth->load == LoadOp::DONT_CARE)
                    return Invalid("Depth test reads undefined depth");
                if (raster.depth && raster.depth->readOnly && draw.depth.write)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Read-only depth attachment rejects depth writes"};
                if (!draw.blendStates.empty() && draw.blendStates.size() != colors.count)
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Raster draw blendStates count must match color attachment count"};
                if (indirect) {
                    const auto &value = *draw.indirect;
                    if (!value.drawCount || !value.arguments.size || value.arguments.offset % 4)
                        return Invalid("Invalid indirect draw declaration");
                    if (draw.indexed) {
                        const auto &command = draw.indexed->command;
                        if (command.indexCount || command.firstIndex || command.vertexOffset || command.firstInstance)
                            return Invalid("Indirect indexed draw must not carry explicit command counts");
                    } else if (draw.command.vertexCount || draw.command.firstVertex || draw.command.firstInstance) {
                        return Invalid("Indirect draw must not carry explicit command counts");
                    }
                    const auto layout = ResolveIndirectArgumentLayout(draw.indexed ? IndirectCommandKind::DRAW_INDEXED : IndirectCommandKind::DRAW,
                                                                      value.drawCount, value.stride);
                    if (const auto *error = std::get_if<FrameError>(&layout))
                        return *error;
                    if (std::get<IndirectArgumentLayout>(layout).size > value.arguments.size ||
                        !readBuffer(value.arguments, FrameBufferUseKind::INDIRECT, 0, ShaderStageFlags{}))
                        return WithBuffer(Invalid("Invalid indirect draw argument range"), value.arguments.buffer, value.arguments.offset,
                                          value.arguments.size);
                }
                const bool sameStaticGeo = [&]() {
                    if (indirect || !passCache.lastStaticGeoDraw)
                        return false;
                    const auto &prev = *passCache.lastStaticGeoDraw;
                    if (prev.vertices.size() != draw.vertices.size() || prev.attributes.size() != draw.attributes.size() ||
                        prev.indexed.has_value() != draw.indexed.has_value())
                        return false;
                    if (draw.indexed && (prev.indexed->type != draw.indexed->type || prev.indexed->range.buffer != draw.indexed->range.buffer ||
                                         prev.indexed->range.offset != draw.indexed->range.offset || prev.indexed->range.size != draw.indexed->range.size))
                        return false;
                    for (size_t i = 0; i < draw.vertices.size(); ++i) {
                        const auto &a = prev.vertices[i], &b = draw.vertices[i];
                        if (a.range.buffer != b.range.buffer || a.range.offset != b.range.offset || a.range.size != b.range.size ||
                            a.stride != b.stride || a.rate != b.rate)
                            return false;
                    }
                    for (size_t i = 0; i < draw.attributes.size(); ++i) {
                        const auto &a = prev.attributes[i], &b = draw.attributes[i];
                        if (a.location != b.location || a.binding != b.binding || a.offset != b.offset || a.format != b.format ||
                            a.semanticIndex != b.semanticIndex || a.semantic != b.semantic)
                            return false;
                    }
                    return true;
                }();
                if (draw.indexed) {
                    const auto &indexed = *draw.indexed;
                    const auto  bytes   = indexed.type == IndexType::U16 ? 2u : 4u;
                    if (!sameStaticGeo && ((indexed.type != IndexType::U16 && indexed.type != IndexType::U32) || indexed.range.offset % bytes ||
                                           indexed.range.size < bytes || indexed.range.size > UINT32_MAX ||
                                           !readBuffer(indexed.range, FrameBufferUseKind::INDEX)))
                        return WithBuffer(Invalid("Invalid index input range"), indexed.range.buffer, indexed.range.offset, indexed.range.size);
                    if (!indirect && (!indexed.command.indexCount || !indexed.command.instanceCount ||
                                      (uint64_t(indexed.command.firstIndex) + indexed.command.indexCount) * bytes > indexed.range.size))
                        return WithBuffer(Invalid("Invalid index input range"), indexed.range.buffer, indexed.range.offset, indexed.range.size);
                }
                for (const auto &stream : draw.vertices) {
                    if (!sameStaticGeo && (!stream.stride || stream.stride > 2048 || stream.range.size > UINT32_MAX || stream.range.offset % 4 ||
                                           stream.stride % 4 || stream.rate > VertexInputRate::PER_INSTANCE || stream.range.size < stream.stride ||
                                           !readBuffer(stream.range, FrameBufferUseKind::VERTEX)))
                        return WithBuffer(Invalid("Invalid vertex input range/stride"), stream.range.buffer, stream.range.offset, stream.range.size);
                    if (indirect)
                        continue;
                    const auto instanceCount = draw.indexed ? draw.indexed->command.instanceCount : draw.command.instanceCount;
                    const auto firstInstance = draw.indexed ? draw.indexed->command.firstInstance : draw.command.firstInstance;
                    if ((stream.rate == VertexInputRate::PER_INSTANCE &&
                         (uint64_t(firstInstance) + instanceCount) * stream.stride > stream.range.size) ||
                        (!draw.indexed && stream.rate == VertexInputRate::PER_VERTEX &&
                         (uint64_t(draw.command.firstVertex) + draw.command.vertexCount) * stream.stride > stream.range.size))
                        return WithBuffer(Invalid("Draw exceeds vertex/instance range"), stream.range.buffer, stream.range.offset, stream.range.size);
                }
                if (!sameStaticGeo) {
                    for (size_t a = 0; a < draw.attributes.size(); ++a) {
                        const auto &attr         = draw.attributes[a];
                        const bool  integerSlots = attr.format == Format::U_RGBA8;
                        if (!integerSlots && (attr.format < Format::F_R32 || attr.format > Format::F_RGBA32))
                            return FrameError{FrameErrorCode::UNSUPPORTED, "Raster supports float and U_RGBA8 vertex attributes"};
                        const auto bytes = integerSlots ? 4u : static_cast<uint32_t>(attr.format) * 4;
                        if (attr.binding >= draw.vertices.size() || attr.location >= 16 || attr.offset % 4 || attr.semantic.empty() ||
                            attr.semantic.size() > 64 || attr.semantic.find('\0') != std::string::npos ||
                            attr.offset > draw.vertices[attr.binding].stride || bytes > draw.vertices[attr.binding].stride - attr.offset)
                            return Invalid("Invalid vertex attribute");
                        for (size_t b = 0; b < a; ++b)
                            if (draw.attributes[b].location == attr.location ||
                                (draw.attributes[b].semantic == attr.semantic && draw.attributes[b].semanticIndex == attr.semanticIndex))
                                return Invalid("Duplicate vertex attribute");
                    }
                    if (!indirect)
                        passCache.lastStaticGeoDraw = &draw;
                }
                if (cachedBinding) {
                    // Re-validate and record pass read ranges for per-draw dynamic uniform offsets.
                    for (const auto &slot : cachedBinding->dynamicSlots) {
                        uint32_t dynOffset = 0;
                        for (const auto &bu : draw.groups[slot.set].bufferUses) {
                            if (bu.binding == slot.binding) {
                                dynOffset = bu.dynamicOffset;
                                break;
                            }
                        }
                        if (!readBuffer(slot.range, FrameBufferUseKind::UNIFORM, dynOffset, slot.stages, slot.resource))
                            return WithBuffer(Invalid("Invalid uniform input range/set"), slot.range.buffer, slot.range.offset, slot.range.size);
                    }
                } else {
                    const auto &bindings = *bindingsOpt;
                    bool        occupied[MAX_SHADER_SETS][32]{};
                    auto bind = [&](uint32_t set, uint32_t binding) {
                        if (set >= MAX_SHADER_SETS || binding >= 32 || occupied[set][binding])
                            return false;
                        occupied[set][binding] = true;
                        return true;
                    };
                    auto lookupIt = std::ranges::find(passCache.shaderLookups, draw.shader.Get(),
                                                      &std::pair<const Shader *, FrameBindingLookup<ShaderResource>>::first);
                    if (lookupIt == passCache.shaderLookups.end()) {
                        passCache.shaderLookups.emplace_back(draw.shader.Get(), FrameBindingLookup<ShaderResource>(draw.shader->GetReflection().resources));
                        lookupIt = passCache.shaderLookups.end() - 1;
                    }
                    const auto &reflection = lookupIt->second;
                    uint64_t    imageWork  = 0;
                    for (const auto &binding : bindings.uniforms) {
                        const auto *resource = reflection.Find(binding.set, binding.binding);
                        if (!bind(binding.set, binding.binding) || binding.range.size > 65536 ||
                            !readBuffer(binding.range, FrameBufferUseKind::UNIFORM, binding.dynamicOffset,
                                        resource ? resource->stages : ShaderStageFlags{}, resource))
                            return WithBuffer(Invalid("Invalid uniform input range/set"), binding.range.buffer, binding.range.offset, binding.range.size);
                    }
                    for (const auto &binding : bindings.storage) {
                        const auto *resource = reflection.Find(binding.set, binding.binding);
                        if (!bind(binding.set, binding.binding) || binding.dynamicOffset ||
                            !readBuffer(binding.range, FrameBufferUseKind::STORAGE, 0, resource ? resource->stages : ShaderStageFlags{}, resource)) {
                            return WithBuffer(Invalid("Invalid storage input range/set"), binding.range.buffer, binding.range.offset, binding.range.size);
                        }
                    }
                    for (const auto &binding : bindings.images) {
                        bool attachmentFeedback = !bind(binding.set, binding.binding) || !ValidImage(binding.image) ||
                                                  (raster.depth && !raster.depth->readOnly && binding.image == raster.depth->image) ||
                                                  (raster.depth && raster.depth->resolve && binding.image == raster.depth->resolve->image);
                        for (uint32_t i = 0; !attachmentFeedback && i < colors.count; ++i)
                            attachmentFeedback = binding.image == colors.attachments[i].image ||
                                                 (colors.attachments[i].resolve && binding.image == colors.attachments[i].resolve->image);
                        if (attachmentFeedback)
                            return WithImage(Invalid("Invalid sampled image binding or attachment feedback"), binding.image, binding.view);
                        const auto    &sampled            = data.images[binding.image.index].descriptor;
                        const auto    *resource           = reflection.Find(binding.set, binding.binding);
                        const uint32_t expectedComponents = GetImageFormatInfo(sampled.format).components;
                        if (sampled.format == PixelFormat::D32) {
                            if (!resource || resource->type != ShaderResourceType::SAMPLED_IMAGE ||
                                resource->texture.scalarType != ShaderScalarType::FLOAT || resource->texture.components != 1)
                                return Invalid("Depth sampling requires a float scalar texture binding");
                        } else if (resource && (resource->texture.scalarType != ShaderScalarType::FLOAT ||
                                                resource->texture.components != expectedComponents)) {
                            return Invalid("Sampled image format component count does not match shader texture binding");
                        }
                        auto resolved = ResolveRasterImageView(binding.view, sampled);
                        if (const auto *error = std::get_if<FrameError>(&resolved))
                            return *error;
                        const auto    &view  = std::get<RasterImageView>(resolved);
                        const uint64_t units = uint64_t(view.layerCount) * view.mipCount;
                        imageWork += units;
                        if (const auto error = ChargeAccessWork(units))
                            return WithImage(*error, binding.image, view);
                        access.resources.images.push_back({binding.image,
                                                           {view.baseMip, view.mipCount, view.baseLayer, view.layerCount},
                                                           FrameImageUseKind::SAMPLED,
                                                           FrameAccessMode::READ,
                                                           resource ? resource->stages : ShaderStageFlags{}});
                        for (uint32_t layer = view.baseLayer; layer < view.baseLayer + view.layerCount; ++layer) {
                            const auto  first   = uint64_t(layer) * sampled.mipLevels + view.baseMip;
                            const auto &offsets = imageOffsets[binding.image.index];
                            access.reads.push_back({imageBase + binding.image.index, {offsets[first], offsets[first + view.mipCount]}});
                        }
                    }
                    for (const auto &binding : bindings.inputAttachments) {
                        if (!bind(binding.set, binding.binding) || !ValidImage(binding.image))
                            return WithImage(Invalid("Invalid input attachment binding"), binding.image, binding.view);
                        const auto *resource = reflection.Find(binding.set, binding.binding);
                        if (!resource || resource->type != ShaderResourceType::INPUT_ATTACHMENT)
                            return WithImage(Invalid("Input attachment binding requires INPUT_ATTACHMENT shader reflection"), binding.image,
                                             binding.view);
                        const auto passInput = std::ranges::find_if(
                            raster.inputAttachments, [&](const RasterInputAttachment &item) { return item.slot == resource->inputAttachmentIndex; });
                        if (passInput == raster.inputAttachments.end())
                            return WithImage(Invalid("Shader input attachment index has no matching pass inputAttachment"), binding.image, binding.view);
                        if (binding.image != passInput->image || binding.view.type != ImageViewType::VIEW_2D ||
                            binding.view.baseMip != passInput->view.mip || (binding.view.mipCount && binding.view.mipCount != 1) ||
                            binding.view.baseLayer != passInput->view.layer || binding.view.layerCount != 1)
                            return WithImage(Invalid("Input attachment draw binding does not match pass inputAttachment"), binding.image, binding.view);
                        const auto    &desc               = data.images[binding.image.index].descriptor;
                        const uint32_t expectedComponents = GetImageFormatInfo(desc.format).components;
                        if (resource->texture.multisampled != (desc.samples != SampleCount::X1) ||
                            resource->texture.scalarType != ShaderScalarType::FLOAT ||
                            (resource->texture.components != expectedComponents && resource->texture.components != 4))
                            return WithImage(Invalid("Input attachment format or sample count does not match shader reflection"), binding.image,
                                             binding.view);
                    }
                    for (const auto &binding : bindings.samplers)
                        if (!bind(binding.set, binding.binding) || !binding.sampler)
                            return Invalid("Invalid sampler binding");
                    if (auto error = ValidateRasterBindingsImpl(draw, draw.shader->GetReflection(), bindings))
                        return error;
                    if (cacheableBindings && passCache.validatedBindings.size() < 256) {
                        PassDrawCache::ValidatedBindings entry;
                        entry.shader       = draw.shader.Get();
                        entry.groups       = groupPtrs;
                        entry.workCharge   = bindings.uniforms.size() + bindings.storage.size() + imageWork;
                        entry.bindingCount = bindingCount;
                        for (const auto &res : draw.shader->GetReflection().resources) {
                            if (res.type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC && res.set < MAX_SHADER_SETS && res.binding < 32)
                                entry.dynamicAllowedMask[res.set] |= (1u << res.binding);
                        }
                        bool allUsesDynamic = true;
                        for (size_t set = 0; set < MAX_SHADER_SETS && allUsesDynamic; ++set) {
                            for (const auto &bu : draw.groups[set].bufferUses) {
                                if (bu.binding >= 32 || (entry.dynamicAllowedMask[set] & (1u << bu.binding)) == 0u) {
                                    allUsesDynamic = false;
                                    break;
                                }
                            }
                        }
                        const bool alreadyCached = std::ranges::any_of(passCache.validatedBindings, [&](const auto &existing) {
                            return existing.shader == entry.shader && existing.groups == entry.groups;
                        });
                        if (allUsesDynamic && !alreadyCached) {
                            for (const auto &binding : bindings.uniforms) {
                                if (binding.set < MAX_SHADER_SETS && binding.binding < 32 &&
                                    (entry.dynamicAllowedMask[binding.set] & (1u << binding.binding)) != 0u) {
                                    const auto *resource = reflection.Find(binding.set, binding.binding);
                                    entry.dynamicSlots.push_back({binding.set, binding.binding, binding.range,
                                                                  resource ? resource->stages : ShaderStageFlags{}, resource});
                                }
                            }
                            passCache.validatedBindings.push_back(std::move(entry));
                        }
                    }
                }
                const auto validBlend = [](const BlendState &blend) {
                    return blend.writeMask <= 0xF && blend.srcColor <= BlendFactor::ONE_MINUS_SRC1_ALPHA &&
                           blend.dstColor <= BlendFactor::ONE_MINUS_SRC1_ALPHA && blend.srcAlpha <= BlendFactor::ONE_MINUS_SRC1_ALPHA &&
                           blend.dstAlpha <= BlendFactor::ONE_MINUS_SRC1_ALPHA && blend.colorBlendOp <= BlendOp::SUBTRACT &&
                           blend.alphaBlendOp <= BlendOp::SUBTRACT;
                };
                if (!validBlend(draw.blend))
                    return Invalid("Invalid raster blend state");
                for (const auto &blend : draw.blendStates)
                    if (!validBlend(blend))
                        return Invalid("Invalid raster blend state");
                if (r.offset.x < 0 || r.offset.y < 0 || uint32_t(r.offset.x) >= extent.width || uint32_t(r.offset.y) >= extent.height ||
                    r.extent.width > extent.width - r.offset.x || r.extent.height > extent.height - r.offset.y ||
                    ((!r.extent.width || !r.extent.height) && (r.extent.width || r.extent.height || r.offset.x || r.offset.y)))
                    return Invalid("Invalid draw scissor");

                return {};
            }

            std::optional<FrameError> CollectAccess(const BufferCopyPass &copy, Accesses &access)
            {
                if (!ValidBuffer(copy.source, copy.sourceOffset, copy.size))
                    return WithBuffer(Invalid("Invalid buffer copy source range"), copy.source, copy.sourceOffset, copy.size);
                if (!ValidBuffer(copy.destination, copy.destinationOffset, copy.size) || copy.source == copy.destination)
                    return WithBuffer(Invalid("Invalid buffer copy destination range or same-buffer copy"), copy.destination, copy.destinationOffset,
                                      copy.size);
                const auto srcUsage = data.buffers[copy.source.index].transient ? data.buffers[copy.source.index].transient->usage
                                                                                : data.buffers[copy.source.index].buffer->GetDescriptor().usage;
                const auto dstUsage = data.buffers[copy.destination.index].transient
                                          ? data.buffers[copy.destination.index].transient->usage
                                          : data.buffers[copy.destination.index].buffer->GetDescriptor().usage;
                if ((srcUsage && !srcUsage.TestBit(BufferUsageFlagBit::TRANSFER_SRC)) ||
                    (dstUsage && !dstUsage.TestBit(BufferUsageFlagBit::TRANSFER_DST)))
                    return WithBuffer(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Buffer copy requires matching transfer usage"}, copy.destination,
                                      copy.destinationOffset, copy.size);
                if (const auto error = ChargeAccessWork(2))
                    return *error;
                access.reads.push_back({copy.source.index, {copy.sourceOffset, copy.sourceOffset + copy.size}});
                access.writes.push_back({copy.destination.index, {copy.destinationOffset, copy.destinationOffset + copy.size}});
                access.defines = access.writes;
                access.resources.buffers.push_back({{copy.source, copy.sourceOffset, copy.size}, FrameBufferUseKind::COPY_SOURCE});
                access.resources.buffers.push_back(
                    {{copy.destination, copy.destinationOffset, copy.size}, FrameBufferUseKind::COPY_DESTINATION, FrameAccessMode::WRITE});

                return {};
            }
            std::optional<FrameError> CollectAccess(const BufferImageCopyPass &copy, Accesses &access)
            {
                const auto           &region      = copy.region;
                const auto           &subresource = region.subRange;
                const RasterImageView view{ImageViewType::VIEW_2D, subresource.level, 1, subresource.baseLayer, subresource.layers};
                if (!ValidImage(copy.image) || copy.direction >= ImageCopyDirection::END)
                    return WithImage(Invalid("Invalid image copy handle/direction"), copy.image, view);
                const auto &desc       = data.images[copy.image.index].descriptor;
                const bool  uploadCopy = copy.direction == ImageCopyDirection::BUFFER_TO_IMAGE;
                if (subresource.level >= desc.mipLevels || subresource.baseLayer >= desc.arrayLayers || !subresource.layers ||
                    subresource.layers > desc.arrayLayers - subresource.baseLayer)
                    return WithImage(Invalid("Invalid image copy mip/layer"), copy.image, view);
                const auto width  = std::max(1u, desc.extent.width >> subresource.level);
                const auto height = std::max(1u, desc.extent.height >> subresource.level);
                if (!region.imageExtent.width || !region.imageExtent.height || region.imageExtent.depth != 1 || region.imageOffset.x < 0 ||
                    region.imageOffset.y < 0 || region.imageOffset.z || uint32_t(region.imageOffset.x) >= width ||
                    uint32_t(region.imageOffset.y) >= height || region.imageExtent.width > width - region.imageOffset.x ||
                    region.imageExtent.height > height - region.imageOffset.y)
                    return WithImage(Invalid("Invalid image copy extent/offset"), copy.image, view);
                if (desc.samples != SampleCount::X1 || !ColorFormat(desc.format) ||
                    subresource.layers != 1 || (subresource.aspectMask && subresource.aspectMask != AspectFlagBit::COLOR_BIT))
                    return FrameError{FrameErrorCode::UNSUPPORTED,
                                      "Image copies require one RGBA8/BGRA8/RGBA16_FLOAT/RGBA32_FLOAT/R32_FLOAT color mip/layer"};
                if ((region.bufferRowLength && region.bufferRowLength < region.imageExtent.width) ||
                    (region.bufferImageHeight && region.bufferImageHeight < region.imageExtent.height))
                    return WithImage(Invalid("Image copy buffer pitch is smaller than the rectangle"), copy.image, view);
                const uint32_t texelBytes = GetImageFormatInfo(desc.format).blockSize;
                const uint64_t rowBytes   = uint64_t(region.imageExtent.width) * texelBytes;
                const uint64_t rowPitch   = uint64_t(region.bufferRowLength ? region.bufferRowLength : region.imageExtent.width) * texelBytes;
                if (rowPitch > INT32_MAX)
                    return WithImage(Invalid("Image copy row pitch exceeds the supported byte range"), copy.image, view);
                const uint64_t bytes = uint64_t(region.imageExtent.height - 1) * rowPitch + rowBytes;
                if (region.bufferOffset % texelBytes || !ValidBuffer(copy.buffer, region.bufferOffset, bytes))
                    return WithBuffer(Invalid("Invalid image copy buffer range/alignment"), copy.buffer, region.bufferOffset, bytes);
                const auto unit        = subresource.baseLayer * desc.mipLevels + subresource.level;
                const auto imageOffset = imageOffsets[copy.image.index][unit] + uint64_t(region.imageOffset.y) * width + region.imageOffset.x;
                const auto bufferRows  = rowPitch == rowBytes ? 1u : region.imageExtent.height;
                const auto imageRows   = region.imageExtent.width == width ? 1u : region.imageExtent.height;
                if (const auto error = ChargeAccessWork(uint64_t(bufferRows) + imageRows))
                    return WithImage(*error, copy.image, view);
                if (!desc.usage.TestBit(uploadCopy ? ImageUsageFlagBit::TRANSFER_DST : ImageUsageFlagBit::TRANSFER_SRC))
                    return WithImage(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Image copy requires matching transfer image usage"}, copy.image,
                                     view);
                const auto bufUsage = data.buffers[copy.buffer.index].transient ? data.buffers[copy.buffer.index].transient->usage
                                                                                : data.buffers[copy.buffer.index].buffer->GetDescriptor().usage;
                if (bufUsage && !bufUsage.TestBit(uploadCopy ? BufferUsageFlagBit::TRANSFER_SRC : BufferUsageFlagBit::TRANSFER_DST))
                    return WithBuffer(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Image copy requires matching transfer buffer usage"}, copy.buffer,
                                      region.bufferOffset, bytes);
                auto &bufferUses = copy.direction == ImageCopyDirection::BUFFER_TO_IMAGE ? access.reads : access.writes;
                auto &imageUses  = copy.direction == ImageCopyDirection::BUFFER_TO_IMAGE ? access.writes : access.reads;
                for (uint32_t row = 0; row < bufferRows; ++row) {
                    const auto first = region.bufferOffset + row * rowPitch;
                    const auto count = bufferRows == 1 ? bytes : rowBytes;
                    bufferUses.push_back({copy.buffer.index, {first, first + count}});
                    const bool upload = copy.direction == ImageCopyDirection::BUFFER_TO_IMAGE;
                    access.resources.buffers.push_back({{copy.buffer, first, count},
                                                        upload ? FrameBufferUseKind::COPY_SOURCE : FrameBufferUseKind::COPY_DESTINATION,
                                                        upload ? FrameAccessMode::READ : FrameAccessMode::WRITE});
                }
                for (uint32_t row = 0; row < imageRows; ++row) {
                    const auto     first = imageOffset + uint64_t(row) * width;
                    const uint64_t count = imageRows == 1 ? uint64_t(region.imageExtent.width) * region.imageExtent.height : region.imageExtent.width;
                    imageUses.push_back({imageBase + copy.image.index, {first, first + count}});
                }
                access.defines    = access.writes;
                const bool upload = copy.direction == ImageCopyDirection::BUFFER_TO_IMAGE;
                access.resources.images.push_back({copy.image,
                                                   {subresource.level, 1, subresource.baseLayer, 1},
                                                   upload ? FrameImageUseKind::COPY_DESTINATION : FrameImageUseKind::COPY_SOURCE,
                                                   upload ? FrameAccessMode::WRITE : FrameAccessMode::READ});

                return {};
            }
            std::optional<FrameError> CollectAccess(const FrameComputePass &compute, Accesses &access)
            {
                if (!compute.shader)
                    return Invalid("Compute pass requires a shader");
                if (const auto error = ValidateBindingGroups(compute.shader.Get(), compute.groups))
                    return *error;
                const auto bindings = ResolveComputeBindings(compute);
                if (auto error = ValidateComputeBindings(compute, compute.shader->GetReflection(), bindings))
                    return *error;
                const FrameBindingLookup<ShaderResource> resources(compute.shader->GetReflection().resources);
                for (const auto &binding : bindings.buffers) {
                    const auto *resource = resources.Find(binding.set, binding.binding);
                    if (!resource)
                        return Invalid("Missing compute buffer reflection");
                    const bool uniform =
                        resource->type == ShaderResourceType::UNIFORM_BUFFER || resource->type == ShaderResourceType::UNIFORM_BUFFER_DYNAMIC;
                    if (auto error = AddDeclaredBuffer(access, binding, true,
                                                       uniform ? FrameBufferBindingKind::UNIFORM : FrameBufferBindingKind::STORAGE, resource))
                        return *error;
                }
                for (const auto &binding : bindings.images) {
                    const auto *resource = resources.Find(binding.set, binding.binding);
                    if (!resource)
                        return Invalid("Missing compute image reflection");
                    if (!ValidImage(binding.image))
                        return WithImage(Invalid("Invalid compute image binding"), binding.image, binding.view);
                    const auto     format             = data.images[binding.image.index].descriptor.format;
                    const uint32_t expectedComponents = GetImageFormatInfo(format).components;
                    if (expectedComponents != 4 &&
                        (resource->texture.scalarType != ShaderScalarType::FLOAT || resource->texture.components != expectedComponents))
                        return WithImage(Invalid("Sampled/storage image format component count does not match shader texture binding"),
                                         binding.image, binding.view);
                    if (auto error = AddDeclaredImage(access, binding, true, resource->type == ShaderResourceType::STORAGE_IMAGE, resource->stages))
                        return *error;
                }
                if (const auto *indirect = std::get_if<ComputeIndirectDispatch>(&compute.dispatch)) {
                    const auto &arguments = indirect->arguments;
                    if (!ValidBuffer(arguments.buffer, arguments.offset, arguments.size))
                        return Invalid("Invalid indirect dispatch argument range");
                    const auto &argBuf = data.buffers[arguments.buffer.index];
                    const auto  argUsage = argBuf.transient ? argBuf.transient->usage : argBuf.buffer->GetDescriptor().usage;
                    if (argUsage && !argUsage.TestBit(BufferUsageFlagBit::INDIRECT))
                        return WithBuffer(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Indirect dispatch buffer lacks indirect usage"},
                                          arguments.buffer, arguments.offset, arguments.size);
                    if (const auto error = ChargeAccessWork(1))
                        return WithBuffer(*error, arguments.buffer, arguments.offset, arguments.size);
                    // Indirect dispatch may run zero workgroups at runtime; do not cull upstream writes.
                    access.preservesPreviousWrites = true;
                    access.reads.push_back({arguments.buffer.index, {arguments.offset, arguments.offset + arguments.size}});
                    access.resources.buffers.push_back({arguments, FrameBufferUseKind::INDIRECT, FrameAccessMode::READ});
                }
                if (auto error = ValidatePassKinds(data, access.resources))
                    return *error;

                return {};
            }
            std::optional<FrameError> CollectAccess(const FrameCustomPass &custom, Accesses &access)
            {
                if (!custom.encoder || (custom.buffers.empty() && custom.images.empty() && !custom.sideEffect))
                    return Invalid("Custom pass requires an encoder and declared work");
                for (const auto &binding : custom.buffers) {
                    if ((binding.kind != FrameBufferBindingKind::UNIFORM && binding.kind != FrameBufferBindingKind::STORAGE) ||
                        (binding.kind == FrameBufferBindingKind::UNIFORM && binding.access != FrameAccessMode::READ))
                        return Invalid("Custom buffers require explicit uniform/read or storage access");
                    if (auto error = AddDeclaredBuffer(access, binding, false, binding.kind))
                        return *error;
                }
                for (const auto &binding : custom.images) {
                    if ((binding.kind != FrameImageBindingKind::SAMPLED && binding.kind != FrameImageBindingKind::STORAGE) ||
                        (binding.kind == FrameImageBindingKind::SAMPLED && binding.access != FrameAccessMode::READ))
                        return Invalid("Custom images require explicit sampled/read or storage access");
                    if (auto error = AddDeclaredImage(access, binding, false, binding.kind == FrameImageBindingKind::STORAGE))
                        return *error;
                }
                if (auto error = ValidatePassKinds(data, access.resources, true))
                    return *error;

                return {};
            }
            std::optional<FrameError> CollectAccess(const ClearImagePass &clear, Accesses &access)
            {
                if (!ValidImage(clear.image))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid clear image handle"};
                const auto &desc    = data.images[clear.image.index].descriptor;
                const bool  isDepth = desc.format == PixelFormat::D32;
                const bool  isColor = ColorFormat(desc.format);
                if (!isColor && !isDepth)
                    return FrameError{FrameErrorCode::UNSUPPORTED, "ClearImagePass requires a supported color or D32 image"};
                if (isColor && !desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "ClearImagePass color target requires RENDER_TARGET usage"};
                if (isDepth &&
                    (!desc.usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL) || !std::isfinite(clear.depth) || clear.depth < 0.f || clear.depth > 1.f))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "ClearImagePass depth target requires DEPTH_STENCIL usage and valid depth"};
                const auto        &range          = clear.range;
                const AspectFlags  expectedAspect = isDepth ? AspectFlagBit::DEPTH_BIT : AspectFlagBit::COLOR_BIT;
                if (!range.levels || !range.layers || range.baseLevel >= desc.mipLevels || range.levels > desc.mipLevels - range.baseLevel ||
                    range.baseLayer >= desc.arrayLayers || range.layers > desc.arrayLayers - range.baseLayer ||
                    (range.aspectMask && range.aspectMask != expectedAspect))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid ClearImagePass subresource range"};
                if (const auto error = ChargeAccessWork(uint64_t(range.levels) * range.layers))
                    return WithImage(*error, clear.image);
                const auto &offsets = imageOffsets[clear.image.index];
                for (uint32_t layer = range.baseLayer; layer < range.baseLayer + range.layers; ++layer) {
                    const auto first = uint64_t(layer) * desc.mipLevels + range.baseLevel;
                    const Use  use{imageBase + clear.image.index, {offsets[first], offsets[first + range.levels]}};
                    access.writes.push_back(use);
                    access.defines.push_back(use);
                }
                access.resources.images.push_back({clear.image,
                                                   {range.baseLevel, range.levels, range.baseLayer, range.layers, expectedAspect},
                                                   isDepth ? FrameImageUseKind::DEPTH_ATTACHMENT : FrameImageUseKind::COLOR_ATTACHMENT,
                                                   FrameAccessMode::WRITE});
                return {};
            }
            std::optional<FrameError> CollectAccess(const FrameRasterPass &raster, Accesses &access)
            {
                const auto resolvedColors = ResolveColorAttachments(raster);
                if (const auto *error = std::get_if<FrameError>(&resolvedColors))
                    return *error;
                const auto &colors   = std::get<ResolvedRasterColors>(resolvedColors);
                const bool  hasColor = colors.count > 0;
                if ((!hasColor && !raster.depth) || (raster.depth && !ValidImage(raster.depth->image)) || raster.draws.size() > 4096)
                    return Invalid("Invalid raster attachment or draw budget");
                uint64_t attachmentWork = colors.count + (raster.depth ? 1u : 0u) + (raster.depth && raster.depth->resolve ? 1u : 0u) +
                                          raster.inputAttachments.size();
                for (uint32_t i = 0; i < colors.count; ++i)
                    if (colors.attachments[i].resolve)
                        ++attachmentWork;
                if (const auto error = ChargeAccessWork(attachmentWork))
                    return *error;

                std::vector<std::pair<uint32_t, uint32_t>> attachmentSubresources;
                const auto                                 claimSubresource = [&](uint32_t imageIndex, uint32_t subresource) {
                    for (const auto &[existingImg, existingSub] : attachmentSubresources)
                        if (existingImg == imageIndex && existingSub == subresource)
                            return false;
                    attachmentSubresources.emplace_back(imageIndex, subresource);
                    return true;
                };

                Extent2D    extent{};
                SampleCount samples = SampleCount::X1;
                bool        hasRef  = false;
                std::array<ResolvedRasterAttachmentView, MAX_COLOR_ATTACHMENTS> colorViews{};
                for (uint32_t i = 0; i < colors.count; ++i) {
                    const auto &att = colors.attachments[i];
                    if (!ValidImage(att.image) || att.load > LoadOp::CLEAR || att.store > StoreOp::STORE)
                        return Invalid("Invalid raster attachment or draw budget");
                    const auto &desc = data.images[att.image.index].descriptor;
                    if (!ColorFormat(desc.format) || !desc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET))
                        return Invalid("Raster color requires a color render target");
                    auto resolved = ResolveRasterAttachmentView(att.view, desc);
                    if (const auto *error = std::get_if<FrameError>(&resolved))
                        return *error;
                    colorViews[i] = std::get<ResolvedRasterAttachmentView>(resolved);
                    if (!hasRef) {
                        extent  = colorViews[i].extent;
                        samples = desc.samples;
                        hasRef  = true;
                    } else if (colorViews[i].extent.width != extent.width || colorViews[i].extent.height != extent.height ||
                               desc.samples != samples) {
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Raster color attachments must match extent and sample count"};
                    }
                    if (!claimSubresource(att.image.index, colorViews[i].subresource))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Raster attachments cannot alias the same image subresource"};
                    if (att.resolve) {
                        const auto &resolve = *att.resolve;
                        if (!ValidImage(resolve.image) || desc.samples == SampleCount::X1 || att.load == LoadOp::DONT_CARE)
                            return Invalid("Invalid color resolve source/target or undefined source contents");
                        const auto &resolveDesc = data.images[resolve.image.index].descriptor;
                        auto        resView     = ResolveRasterAttachmentView(resolve.view, resolveDesc);
                        if (const auto *error = std::get_if<FrameError>(&resView))
                            return *error;
                        const auto &view = std::get<ResolvedRasterAttachmentView>(resView);
                        if (!claimSubresource(resolve.image.index, view.subresource))
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Raster attachments cannot alias the same image subresource"};
                        if (resolveDesc.samples != SampleCount::X1 || resolveDesc.format != desc.format || view.extent.width != extent.width ||
                            view.extent.height != extent.height || !resolveDesc.usage.TestBit(ImageUsageFlagBit::RENDER_TARGET))
                            return Invalid("Color resolve target must match format/extent and have one sample");
                        const auto &offsets = imageOffsets[resolve.image.index];
                        const Use   use{imageBase + resolve.image.index, {offsets[view.subresource], offsets[view.subresource + 1]}};
                        access.writes.push_back(use);
                        access.defines.push_back(use);
                        access.resources.images.push_back({resolve.image, view.range, FrameImageUseKind::COLOR_RESOLVE, FrameAccessMode::WRITE});
                    }
                }
                if (raster.depth) {
                    const auto &depth = *raster.depth;
                    if (!ValidImage(depth.image) || depth.load > LoadOp::CLEAR || depth.store > StoreOp::STORE || !std::isfinite(depth.clear) ||
                        depth.clear < 0.f || depth.clear > 1.f)
                        return Invalid("Invalid depth attachment");
                    if (depth.readOnly && (depth.load != LoadOp::LOAD || depth.store != StoreOp::STORE || depth.resolve.has_value()))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT,
                                          "Read-only depth attachment requires LoadOp::LOAD, StoreOp::STORE, and no resolve"};
                    const auto &desc          = data.images[depth.image.index].descriptor;
                    auto        depthResolved = ResolveRasterAttachmentView(depth.view, desc);
                    if (const auto *error = std::get_if<FrameError>(&depthResolved))
                        return *error;
                    const auto &view = std::get<ResolvedRasterAttachmentView>(depthResolved);
                    if (!hasRef) {
                        extent  = view.extent;
                        samples = desc.samples;
                        hasRef  = true;
                    }
                    if (desc.format != PixelFormat::D32 || !desc.usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL))
                        return Invalid("Depth view does not match raster extent/format/sample count");
                    if (desc.samples != samples || view.extent.width != extent.width || view.extent.height != extent.height)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Depth view does not match raster extent/format/sample count"};
                    if (!claimSubresource(depth.image.index, view.subresource))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Raster attachments cannot alias the same image subresource"};
                    const auto &offsets = imageOffsets[depth.image.index];
                    const Use   use{imageBase + depth.image.index, {offsets[view.subresource], offsets[view.subresource + 1]}};
                    if (depth.readOnly) {
                        access.reads.push_back(use);
                        access.resources.images.push_back({depth.image, view.range, FrameImageUseKind::DEPTH_ATTACHMENT, FrameAccessMode::READ});
                    } else {
                        if (depth.load == LoadOp::LOAD)
                            access.reads.push_back(use);
                        access.writes.push_back(use);
                        if (depth.store == StoreOp::STORE && depth.load != LoadOp::DONT_CARE)
                            access.defines.push_back(use);
                        access.resources.images.push_back({depth.image, view.range, FrameImageUseKind::DEPTH_ATTACHMENT,
                                                           depth.load == LoadOp::LOAD ? FrameAccessMode::READ_WRITE : FrameAccessMode::WRITE});
                        if (depth.resolve) {
                            const auto &resolve = *depth.resolve;
                            if (!ValidImage(resolve.image) || desc.samples == SampleCount::X1 || depth.load == LoadOp::DONT_CARE ||
                                (resolve.mode != DepthResolveMode::MINIMUM && resolve.mode != DepthResolveMode::MAXIMUM))
                                return Invalid("Invalid depth resolve source, target or mode");
                            const auto &target   = data.images[resolve.image.index].descriptor;
                            auto        resolved = ResolveRasterAttachmentView(resolve.view, target);
                            if (const auto *error = std::get_if<FrameError>(&resolved))
                                return *error;
                            const auto &targetView = std::get<ResolvedRasterAttachmentView>(resolved);
                            if (!claimSubresource(resolve.image.index, targetView.subresource))
                                return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Raster attachments cannot alias the same image subresource"};
                            if (target.format != PixelFormat::D32 || target.samples != SampleCount::X1 || target.memory != MemoryType::GPU_ONLY ||
                                !target.usage.TestBit(ImageUsageFlagBit::DEPTH_STENCIL) || targetView.extent.width != extent.width ||
                                targetView.extent.height != extent.height)
                                return Invalid("Depth resolve target must match D32 extent and have one sample");
                            const auto &targetOffsets = imageOffsets[resolve.image.index];
                            const Use   targetUse{imageBase + resolve.image.index,
                                                  {targetOffsets[targetView.subresource], targetOffsets[targetView.subresource + 1]}};
                            access.writes.push_back(targetUse);
                            access.defines.push_back(targetUse);
                            access.resources.images.push_back(
                                {resolve.image, targetView.range, FrameImageUseKind::DEPTH_RESOLVE, FrameAccessMode::WRITE});
                        }
                    }
                }

                if (raster.inputAttachments.size() > MAX_COLOR_ATTACHMENTS)
                    return Invalid("Input attachment count exceeds MAX_COLOR_ATTACHMENTS");
                bool usedInputSlots[MAX_COLOR_ATTACHMENTS]{};
                for (const auto &input : raster.inputAttachments) {
                    if (input.slot >= MAX_COLOR_ATTACHMENTS || usedInputSlots[input.slot] || !ValidImage(input.image))
                        return Invalid("Invalid or duplicate input attachment slot");
                    usedInputSlots[input.slot] = true;
                    const auto &imgEntry       = data.images[input.image.index];
                    const auto &desc           = imgEntry.descriptor;
                    if (!imgEntry.transient && !desc.usage.TestBit(ImageUsageFlagBit::INPUT_ATTACHMENT))
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Imported input attachment requires INPUT_ATTACHMENT usage"};
                    auto resolved = ResolveRasterAttachmentView(input.view, desc);
                    if (const auto *error = std::get_if<FrameError>(&resolved))
                        return *error;
                    const auto &view = std::get<ResolvedRasterAttachmentView>(resolved);
                    if (!hasRef || view.extent.width != extent.width || view.extent.height != extent.height || desc.samples != samples)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Input attachment must match raster extent and sample count"};
                    if (raster.depth && !raster.depth->readOnly && raster.depth->image == input.image &&
                        raster.depth->view.mip == input.view.mip && raster.depth->view.layer == input.view.layer)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Input attachment cannot alias writable depth attachment"};
                    if (raster.depth && raster.depth->resolve && raster.depth->resolve->image == input.image &&
                        raster.depth->resolve->view.mip == input.view.mip && raster.depth->resolve->view.layer == input.view.layer)
                        return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Input attachment cannot alias depth resolve target"};
                    for (uint32_t i = 0; i < colors.count; ++i) {
                        if (colors.attachments[i].resolve && colors.attachments[i].resolve->image == input.image &&
                            colors.attachments[i].resolve->view.mip == input.view.mip &&
                            colors.attachments[i].resolve->view.layer == input.view.layer)
                            return FrameError{FrameErrorCode::INVALID_ARGUMENT, "Input attachment cannot alias color resolve target"};
                        if (colors.attachments[i].image == input.image && colorViews[i].subresource == view.subresource) {
                            if (colors.attachments[i].load != LoadOp::LOAD)
                                return FrameError{FrameErrorCode::INVALID_ARGUMENT,
                                                  "Fetching a writable color attachment requires LoadOp::LOAD"};
                        }
                    }
                    const auto &offsets = imageOffsets[input.image.index];
                    const Use   use{imageBase + input.image.index, {offsets[view.subresource], offsets[view.subresource + 1]}};
                    access.reads.push_back(use);
                    access.resources.images.push_back(
                        {input.image, view.range, FrameImageUseKind::INPUT_ATTACHMENT, FrameAccessMode::READ, ShaderStageFlagBit::FS});
                }

                PassDrawCache passCache;
                for (const auto &draw : raster.draws) {
                    if (auto error = CollectDraw(draw, raster, colors, extent, access, passCache))
                        return error;
                }

                for (uint32_t i = 0; i < colors.count; ++i) {
                    const auto &att          = colors.attachments[i];
                    const auto &colorOffsets = imageOffsets[att.image.index];
                    const Use   image{imageBase + att.image.index,
                                      {colorOffsets[colorViews[i].subresource], colorOffsets[colorViews[i].subresource + 1]}};
                    if (att.load == LoadOp::LOAD)
                        access.reads.push_back(image);
                    access.writes.push_back(image);
                    if (att.store == StoreOp::STORE && att.load != LoadOp::DONT_CARE)
                        access.defines.push_back(image);
                    access.resources.images.push_back({att.image, colorViews[i].range, FrameImageUseKind::COLOR_ATTACHMENT,
                                                       att.load == LoadOp::LOAD ? FrameAccessMode::READ_WRITE : FrameAccessMode::WRITE});
                }

                return {};
            }

            std::optional<FrameError> CollectPassAccesses()
            {
                for (uint32_t i = 0; i < data.passes.size(); ++i)
                    if (!std::visit([&](const auto &pass) { return CountDeclarations(pass); }, data.passes[i]))
                        return WithPass({FrameErrorCode::OUT_OF_MEMORY, "Frame resource declaration budget exceeded"}, i);
                accesses.resize(data.passes.size());
                for (size_t i = 0; i < data.passes.size(); ++i) {
                    auto      &access = accesses[i];
                    const auto error  = std::visit(
                        [&](const auto &pass) {
                            access.sideEffect = pass.sideEffect;
                            return CollectAccess(pass, access);
                        },
                        data.passes[i]);
                    if (error)
                        return WithPass(*error, static_cast<uint32_t>(i));
                    NormalizeUses(access.reads);
                    NormalizeUses(access.writes);
                    NormalizeUses(access.defines);
                }
                return {};
            }
            std::optional<FrameError> CollectExports()
            {
                for (const auto &root : data.exports) {
                    if (!ValidBuffer(root.buffer, root.offset, root.size))
                        return WithBuffer(Invalid("Invalid buffer export"), root.buffer, root.offset, root.size);
                    roots.push_back({root.buffer.index, {root.offset, root.offset + root.size}});
                }
                for (auto root : data.imageExports) {
                    if (!ValidImage(root))
                        return WithImage(Invalid("Invalid image export"), root);
                    roots.push_back({imageBase + root.index, {0, imageOffsets[root.index].back()}});
                }

                return {};
            }

            std::vector<bool> CullPasses() const
            {
                std::vector<bool>               live(data.passes.size(), false);
                std::vector<std::vector<Range>> needed(data.buffers.size() + data.images.size());
                for (auto root : roots)
                    Include(needed[root.resource], root.range);
                for (size_t i = accesses.size(); i-- > 0;) {
                    const auto &access = accesses[i];
                    live[i]            = access.sideEffect;
                    for (auto write : access.writes)
                        live[i] = live[i] || Overlaps(needed[write.resource], write.range);
                    if (!live[i])
                        continue;
                    if (!access.preservesPreviousWrites)
                        for (auto write : access.writes)
                            Remove(needed[write.resource], write.range);
                    for (auto read : access.reads)
                        Include(needed[read.resource], read.range);
                }

                return live;
            }

            FrameError ContentError(const char *reason, const Use &use) const
            {
                auto error = Invalid(reason);
                error.message += use.resource < imageBase ? " buffer=" : " image=";
                error.message += std::to_string(use.resource < imageBase ? use.resource : use.resource - imageBase) + " range=[" +
                                 std::to_string(use.range.begin) + "," + std::to_string(use.range.end) + ")";
                return error;
            }

            FrameGraphAnalysisResult ValidateContents(const std::vector<bool> &live)
            {
                std::vector<std::vector<Range>> defined(data.buffers.size() + data.images.size());
                std::vector<bool>               used(defined.size(), false);
                for (uint32_t i = 0; i < data.buffers.size(); ++i) {
                    if (data.buffers[i].initialized)
                        defined[i].push_back({0, data.buffers[i].size});
                    else
                        defined[i] = std::move(initialBuffers[i]);
                }
                for (uint32_t i = 0; i < data.images.size(); ++i)
                    defined[imageBase + i] = std::move(initialContents[i]);
                FrameGraphAnalysis result;
                result.bufferLifetimes.resize(data.buffers.size());
                result.imageLifetimes.resize(data.images.size());
                result.finalImageContents.resize(data.images.size());
                result.passResourceUses.resize(data.passes.size());
                auto touch = [&](uint32_t resource, uint32_t pass) {
                    auto &lifetime = resource < imageBase ? result.bufferLifetimes[resource] : result.imageLifetimes[resource - imageBase];
                    lifetime.first = std::min(lifetime.first, pass);
                    lifetime.last  = std::max(lifetime.last, pass);
                    used[resource] = true;
                };
                for (uint32_t i = 0; i < accesses.size(); ++i) {
                    if (!live[i])
                        continue;
                    const auto &access = accesses[i];
                    for (auto read : access.reads) {
                        if (!Covered(defined[read.resource], read.range))
                            return WithPass(ContentError("Pass reads undefined contents", read), i);
                        touch(read.resource, i);
                    }
                    for (auto write : access.writes) {
                        Remove(defined[write.resource], write.range);
                        touch(write.resource, i);
                    }
                    for (auto write : access.defines)
                        Include(defined[write.resource], write.range);
                    result.livePasses.push_back(i);
                    result.passResourceUses[i] = std::move(accesses[i].resources);
                }
                for (auto root : roots) {
                    if (!Covered(defined[root.resource], root.range))
                        return ContentError("Export reads undefined contents", root);
                    touch(root.resource, static_cast<uint32_t>(data.passes.size()));
                }
                for (uint32_t i = 0; i < data.buffers.size(); ++i)
                    if (used[i])
                        result.usedBuffers.push_back(i);
                uint32_t remainingRanges = MAX_FRAME_IMAGE_INITIAL_RANGES;
                for (uint32_t i = 0; i < data.images.size(); ++i) {
                    if (!used[imageBase + i])
                        continue;
                    result.usedImages.push_back(i);
                    if (data.images[i].transient)
                        continue;
                    auto &ranges = defined[imageBase + i];
                    if (ranges.size() > remainingRanges)
                        return FrameError{FrameErrorCode::OUT_OF_MEMORY, "Final image content range budget exceeded"};
                    remainingRanges -= static_cast<uint32_t>(ranges.size());
                    result.finalImageContents[i] = std::make_shared<const std::vector<ImageContentSpan>>(std::move(ranges));
                }
                for (size_t i = 0; i < data.buffers.size(); ++i) {
                    const auto &buffer = data.buffers[i];
                    if (buffer.buffer) {
                        const auto actualSize = buffer.buffer->GetSize();
                        if ((buffer.buffer->GetDevice() || actualSize != 0) && buffer.size != actualSize)
                            return WithBuffer(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Imported buffer size does not match backing"},
                                              {graph.GetId(), static_cast<uint32_t>(i)}, 0, buffer.size);
                    }
                }
                for (size_t i = 0; i < data.images.size(); ++i) {
                    const auto &image = data.images[i];
                    if (image.image) {
                        const auto &actual = image.image->GetDescriptor();
                        if ((image.image->GetDevice() || actual.format != PixelFormat::UNDEFINED) && !IsSameImageStorage(image.descriptor, actual))
                            return WithImage(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Imported image descriptor does not match backing"},
                                             {graph.GetId(), static_cast<uint32_t>(i)});
                    }
                }
                return result;
            }

            const FrozenFrameGraph            &graph;
            const FrameGraphData              &data;
            const uint32_t                     imageBase;
            std::vector<std::vector<Range>>    initialBuffers, initialContents;
            std::vector<std::vector<uint64_t>> imageOffsets;
            std::vector<Accesses>              accesses;
            std::vector<Use>                   roots;
            uint64_t                           declarationsRemaining = MAX_FRAME_RESOURCE_DECLARATIONS;
            uint64_t                           accessWorkRemaining   = MAX_FRAME_ACCESS_WORK;
        };
    } // namespace

    FrameGraphAnalysisResult AnalyzeFrameGraph(const FrozenFrameGraph &graph) noexcept
    {
        return FrameGraphAnalyzer(graph).Analyze();
    }

    std::variant<FrameError, ResolvedRasterAttachmentView> ResolveRasterAttachmentView(const RasterAttachmentView &view,
                                                                                       const Image::Descriptor    &image) noexcept
    {
        if (image.imageType != ImageType::IMAGE_2D || (!ColorFormat(image.format) && image.format != PixelFormat::D32) ||
            (image.samples != SampleCount::X1 &&
             ((image.format == PixelFormat::RGBA32_SFLOAT || image.format == PixelFormat::RG32_SFLOAT || image.format == PixelFormat::R32_SFLOAT) ||
              image.mipLevels != 1 ||
              (image.samples != SampleCount::X2 && image.samples != SampleCount::X4 && image.samples != SampleCount::X8))))
            return FrameError{FrameErrorCode::UNSUPPORTED,
                              "Raster attachments require supported RGBA8/RGBA16_FLOAT/RGBA32_FLOAT/R32_FLOAT/D32 2D samples"};
        if (!image.extent.width || !image.extent.height || image.extent.depth != 1 || view.mip >= image.mipLevels || view.mip >= 32 ||
            view.layer >= image.arrayLayers || uint64_t(image.mipLevels) * image.arrayLayers > MAX_FRAME_IMAGE_SUBRESOURCES)
            return Invalid("Invalid raster attachment view range");
        return ResolvedRasterAttachmentView{{view.mip, 1, view.layer, 1},
                                            {std::max(1u, image.extent.width >> view.mip), std::max(1u, image.extent.height >> view.mip)},
                                            view.layer * image.mipLevels + view.mip};
    }
    std::variant<FrameError, RasterImageView> ResolveRasterImageView(const RasterImageView &input, const Image::Descriptor &image) noexcept
    {
        if ((input.type != ImageViewType::VIEW_2D && input.type != ImageViewType::VIEW_2D_ARRAY) || image.imageType != ImageType::IMAGE_2D ||
            (!ColorFormat(image.format) && image.format != PixelFormat::D32) || image.samples != SampleCount::X1 ||
            !image.usage.TestBit(ImageUsageFlagBit::SAMPLED))
            return FrameError{FrameErrorCode::UNSUPPORTED,
                              "Raster sampling requires RGBA8/BGRA8/RGBA16_FLOAT/RGBA32_FLOAT/R32_FLOAT/D32 2D/2D-array views"};
        return NormalizeImageView(input, image, "Invalid sampled image view range");
    }
    bool IsRasterResourceSupported(const ShaderResource &resource) noexcept
    {
        if (resource.count != 1 || resource.descriptorArray || resource.set >= MAX_SHADER_SETS || resource.binding >= 32)
            return false;
        switch (resource.type) {
        case ShaderResourceType::STORAGE_BUFFER:
            return resource.access == ShaderResourceAccess::READ_ONLY && resource.bufferKind == ShaderBufferKind::STRUCTURED &&
                   resource.elementStride && resource.elementStride <= 2048 && !(resource.elementStride % 4);
        case ShaderResourceType::UNIFORM_BUFFER:
        case ShaderResourceType::UNIFORM_BUFFER_DYNAMIC: return true;
        case ShaderResourceType::SAMPLER: return resource.sampler == ShaderSamplerType::REGULAR;
        case ShaderResourceType::SAMPLED_IMAGE:
            return resource.texture.dimension == ShaderTextureDimension::D2 && !resource.texture.multisampled &&
                   resource.texture.scalarType == ShaderScalarType::FLOAT &&
                   (resource.texture.components == 4 || resource.texture.components == 2 || resource.texture.components == 1);
        case ShaderResourceType::INPUT_ATTACHMENT:
            return resource.access == ShaderResourceAccess::READ_ONLY && resource.texture.dimension == ShaderTextureDimension::D2 &&
                   !resource.texture.arrayed && resource.texture.scalarType == ShaderScalarType::FLOAT &&
                   (resource.texture.components == 4 || resource.texture.components == 2 || resource.texture.components == 1) &&
                   resource.inputAttachmentIndex < MAX_COLOR_ATTACHMENTS && resource.stages == ShaderStageFlags(ShaderStageFlagBit::FS);
        default: return false;
        }
    }

    namespace {
        std::optional<FrameError>
        ValidateRasterBindingsImpl(const RasterDraw &draw, const ShaderReflection &reflection, const RasterBindingDraft &bindings)
        {
            for (const auto &use : draw.groups) {
                for (const auto &binding : use.bufferUses)
                    if (binding.access != FrameAccessMode::READ)
                        return Invalid("Raster buffer group use must be read-only");
                for (const auto &binding : use.imageUses)
                    if (binding.access != FrameAccessMode::READ)
                        return Invalid("Raster image group use must be read-only");
                if (use.group) {
                    for (const auto &binding : use.group->GetData().buffers)
                        if (binding.kind != FrameBufferBindingKind::UNIFORM && binding.kind != FrameBufferBindingKind::STORAGE)
                            return Invalid("Raster buffer group requires an explicit descriptor kind");
                    for (const auto &binding : use.group->GetData().images)
                        if (binding.kind != FrameImageBindingKind::SAMPLED && binding.kind != FrameImageBindingKind::INPUT_ATTACHMENT)
                            return Invalid("Raster image group requires a sampled or input-attachment descriptor");
                }
            }
            if (!reflection.pushConstants.empty())
                return FrameError{FrameErrorCode::UNSUPPORTED, "Raster push constants are not implemented"};
            if (reflection.resources.size() !=
                bindings.uniforms.size() + bindings.storage.size() + bindings.images.size() + bindings.inputAttachments.size() +
                    bindings.samplers.size())
                return Invalid("Raster bindings do not match shader reflection");
            const FrameBindingLookup<RasterUniformBinding> uniforms(bindings.uniforms);
            const FrameBindingLookup<RasterUniformBinding> storage(bindings.storage);
            const FrameBindingLookup<RasterImageBinding>   images(bindings.images);
            const FrameBindingLookup<RasterImageBinding>   inputAttachments(bindings.inputAttachments);
            const FrameBindingLookup<RasterSamplerBinding> samplers(bindings.samplers);
            std::array<uint32_t, MAX_SHADER_SETS> seenBindings{};
            for (size_t i = 0; i < reflection.resources.size(); ++i) {
                const auto &resource = reflection.resources[i];
                if (!IsRasterResourceSupported(resource))
                    return FrameError{FrameErrorCode::UNSUPPORTED, "Unsupported raster descriptor shape/type/count/set"};
                const uint32_t bit = 1u << resource.binding;
                if ((seenBindings[resource.set] & bit) != 0u)
                    return Invalid("Duplicate reflected binding");
                seenBindings[resource.set] |= bit;
                if (resource.type == ShaderResourceType::SAMPLED_IMAGE) {
                    const auto *binding = images.Find(resource.set, resource.binding);
                    if (!binding || resource.texture.arrayed != (binding->view.type == ImageViewType::VIEW_2D_ARRAY))
                        return Invalid("Missing sampled image binding or shader/view dimension mismatch");
                    continue;
                }
                if (resource.type == ShaderResourceType::INPUT_ATTACHMENT) {
                    const auto *binding = inputAttachments.Find(resource.set, resource.binding);
                    if (!binding || binding->view.type != ImageViewType::VIEW_2D || (binding->view.mipCount && binding->view.mipCount != 1) ||
                        binding->view.layerCount != 1)
                        return Invalid("Missing or invalid input attachment binding");
                    continue;
                }
                if (resource.type == ShaderResourceType::SAMPLER) {
                    if (!samplers.Find(resource.set, resource.binding))
                        return Invalid("Missing sampler binding");
                    continue;
                }
                const auto *found = uniforms.Find(resource.set, resource.binding);
                if (resource.type == ShaderResourceType::STORAGE_BUFFER) {
                    const auto *buffer = storage.Find(resource.set, resource.binding);
                    if (!buffer || buffer->dynamicOffset || !buffer->range.size || buffer->range.size % resource.elementStride ||
                        buffer->range.offset % resource.elementStride) {
                        return Invalid("Missing storage binding or incompatible element range");
                    }
                    continue;
                }
                if (!found || (resource.type == ShaderResourceType::UNIFORM_BUFFER && found->dynamicOffset))
                    return FrameError{FrameErrorCode::INVALID_ARGUMENT,
                                      "Missing uniform binding or unexpected dynamic offset set=" + std::to_string(resource.set) + " binding=" +
                                          std::to_string(resource.binding) + " type=" + std::to_string(static_cast<uint32_t>(resource.type))};
            }
            for (const auto &block : reflection.blocks) {
                const auto *found = uniforms.Find(block.set, block.binding);
                if (!found || !block.size || block.size > found->range.size)
                    return Invalid("Uniform range does not cover reflected block");
            }
            return {};
        }
    } // namespace

    std::optional<FrameError> ValidateRasterBindings(const RasterDraw &draw, const ShaderReflection &reflection) noexcept
    {
        if (const auto error = ValidateBindingGroups(draw.shader.Get(), draw.groups))
            return *error;
        const auto bindings = ResolveRasterBindings(draw);
        return ValidateRasterBindingsImpl(draw, reflection, bindings);
    }

    bool RasterPipelineLess(const RasterDraw &a, const RasterDraw &b) noexcept
    {
        auto blend = [](const BlendState &s) {
            return std::tuple{s.blendEn, s.writeMask, s.srcColor, s.dstColor, s.srcAlpha, s.dstAlpha, s.colorBlendOp, s.alphaBlendOp};
        };
        if (a.shader.Get() != b.shader.Get())
            return std::less<const Shader *>{}(a.shader.Get(), b.shader.Get());
        if (blend(a.blend) != blend(b.blend))
            return blend(a.blend) < blend(b.blend);
        if (a.blendStates.size() != b.blendStates.size())
            return a.blendStates.size() < b.blendStates.size();
        for (size_t i = 0; i < a.blendStates.size(); ++i)
            if (blend(a.blendStates[i]) != blend(b.blendStates[i]))
                return blend(a.blendStates[i]) < blend(b.blendStates[i]);
        if (a.depth != b.depth)
            return std::tie(a.depth.test, a.depth.write, a.depth.compare) < std::tie(b.depth.test, b.depth.write, b.depth.compare);
        if (a.attributes != b.attributes)
            return std::lexicographical_compare(a.attributes.begin(), a.attributes.end(), b.attributes.begin(), b.attributes.end(),
                                                [](const auto &x, const auto &y) {
                                                    return std::tie(x.location, x.binding, x.offset, x.format, x.semantic, x.semanticIndex) <
                                                           std::tie(y.location, y.binding, y.offset, y.format, y.semantic, y.semanticIndex);
                                                });
        if (a.vertices.size() != b.vertices.size())
            return a.vertices.size() < b.vertices.size();
        for (size_t i = 0; i < a.vertices.size(); ++i)
            if (a.vertices[i].stride != b.vertices[i].stride || a.vertices[i].rate != b.vertices[i].rate)
                return std::tie(a.vertices[i].stride, a.vertices[i].rate) < std::tie(b.vertices[i].stride, b.vertices[i].rate);
        return false;
    }
    PipelineState RasterPipelineState(const RasterDraw &draw, uint32_t colorAttachmentCount)
    {
        PipelineState result;
        const uint32_t count = std::min<uint32_t>(colorAttachmentCount, MAX_COLOR_ATTACHMENTS);
        result.blendStates.reserve(count);
        for (uint32_t i = 0; i < count; ++i)
            result.blendStates.push_back(ResolveDrawBlendState(draw, i));
        result.rasterState.depthClipEnable = true;
        result.depthStencil.depthTest      = draw.depth.test;
        result.depthStencil.depthWrite     = draw.depth.write;
        result.depthStencil.compareOp      = draw.depth.compare;
        for (uint32_t i = 0; i < draw.vertices.size(); ++i)
            result.vertexBindings.push_back({i, draw.vertices[i].stride, draw.vertices[i].rate});
        for (const auto &attr : draw.attributes)
            result.vertexAttributes.push_back({attr.location, attr.binding, attr.offset, attr.format, attr.semantic.c_str(), attr.semanticIndex});
        return result;
    }
} // namespace sky::aurora
