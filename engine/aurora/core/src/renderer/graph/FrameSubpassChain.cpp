#include <aurora/renderer/FrameSubpassChain.h>

#include <algorithm>

namespace sky::aurora {

    FrameSubpassChain::FrameSubpassChain(FrameGraphBuildContext &ctx) noexcept : context(ctx), caps(ctx.GetDeviceCapability())
    {
    }

    GraphImageHandle FrameSubpassChain::RemapHandleCallback(GraphImageHandle logical, const void *user) noexcept
    {
        return static_cast<const FrameSubpassChain *>(user)->Resolve(logical);
    }

    void FrameSubpassChain::Fail(FrameError error)
    {
        if (!failure)
            failure = std::move(error);
    }

    bool FrameSubpassChain::IsDepthImage(GraphImageHandle logicalImage) const noexcept
    {
        const auto desc = context.GetImageDescriptor(Resolve(logicalImage));
        return desc.has_value() && desc->format == PixelFormat::D32;
    }

    bool FrameSubpassChain::WasWrittenEarlier(const AttachmentKey &key) const noexcept
    {
        return std::ranges::find(writtenAttachments, key) != writtenAttachments.end();
    }

    uint32_t FrameSubpassChain::AssignColorSlot(const AttachmentKey &key, uint32_t explicitSlot)
    {
        for (const auto &[existingKey, slot] : colorSlots) {
            if (existingKey == key) {
                if (explicitSlot != UINT32_MAX && explicitSlot != slot) {
                    Fail(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Conflicting explicit color slot for subpass chain attachment"});
                    return UINT32_MAX;
                }
                return slot;
            }
        }
        bool used[MAX_COLOR_ATTACHMENTS]{};
        for (const auto &[_, slot] : colorSlots)
            if (slot < MAX_COLOR_ATTACHMENTS)
                used[slot] = true;
        uint32_t chosen = explicitSlot;
        if (chosen == UINT32_MAX) {
            for (uint32_t s = 0; s < MAX_COLOR_ATTACHMENTS; ++s) {
                if (!used[s]) {
                    chosen = s;
                    break;
                }
            }
        }
        if (chosen >= MAX_COLOR_ATTACHMENTS || used[chosen]) {
            Fail(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Subpass chain exceeded or collided on color attachment slots"});
            return UINT32_MAX;
        }
        colorSlots.emplace_back(key, chosen);
        return chosen;
    }

    void FrameSubpassChain::SetActiveHandle(GraphImageHandle logicalImage, GraphImageHandle physicalImage)
    {
        for (auto &[logical, active] : activeHandles) {
            if (logical == logicalImage) {
                active = physicalImage;
                return;
            }
        }
        activeHandles.emplace_back(logicalImage, physicalImage);
    }

    GraphImageHandle FrameSubpassChain::Resolve(GraphImageHandle logicalImage) const noexcept
    {
        for (const auto &[logical, active] : activeHandles)
            if (logical == logicalImage)
                return active;
        return logicalImage;
    }

    uint32_t FrameSubpassChain::GetColorSlot(GraphImageHandle logicalImage, RasterAttachmentView view) const noexcept
    {
        const AttachmentKey key{logicalImage, view};
        for (const auto &[existingKey, slot] : colorSlots)
            if (existingKey == key)
                return slot;
        return UINT32_MAX;
    }

    FrameSubpassChain &FrameSubpassChain::Append(GraphImageHandle                  image,
                                                 std::optional<LoadOp>             load,
                                                 StoreOp                           store,
                                                 ClearValue                        clear,
                                                 RasterAttachmentView              view,
                                                 std::optional<RasterColorResolve> resolve,
                                                 uint32_t                          explicitSlot)
    {
        if (failure || ended)
            return *this;
        if (!current.draws.empty() && !FlushCurrentSubpass())
            return *this;
        if (image == GraphImageHandle{}) {
            Fail(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Subpass chain Append requires a valid graph image"});
            return *this;
        }
        if (AssignColorSlot({image, view}, explicitSlot) == UINT32_MAX)
            return *this;
        current.appends.push_back({image, load, store, clear, view, std::move(resolve), explicitSlot});
        return *this;
    }

    FrameSubpassChain &FrameSubpassChain::Depth(GraphImageHandle                  image,
                                                std::optional<LoadOp>             load,
                                                StoreOp                           store,
                                                float                             clear,
                                                bool                              readOnly,
                                                RasterAttachmentView              view,
                                                std::optional<RasterDepthResolve> resolve)
    {
        if (failure || ended)
            return *this;
        if (!current.draws.empty() && !FlushCurrentSubpass())
            return *this;
        if (image == GraphImageHandle{}) {
            Fail(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Subpass chain Depth requires a valid graph image"});
            return *this;
        }
        if (current.depth.has_value()) {
            Fail(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Subpass already declares a depth attachment"});
            return *this;
        }
        current.depth = DepthDecl{image, load, store, clear, readOnly, view, std::move(resolve)};
        return *this;
    }

    FrameSubpassChain &FrameSubpassChain::Fetch(GraphImageHandle image, RasterAttachmentView view, uint32_t explicitSlot)
    {
        if (failure || ended)
            return *this;
        if (image == GraphImageHandle{}) {
            Fail(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Subpass chain Fetch requires a valid graph image"});
            return *this;
        }
        bool needsNewSubpass = !current.draws.empty();
        if (!needsNewSubpass) {
            // Fetching an attachment cleared/written in a draw-less current subpass starts the next subpass;
            // fetching an attachment appended with LoadOp::LOAD in the same subpass stays in-place (Fetch+Append).
            for (const auto &app : current.appends) {
                if (app.logicalImage == image && app.view == view) {
                    const bool isLoad = app.load.has_value() && *app.load == LoadOp::LOAD;
                    if (!isLoad)
                        needsNewSubpass = true;
                    break;
                }
            }
            if (!needsNewSubpass && current.depth && current.depth->logicalImage == image && current.depth->view == view &&
                !current.depth->readOnly) {
                const bool isLoad = current.depth->load.has_value() && *current.depth->load == LoadOp::LOAD;
                if (!isLoad)
                    needsNewSubpass = true;
            }
        }
        if (needsNewSubpass && !FlushCurrentSubpass())
            return *this;
        for (const auto &existing : current.fetches) {
            if (existing.logicalImage == image && existing.view == view)
                return *this;
        }
        if (!IsDepthImage(image)) {
            if (AssignColorSlot({image, view}, explicitSlot) == UINT32_MAX)
                return *this;
        }
        current.fetches.push_back({image, view, explicitSlot});
        return *this;
    }

    FrameSubpassChain &FrameSubpassChain::NextSubpass()
    {
        if (failure || ended)
            return *this;
        if (!current.Empty())
            FlushCurrentSubpass();
        return *this;
    }

    FrameSubpassChain &FrameSubpassChain::AddDrawImpl(RasterDraw                                   draw,
                                                      std::span<const PassResourceBindings *const> bindings,
                                                      bool                                         fullscreen)
    {
        if (failure || ended)
            return *this;
        if (fullscreen) {
            if (draw.command.vertexCount == 0)
                draw.command.vertexCount = 3;
            if (draw.command.instanceCount == 0)
                draw.command.instanceCount = 1;
        }
        if (!bindings.empty()) {
            const auto applied = PassResourceBindings::Apply(context, draw, bindings, &FrameSubpassChain::RemapHandleCallback, this);
            if (const auto *error = std::get_if<FrameError>(&applied)) {
                Fail(*error);
                return *this;
            }
        }
        current.allFullscreen = current.allFullscreen && fullscreen;
        current.draws.push_back(std::move(draw));
        return *this;
    }

    FrameSubpassChain &FrameSubpassChain::Draw(RasterDraw draw)
    {
        return AddDrawImpl(std::move(draw), {}, false);
    }

    FrameSubpassChain &FrameSubpassChain::Draw(RasterDraw draw, std::span<const PassResourceBindings *const> bindings)
    {
        return AddDrawImpl(std::move(draw), bindings, false);
    }

    FrameSubpassChain &FrameSubpassChain::Fullscreen(RasterDraw draw)
    {
        return AddDrawImpl(std::move(draw), {}, true);
    }

    FrameSubpassChain &FrameSubpassChain::Fullscreen(RasterDraw draw, std::span<const PassResourceBindings *const> bindings)
    {
        return AddDrawImpl(std::move(draw), bindings, true);
    }

    FrameSubpassChain &FrameSubpassChain::Label(std::string label)
    {
        if (!failure && !ended)
            current.profileLabel = std::move(label);
        return *this;
    }

    FrameSubpassChain &FrameSubpassChain::SideEffect(bool value)
    {
        if (!failure && !ended)
            current.sideEffect = value;
        return *this;
    }

    bool FrameSubpassChain::FlushCurrentSubpass()
    {
        if (current.Empty())
            return true;

        FrameRasterPass pass;
        pass.sideEffect   = current.sideEffect;
        pass.profileLabel = std::move(current.profileLabel);
        pass.draws        = std::move(current.draws);

        auto isFetched = [&](GraphImageHandle logicalImage, RasterAttachmentView view) noexcept {
            for (const auto &f : current.fetches)
                if (f.logicalImage == logicalImage && f.view == view)
                    return true;
            return false;
        };

        std::vector<std::pair<GraphImageHandle, GraphImageHandle>> pendingRedirects;
        const bool useTileColorRead = caps.supportsTileLocalRead;
        const bool useTileDepthRead = caps.supportsDepthTileLocalRead;

        // Build color outputs (Append). On non-TBDR, Fetch+Append lowers via transient Ping-Pong.
        for (size_t i = 0; i < current.appends.size(); ++i) {
            const auto         &app        = current.appends[i];
            const AttachmentKey key{app.logicalImage, app.view};
            const bool          readWrite  = isFetched(app.logicalImage, app.view);
            const GraphImageHandle prevImg = Resolve(app.logicalImage);

            LoadOp resolvedLoad = LoadOp::CLEAR;
            if (app.load.has_value()) {
                resolvedLoad = *app.load;
            } else if (readWrite || WasWrittenEarlier(key)) {
                resolvedLoad = LoadOp::LOAD;
            }

            if (readWrite && resolvedLoad != LoadOp::LOAD) {
                Fail(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Fetching a writable color attachment requires LoadOp::LOAD"});
                return false;
            }

            RasterColorAttachment out;
            out.view    = app.view;
            out.store   = app.store;
            out.clear   = app.clear;
            out.resolve = app.resolve;

            if (useTileColorRead) {
                const uint32_t tileSlot = GetColorSlot(app.logicalImage, app.view);
                if (tileSlot == UINT32_MAX) {
                    Fail(FrameError{FrameErrorCode::INVALID_STATE, "Missing assigned color slot for subpass chain"});
                    return false;
                }
                out.image = prevImg;
                out.load  = resolvedLoad;
                out.slot  = tileSlot;
            } else {
                // Non-TBDR lowering uses dense output slots matching AURORA_TILE_COLOR_OUTPUT fallback.
                out.slot = static_cast<uint32_t>(i);
                if (readWrite) {
                    const auto desc = context.GetImageDescriptor(prevImg);
                    const bool fullCover =
                        !pass.draws.empty() && current.allFullscreen &&
                        std::ranges::all_of(pass.draws, [&](const RasterDraw &d) {
                            if (!d.scissor.extent.width && !d.scissor.extent.height)
                                return true;
                            return desc.has_value() && d.scissor.offset.x == 0 && d.scissor.offset.y == 0 &&
                                   d.scissor.extent.width == std::max(1u, desc->extent.width >> app.view.mip) &&
                                   d.scissor.extent.height == std::max(1u, desc->extent.height >> app.view.mip);
                        });
                    if (!desc || !context.IsTransientImage(prevImg) || !fullCover) {
                        Fail(FrameError{FrameErrorCode::UNSUPPORTED,
                                        "Non-TBDR Fetch+Append fallback requires a fullscreen pass on a transient color attachment"});
                        return false;
                    }
                    auto pingPongDesc = *desc;
                    pingPongDesc.usage |= ImageUsageFlagBit::RENDER_TARGET | ImageUsageFlagBit::SAMPLED;
                    auto created = context.CreateImage(pingPongDesc);
                    if (const auto *error = std::get_if<FrameError>(&created)) {
                        Fail(*error);
                        return false;
                    }
                    const auto nextImg = std::get<GraphImageHandle>(created);
                    out.image          = nextImg;
                    out.load           = LoadOp::CLEAR;
                    pendingRedirects.emplace_back(app.logicalImage, nextImg);
                } else {
                    out.image = prevImg;
                    out.load  = resolvedLoad;
                }
            }
            pass.colors.push_back(std::move(out));
        }

        if (current.depth) {
            const auto         &d = *current.depth;
            const AttachmentKey key{d.logicalImage, d.view};
            if (!d.readOnly && isFetched(d.logicalImage, d.view)) {
                Fail(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Fetching a writable depth attachment is not allowed"});
                return false;
            }
            LoadOp resolvedLoad = LoadOp::CLEAR;
            if (d.load.has_value()) {
                resolvedLoad = *d.load;
            } else if (d.readOnly || WasWrittenEarlier(key)) {
                resolvedLoad = LoadOp::LOAD;
            }
            pass.depth = RasterDepthAttachment{Resolve(d.logicalImage), resolvedLoad, d.store, d.clear, d.view, d.resolve, d.readOnly};
        }

        // Emit tile-local inputAttachments when supported by DeviceCapability; non-TBDR draws bind
        // fetched images via SAMPLED through PassResourceBindings::Fetch.
        auto findReflectedInputSlot = [&](GraphImageHandle physicalImage, RasterAttachmentView view) noexcept -> uint32_t {
            for (const auto &draw : pass.draws) {
                if (!draw.shader)
                    continue;
                const auto &refl    = draw.shader->GetReflection();
                const auto  bound   = ResolveRasterBindings(draw);
                for (const auto &ib : bound.inputAttachments) {
                    if (ib.image == physicalImage && ib.view.baseMip == view.mip && ib.view.baseLayer == view.layer) {
                        for (const auto &res : refl.resources)
                            if (res.set == ib.set && res.binding == ib.binding && res.type == ShaderResourceType::INPUT_ATTACHMENT)
                                return res.inputAttachmentIndex;
                    }
                }
            }
            return UINT32_MAX;
        };

        bool usedInputSlots[MAX_COLOR_ATTACHMENTS]{};
        for (const auto &f : current.fetches) {
            const bool             isDepth = IsDepthImage(f.logicalImage);
            const GraphImageHandle physImg = Resolve(f.logicalImage);
            if (isDepth) {
                if (!useTileDepthRead)
                    continue;
                uint32_t slot = f.explicitSlot;
                if (slot == UINT32_MAX)
                    slot = findReflectedInputSlot(physImg, f.view);
                if (slot == UINT32_MAX) {
                    for (uint32_t s = 0; s < MAX_COLOR_ATTACHMENTS; ++s) {
                        if (!usedInputSlots[s]) {
                            slot = s;
                            break;
                        }
                    }
                }
                if (slot >= MAX_COLOR_ATTACHMENTS || usedInputSlots[slot]) {
                    Fail(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid or colliding depth input attachment slot"});
                    return false;
                }
                usedInputSlots[slot] = true;
                pass.inputAttachments.push_back({slot, physImg, f.view});
            } else {
                if (!useTileColorRead)
                    continue;
                uint32_t slot = f.explicitSlot;
                if (slot == UINT32_MAX) {
                    if (!caps.tileLocalReadRequiresAlignedSlots)
                        slot = findReflectedInputSlot(physImg, f.view);
                    if (slot == UINT32_MAX)
                        slot = GetColorSlot(f.logicalImage, f.view);
                }
                if (slot >= MAX_COLOR_ATTACHMENTS || usedInputSlots[slot]) {
                    Fail(FrameError{FrameErrorCode::INVALID_ARGUMENT, "Invalid or colliding color input attachment slot"});
                    return false;
                }
                usedInputSlots[slot] = true;
                pass.inputAttachments.push_back({slot, physImg, f.view});
            }
        }

        const auto submitted = context.Raster(std::move(pass));
        if (const auto *error = std::get_if<FrameError>(&submitted)) {
            Fail(*error);
            return false;
        }

        for (const auto &app : current.appends) {
            const AttachmentKey key{app.logicalImage, app.view};
            if (!WasWrittenEarlier(key))
                writtenAttachments.push_back(key);
        }
        if (current.depth && !current.depth->readOnly) {
            const AttachmentKey key{current.depth->logicalImage, current.depth->view};
            if (!WasWrittenEarlier(key))
                writtenAttachments.push_back(key);
        }
        for (const auto &[logical, physical] : pendingRedirects)
            SetActiveHandle(logical, physical);

        ++emittedSubpasses;
        current = {};
        return true;
    }

    FrameOperationResult FrameSubpassChain::End()
    {
        if (ended)
            return failure ? FrameOperationResult{*failure} : FrameOperationResult{FrameOperationComplete{}};
        ended = true;
        if (failure)
            return *failure;
        if (!FlushCurrentSubpass())
            return *failure;
        return FrameOperationComplete{};
    }

} // namespace sky::aurora
