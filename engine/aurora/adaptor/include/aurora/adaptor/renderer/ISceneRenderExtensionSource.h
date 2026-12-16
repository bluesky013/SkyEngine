#pragma once

#include <aurora/renderer/IRenderFeature.h>
#include <aurora/renderer/RenderCommands.h>
#include <aurora/shader/ShaderFileSystem.h>

#include <cstdint>
#include <optional>
#include <span>

namespace sky::aurora {

    // Builtin host layouts share extension slots; runtime scene and editor UI never coexist in one host.
    namespace BuiltinRenderFeatureIndex {
        inline constexpr uint32_t RUNTIME_SCENE = 0;
        inline constexpr uint32_t EDITOR_UI     = 0;
        inline constexpr uint32_t EDITOR_SCENE  = 1;
        inline constexpr uint32_t PARTICLE      = 9;
        inline constexpr uint32_t WEATHER       = 10;
    } // namespace BuiltinRenderFeatureIndex

    class ISceneResourceSource;
    struct SceneExtensionSourceView {
        Uuid       world;
        ViewportId output;
        Vector3    cameraPosition{};
    };

    struct SceneExtensionSourceContext {
        RenderFeatureId                           scene;
        uint64_t                                  hostEpoch = 0;
        RendererInfo                              renderer;
        std::shared_ptr<ISceneResourceSource>     resources;
        std::span<const SceneExtensionSourceView> views;
        // Selected by the host; provider identities stay fixed until hostEpoch changes.
        ShaderResources shaders;
        // Feature indices with in-flight retirement commands; new registrations wait until retired.
        std::span<const uint32_t> retiringExtensions;
    };

    // Appends atomically on the main thread. The host retains BUSY packets and stops its renderer on rejection.
    class ISceneRenderExtensionSource {
    public:
        virtual ~ISceneRenderExtensionSource()                                                          = default;
        virtual std::optional<RendererError> Append(FramePacket &, const SceneExtensionSourceContext &) = 0;
    };

} // namespace sky::aurora
