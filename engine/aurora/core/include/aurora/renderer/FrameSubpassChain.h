#pragma once

#include <aurora/renderer/IRenderFeature.h>
#include <aurora/renderer/PassResourceBindings.h>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sky::aurora {

    // Unified raster subpass builder: Append=Write, Fetch=Read, Fetch+Append=Read-Write.
    // Automatically lowers to tile subpasses on TBDR/Vulkan or split passes + Ping-Pong on non-TBDR.
    class FrameSubpassChain {
    public:
        explicit FrameSubpassChain(FrameGraphBuildContext &context) noexcept;

        // Write a color attachment in the current subpass. Default LoadOp chooses LOAD if this
        // attachment was already fetched in this subpass or written earlier in the chain, else CLEAR.
        FrameSubpassChain &Append(GraphImageHandle                  image,
                                  std::optional<LoadOp>             load         = std::nullopt,
                                  StoreOp                           store        = StoreOp::STORE,
                                  ClearValue                        clear        = {0.f, 0.f, 0.f, 1.f},
                                  RasterAttachmentView              view         = {},
                                  std::optional<RasterColorResolve> resolve      = std::nullopt,
                                  uint32_t                          explicitSlot = UINT32_MAX);

        FrameSubpassChain &Depth(GraphImageHandle                  image,
                                 std::optional<LoadOp>             load     = std::nullopt,
                                 StoreOp                           store    = StoreOp::STORE,
                                 float                             clear    = 1.f,
                                 bool                              readOnly = false,
                                 RasterAttachmentView              view     = {},
                                 std::optional<RasterDepthResolve> resolve  = std::nullopt);

        // Pixel-local attachment read; starts a new subpass when following draws or a cleared write.
        // Combine with Append on the same (image, view) in one subpass for in-place Read-Write.
        FrameSubpassChain &Fetch(GraphImageHandle     image,
                                 RasterAttachmentView view         = {},
                                 uint32_t             explicitSlot = UINT32_MAX);

        FrameSubpassChain &NextSubpass();

        FrameSubpassChain &Draw(RasterDraw draw);
        FrameSubpassChain &Draw(RasterDraw draw, std::span<const PassResourceBindings *const> bindings);
        FrameSubpassChain &Fullscreen(RasterDraw draw);
        FrameSubpassChain &Fullscreen(RasterDraw draw, std::span<const PassResourceBindings *const> bindings);

        FrameSubpassChain &Label(std::string label);
        FrameSubpassChain &SideEffect(bool value = true);

        // Active GraphImageHandle after any non-TBDR Fetch+Append Ping-Pong redirection.
        GraphImageHandle Resolve(GraphImageHandle logicalImage) const noexcept;
        uint32_t         GetColorSlot(GraphImageHandle logicalImage, RasterAttachmentView view = {}) const noexcept;
        uint32_t         GetEmittedSubpassCount() const noexcept
        {
            return emittedSubpasses;
        }

        FrameOperationResult End();

    private:
        struct AttachmentKey {
            GraphImageHandle     image;
            RasterAttachmentView view;
            bool                 operator==(const AttachmentKey &) const = default;
        };
        struct AppendDecl {
            GraphImageHandle                  logicalImage;
            std::optional<LoadOp>             load;
            StoreOp                           store = StoreOp::STORE;
            ClearValue                        clear{0.f, 0.f, 0.f, 1.f};
            RasterAttachmentView              view;
            std::optional<RasterColorResolve> resolve;
            uint32_t                          explicitSlot = UINT32_MAX;
        };
        struct FetchDecl {
            GraphImageHandle     logicalImage;
            RasterAttachmentView view;
            uint32_t             explicitSlot = UINT32_MAX;
        };
        struct DepthDecl {
            GraphImageHandle                  logicalImage;
            std::optional<LoadOp>             load;
            StoreOp                           store    = StoreOp::STORE;
            float                             clear    = 1.f;
            bool                              readOnly = false;
            RasterAttachmentView              view;
            std::optional<RasterDepthResolve> resolve;
        };
        struct SubpassDraft {
            std::vector<AppendDecl>  appends;
            std::vector<FetchDecl>   fetches;
            std::optional<DepthDecl> depth;
            std::vector<RasterDraw>  draws;
            bool                     allFullscreen = true;
            bool                     sideEffect    = false;
            std::string              profileLabel;
            bool                     Empty() const noexcept
            {
                return appends.empty() && fetches.empty() && !depth.has_value() && draws.empty();
            }
        };

        static GraphImageHandle RemapHandleCallback(GraphImageHandle logical, const void *user) noexcept;
        void                    Fail(FrameError error);
        bool                    IsDepthImage(GraphImageHandle logicalImage) const noexcept;
        bool                    WasWrittenEarlier(const AttachmentKey &key) const noexcept;
        uint32_t                AssignColorSlot(const AttachmentKey &key, uint32_t explicitSlot);
        void                    SetActiveHandle(GraphImageHandle logicalImage, GraphImageHandle physicalImage);
        bool                    FlushCurrentSubpass();
        FrameSubpassChain      &AddDrawImpl(RasterDraw                                   draw,
                                            std::span<const PassResourceBindings *const> bindings,
                                            bool                                         fullscreen);

        FrameGraphBuildContext                          &context;
        DeviceCapability                                 caps;
        std::optional<FrameError>                        failure;
        SubpassDraft                                     current;
        std::vector<std::pair<AttachmentKey, uint32_t>>  colorSlots;
        std::vector<AttachmentKey>                       writtenAttachments;
        std::vector<std::pair<GraphImageHandle, GraphImageHandle>> activeHandles;
        uint32_t                                         emittedSubpasses = 0;
        bool                                             ended            = false;
    };

} // namespace sky::aurora
