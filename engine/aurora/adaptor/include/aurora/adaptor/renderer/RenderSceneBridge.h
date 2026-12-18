#pragma once

#include <aurora/adaptor/renderer/ISceneResourceSource.h>
#include <memory>
#include <span>

namespace sky {
    class Actor;
    class World;
} // namespace sky

namespace sky::aurora {
    class RenderSceneBridge {
    public:
        RenderSceneBridge(RendererInfo info, std::shared_ptr<ISceneResourceSource> resources);
        ~RenderSceneBridge();
        RenderSceneBridge(const RenderSceneBridge &)                                      = delete;
        RenderSceneBridge                           &operator=(const RenderSceneBridge &) = delete;
        void                                         SetWorld(World *world);
        void                                         EnableGeometrySnapshots(bool enabled);
        std::shared_ptr<const SceneGeometrySnapshot> GeometrySnapshot() const;
        // Resolve only live bridge identities; optional surface gating excludes unsupported highlight geometry.
        std::vector<RenderEntityRef> Entities(std::span<const Uuid> actors, bool staticOpaqueOnly = false) const;
        // The sole host seals/submits this packet after World::Tick; BUSY retains that same packet.
        // Extra drawable actors are borrowed for this Append, use distinct identities, and are omitted from World geometry snapshots.
        std::optional<RendererError> Append(FramePacket &packet, SceneId scene, ViewportId output = {}, std::span<Actor *const> extraActors = {});
        std::optional<ViewDesc>      Camera(SceneId scene, ViewportId output, Extent2D extent) const;
        void                         OnEvent(const RendererEvent &event);
        const std::vector<RendererError> &GetIssues() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> impl;
    };
} // namespace sky::aurora
