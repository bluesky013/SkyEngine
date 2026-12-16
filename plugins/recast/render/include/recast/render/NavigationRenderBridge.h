//
// Created on 2026/10/30.
//

#pragma once

#include <aurora/adaptor/renderer/ISceneResourceSource.h>
#include <navigation/NaviDebugGeometry.h>

namespace sky::ai {

    // The host supplies a collision-free entity slot and owns packet submission/retirement.
    class NavigationRenderBridge {
    public:
        void SetTint(const Vector4 &color);
        const Vector4 &GetTint() const
        {
            return tint;
        }

        bool               Append(aurora::FramePacket          &packet,
                                  aurora::RenderEntityRef       entity,
                                  aurora::RendererInfo          info,
                                  const NaviDebugGeometry      &geometry,
                                  aurora::ISceneResourceSource &resources,
                                  const Uuid                   &materialAsset);
        void               Clear(aurora::FramePacket &packet);
        void               OnEvent(const aurora::RendererEvent &event);
        void               OnRendererStopped();
        const std::string &GetError() const
        {
            return error;
        }

    private:
        bool PrepareMaterial(aurora::FramePacket &packet, aurora::RendererInfo info, aurora::ISceneResourceSource &resources, const Uuid &asset);
        void ReleaseMaterial(aurora::FramePacket &packet);
        aurora::RenderEntityRef                entity;
        aurora::RenderResourceKey              mesh, material;
        std::vector<aurora::RenderResourceKey> materialDependencies;
        Uuid                                   materialAsset;
        Vector4                                tint{0.1f, 0.85f, 0.25f, 0.6f};
        bool                                   tintDirty        = false;
        uint64_t                               resourceRevision = 0;
        uint64_t                               deviceEpoch = 0, geometryHash = 0, revision = 0;
        uint32_t                               generation = 1;
        bool                                   created = false, retiring = false, meshUploadPending = false;
        std::string                            error;
    };

} // namespace sky::ai
