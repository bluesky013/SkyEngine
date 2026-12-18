//
// Launcher packet producer; native command ownership stays with IRenderer.
//

#pragma once

#include <aurora/adaptor/ILauncherSceneSource.h>
#include <aurora/adaptor/ShaderCacheHost.h>
#include <aurora/adaptor/renderer/RenderSceneProxy.h>
#include <aurora/adaptor/renderer/RendererHost.h>
#include <aurora/adaptor/renderer/SceneExtensionHost.h>
#include <aurora/rhi/Core.h>
#include <aurora/rhi/VulkanConfig.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <framework/window/IWindowEvent.h>
#include <framework/world/IGameWorld.h>

#include <memory>
#include <thread>
#include <vector>

namespace sky {
    struct StartArguments;
}

namespace sky::aurora {

    class IRendererProvider;

    // Reusable launcher host; Aurora.Render owns module lifecycle and runtime metadata.
    class AuroraModule : public sky::IWindowEvent, public sky::IGameWorldEvent, public ILauncherSceneSource {
    public:
        AuroraModule();
        AuroraModule(std::unique_ptr<IRendererProvider>, FileSystemPtr bundle);
        ~AuroraModule() override;

        bool                                                   Init(const sky::StartArguments &args);
        void                                                   Start();
        void                                                   Tick(float delta);
        void                                                   Shutdown();
        std::variant<RendererError, LauncherSceneRegistration> RegisterSceneSession(std::shared_ptr<ILauncherSceneSession> session) override;
        std::optional<RendererError>                           UnregisterSceneSession(LauncherSceneRegistration registration) override;
        void                                                   OnWindowResize(const WindowResizeEvent &) override;
        void                                                   OnSurfaceChanged(const NativeWindow *) override;
        void                                                   OnWindowClose(const NativeWindow *) override;
        void                                                   OnGameWorldChanged(World *world) override;

    private:
        std::optional<RendererError> ProcessArgs(const sky::StartArguments &args);
        void                         PollEvents();
        void                         Pump(float delta, bool produceScene);
        void                         UpdateOutput(FramePacket &);
        bool                         UpdateScene(FramePacket &);
        std::optional<RendererError> UpdateDefaultSceneSession();
        void                         Fail(const RendererError &);

        struct SceneSession;
        std::shared_ptr<SceneSession> sceneSession;
        Uuid                          sceneOwner        = Uuid::Create();
        uint64_t                      sessionGeneration = 0;
        uint32_t                      sceneGeneration   = 1;
        bool                          resetScene        = false;
        std::thread::id               sceneThread;
        RendererHost                  host;
        RenderSceneProxy              scene;
        std::unique_ptr<FramePacket>  pending;
        NativeWindow                 *window = nullptr;
        FileSystemPtr                 bundle;
        ShaderResources               shaderResources;
        SceneExtensionHost            extensionHost;
        std::shared_ptr<const void>   desiredSurfaceLease;
        std::shared_ptr<const void>   activeSurfaceLease;
        uintptr_t                     desiredSurface = 0;
        uintptr_t                     activeSurface  = 0;
        ViewportId                    viewport{0, 1};
        ViewId                        view{0, 1};
        ViewDesc                      viewDescription;
        enum class OutputState : uint8_t { ABSENT, LIVE, RETIRING };
        OutputState outputState = OutputState::ABSENT;
        Extent2D    extent{1280, 720};
        Extent2D    submittedExtent{1280, 720};
        uint64_t    sequence            = 0;
        double      elapsedSeconds      = 0.0;
        double      pendingDeltaSeconds = 0.0;
        uint64_t    revision            = 0;
        uint64_t    viewRevision        = 0;
        bool        viewCreated       = false;
        bool        replaceOutput     = false;
        bool        started           = false;
        bool        closed            = false;
        bool        retiring          = false;
        bool        pumping           = false;
        bool        shutdownRequested = false;

        VulkanConfig     vulkanConfig;
        RendererInitInfo rendererConfig;

        API                   mApi         = API::DEFAULT;
        bool                  providerOnly = false;
        bool                  ownsLocalShaderCache = false;
        std::string           shaderUsagePath;
        ShaderCacheHostConfig shaderCacheConfig;

        std::unique_ptr<IRendererProvider> provider;
    };

} // namespace sky::aurora
