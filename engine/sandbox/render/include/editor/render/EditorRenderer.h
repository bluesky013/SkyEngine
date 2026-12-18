//
// Created on 2026/09/21.
//

#pragma once

#include <aurora/adaptor/ShaderCacheHost.h>
#include <aurora/adaptor/renderer/RenderSceneProxy.h>
#include <aurora/adaptor/renderer/RendererHost.h>
#include <aurora/renderer/RenderCommands.h>
#include <aurora/rhi/Core.h>
#include <aurora/rhi/VulkanConfig.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <core/file/FileSystem.h>
#include <editor/core/viewport/EditorCamera.h>
#include <editor/render/CpuViewportPicker.h>
#include <framework/window/IWindowEvent.h>
#include <optional>
#include <ui/UIPaintContext.h>
#include <ui/text/UIBuiltinFontProvider.h>
#include <ui/text/UITextSystem.h>
#if defined(SKY_BUILD_FREETYPE)
    #include <ui/freetype/FreeTypeUIFontProvider.h>
#endif
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace sky {
    class NativeWindow;
    class World;
} // namespace sky

namespace sky::aurora {
    class RenderSceneBridge;
    class ISceneResourceSource;
} // namespace sky::aurora

namespace sky::editor {
    class UiSnapshotProducer;

    class EditorFramePacer;
    class EditorViewportState;
    class EditorPreviewSessions;
    class EditorRenderer : public sky::IWindowEvent {
    public:
        // Paint executes on the host thread; surface zero is the main window.
        using GuiPaintFn = std::function<void(uint32_t surfaceId, sky::ui::UIPaintContext &, uint32_t width, uint32_t height)>;

        EditorRenderer();
        ~EditorRenderer();

        EditorRenderer(const EditorRenderer &)            = delete;
        EditorRenderer &operator=(const EditorRenderer &) = delete;

        // Configure before Init; sampling counts only completed GPU frames that render the bound World.
        bool ConfigureGpuProfiling(uint32_t warmupFrames, uint32_t sampleFrames, bool enableValidation = false);
        void ConfigureExecution(std::optional<uint32_t>                     prepareWorkers,
                                std::optional<uint32_t>                     encodeWorkers,
                                std::optional<aurora::TransientAliasingMode> aliasingMode)
        {
            prepareWorkersOverride = prepareWorkers;
            encodeWorkersOverride  = encodeWorkers;
            aliasingModeOverride   = aliasingMode;
        }
        void ConfigureDescriptorBudgets(std::optional<uint32_t> resourceDescriptors,
                                        std::optional<uint32_t> samplerDescriptors,
                                        std::optional<uint32_t> descriptorSets)
        {
            resourceDescriptorsOverride = resourceDescriptors;
            samplerDescriptorsOverride  = samplerDescriptors;
            descriptorSetsOverride      = descriptorSets;
        }
        bool SetGpuProfilingEnabled(bool enabled)
        {
            return host.Get() ? host.Get()->SetGpuProfilingEnabled(enabled) : false;
        }
        bool IsGpuProfilingEnabled() const
        {
            return host.Get() ? host.Get()->IsGpuProfilingEnabled() : false;
        }
        bool SetTransientAliasingMode(aurora::TransientAliasingMode mode)
        {
            return host.Get() ? host.Get()->SetTransientAliasingMode(mode) : false;
        }
        aurora::TransientAliasingMode GetTransientAliasingMode() const
        {
            return host.Get() ? host.Get()->GetTransientAliasingMode() : aurora::TransientAliasingMode::OBJECT;
        }
        void ConfigureShaderCache(aurora::ShaderCacheHostConfig config)
        {
            shaderCacheConfig = std::move(config);
        }
        bool IsGpuProfileComplete() const
        {
            return gpuProfile.complete;
        }
        bool IsGpuProfileFailed() const
        {
            return gpuProfile.failed;
        }

        bool Init(const std::string   &appName,
                  uint32_t             width,
                  uint32_t             height,
                  sky::aurora::API     api          = sky::aurora::API::DEFAULT,
                  bool                 withPreview  = true,
                  aurora::VulkanConfig vulkan       = {},
                  FileSystemPtr        shaderBundle = {});
        void Start();
        void Tick(float delta);
        void Shutdown();

        // Native windows stay alive until their renderer retirement acknowledgement.
        void OnWindowClose(const sky::NativeWindow *window) override;
        void OnWindowMove(const sky::WindowMoveEvent &event) override;
        void OnWindowResize(const sky::WindowResizeEvent &event) override;
        void OnFocusChanged(bool focus) override
        {
            if (!focus && inputLost)
                inputLost();
        }
        void SetInputLostCallback(std::function<void()> callback)
        {
            inputLost = std::move(callback);
        }
        void SetEditorCamera(std::optional<EditorCamera> camera)
        {
            editorCamera = std::move(camera);
        }
        // Used in PIE only when the scene contains no active CameraComponent.
        void SetFallbackCamera(std::optional<EditorCamera> camera)
        {
            fallbackCamera = std::move(camera);
        }
        // Returns the active viewport/PIE camera world position for spatial streaming queries.
        std::optional<Vector3> GetActiveCameraPosition() const;
        uint64_t               LastSceneBridgeEvaluatedActors() const;

        std::shared_ptr<IViewportPicker> GetViewportPicker() const
        {
            return viewportPicker;
        }
        // Observation runs on the host after its event consumers; observers must not reenter the renderer.
        void SetRendererEventObserver(std::function<void(const aurora::RendererEvent &)> observer)
        {
            rendererEventObserver = std::move(observer);
        }
        void SetPickContext(ViewportPickContext context)
        {
            pickContext = context;
        }
        void SetSelection(std::vector<Uuid> actors, ViewportSelectionStyle style)
        {
            selectedActors = std::move(actors);
            selectionStyle = style;
        }
        bool IsInitialized() const
        {
            return host.Get() != nullptr;
        }
        using SceneSource = std::function<void(aurora::FramePacket &, aurora::SceneId)>;
        // Configure the owned resource source before binding a World or starting frame production.
        bool SetSceneResources(std::shared_ptr<aurora::ISceneResourceSource> source);
        void SetWorld(World *world);
        // Reports bridge preparation only; an empty message does not certify GPU residency.
        std::string GetScenePreparationStatus() const;
        void        SetSceneExtent(aurora::Extent2D extent);
        void        SetSceneSource(SceneSource source)
        {
            sceneSource = std::move(source);
        }

        ui::UITextureId GetSceneTextureId() const
        {
            return 1;
        }

        // GUI content source (the editor shell). Set after Init, before Start.
        void SetGuiSource(GuiPaintFn fn)
        {
            guiSource = std::move(fn);
        }
        // Text system (available after Init) so the shell can build text views.
        sky::ui::UITextSystem *GetTextSystem() const
        {
            return textSystem.get();
        }

        uint32_t CreateSurface(const std::string &panelId, int x, int y, uint32_t w, uint32_t h);
        // Queues retirement; a frame already being recorded retains the surface
        // through submit/present. Explicit destruction does not re-dock a panel.
        void     DestroySurface(uint32_t id);
        uint32_t SurfaceIdForWindow(const sky::NativeWindow *window) const;
        // DPI scale of a floating window (captured at creation); 1.0 if unknown.
        float SurfaceDpiScale(uint32_t id) const;
        void  SetSurfaceClosedCallback(std::function<void(const std::string &panelId)> callback)
        {
            surfaceClosed = std::move(callback);
        }
        void SetSurfaceCloseGuard(std::function<bool(uint32_t)> guard)
        {
            surfaceCloseGuard = std::move(guard);
        }
        // Reports a floating window's live geometry so it can be persisted.
        void SetSurfaceGeometryCallback(std::function<void(const std::string &panelId, float x, float y, float w, float h)> callback)
        {
            surfaceGeometryChanged = std::move(callback);
        }
        // Readbacks are delivered by the editor's single event consumer; callers
        // must not poll the renderer host directly or frame pacing will starve.
        void SetReadbackCallback(std::function<void(const aurora::ViewportReadback &)> callback)
        {
            readback = std::move(callback);
        }
        // Dev/automation: captures the offscreen scene viewport on the next built frame.
        // The pixels arrive through SetReadbackCallback after GPU completion.
        void RequestSceneReadback()
        {
            sceneReadbackRequested = true;
        }

    private:
        struct GpuProfileFrame {
            uint64_t         sequence = 0;
            aurora::Extent2D extent;
        };
        struct GpuProfileState {
            uint32_t                              warmupFrames = 0, sampleFrames = 0, completedFrames = 0;
            bool                                  enableValidation = false, initAttempted = false, complete = false, failed = false;
            std::chrono::steady_clock::time_point lastProgress;
            std::optional<GpuProfileFrame>        pending;
            std::vector<GpuProfileFrame>          submitted;
        } gpuProfile;
        bool IsGpuProfileActive() const
        {
            return gpuProfile.sampleFrames && !gpuProfile.complete && !gpuProfile.failed;
        }
        void                                               ObserveGpuProfile(const aurora::RendererEvent &);
        void                                               FailGpuProfile(const std::string &);
        std::vector<Uuid>                                  selectedActors;
        ViewportSelectionStyle                             selectionStyle;
        std::optional<EditorCamera>                        editorCamera;
        std::optional<EditorCamera>                        fallbackCamera;
        std::shared_ptr<CpuViewportPicker>                 viewportPicker = std::make_shared<CpuViewportPicker>();
        ViewportPickContext                                pickContext;
        std::function<void(const aurora::RendererEvent &)> rendererEventObserver;
        std::function<void()>                              inputLost;
        std::function<bool(uint32_t)>                      surfaceCloseGuard;
        struct Surface {
            explicit Surface(uint32_t id);
            ~Surface();
            uint32_t                             id = 0;
            std::string                          panelId;
            std::unique_ptr<NativeWindow>        owned;
            NativeWindow                        *window = nullptr;
            aurora::Extent2D                     extent{}, submittedExtent{};
            uint64_t                             revision = 0;
            float                                dpiScale = 1;
            bool                                 closed = false, closeNotified = false;
            std::unique_ptr<EditorViewportState> output;
            ui::UIPaintContext                   paint;
        };
        void                                          Poll();
        void                                          Fail(const aurora::RendererError &);
        bool                                          Submit();
        aurora::RendererHost                          host;
        aurora::RenderSceneProxy                      scene;
        std::unique_ptr<aurora::FramePacket>          pending;
        std::unique_ptr<EditorFramePacer>             framePacer;
        std::unique_ptr<UiSnapshotProducer>           textures;
        std::unique_ptr<EditorPreviewSessions>        previewSessions;
        std::shared_ptr<aurora::IFrameGraphFeature>   feature;
        std::vector<std::unique_ptr<Surface>>         surfaces;
        uint64_t                                      sequence            = 0;
        double                                        elapsedSeconds      = 0.0;
        double                                        pendingDeltaSeconds = 0.0;
        uint32_t                                      nextSurfaceId  = 1;
        uint32_t                                      nextViewportId = 1024;
        bool                                          started = false, withPreview = false;
        bool                                          sceneReadbackRequested = false;
        GuiPaintFn                                    guiSource;
        bool                                          sceneWorldBound = false;
        SceneSource                                   sceneSource;
        std::unique_ptr<aurora::RenderSceneBridge>    sceneBridge;
        std::shared_ptr<aurora::ISceneResourceSource> sceneResources;
        aurora::ShaderResources                       shaderResources;
        aurora::ShaderCacheHostConfig                 shaderCacheConfig;
        bool                                          ownsLocalShaderCache = false;
        std::optional<uint32_t>                       prepareWorkersOverride;
        std::optional<uint32_t>                       encodeWorkersOverride;
        std::optional<aurora::TransientAliasingMode>  aliasingModeOverride;
        std::optional<uint32_t>                       resourceDescriptorsOverride;
        std::optional<uint32_t>                       samplerDescriptorsOverride;
        std::optional<uint32_t>                       descriptorSetsOverride;
        aurora::Extent2D                              sceneExtent{640, 360}, submittedSceneExtent{640, 360};
        uint64_t                                      sceneRevision = 0, viewRevision = 0;
        uint64_t                                      extensionEpoch = 1;
        std::string                                   sceneIssue;
        ui::UIBuiltinFontProvider                     builtinFont;
#if defined(SKY_BUILD_FREETYPE)
        ui::FreeTypeUIFontProvider freeTypeFont;
#endif
        std::unique_ptr<ui::UITextSystem>                                    textSystem;
        std::function<void(const std::string &)>                             surfaceClosed;
        std::function<void(const std::string &, float, float, float, float)> surfaceGeometryChanged;
        std::function<void(const aurora::ViewportReadback &)>                readback;
    };

} // namespace sky::editor
