//
// Created on 2026/12/15.
//

#pragma once

#include <core/environment/Singleton.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace sky::editor {

    struct EditorCamera;
    class FrameProfilerModel;
    class LogService;
    class PlaySession;
    class SceneDocument;
    class ViewportManager;

    using EditorViewportCaptureDone =
        std::function<void(bool ok, std::string pngBase64OrError, uint32_t width, uint32_t height)>;
    using EditorViewportCaptureFn =
        std::function<bool(std::string_view viewportId, uint32_t maxWidth, EditorViewportCaptureDone done)>;
    using EditorPlayStepDone      = std::function<void(bool ok, std::string error)>;
    using EditorPlayStepFn        = std::function<bool(float seconds, float fixedDt, EditorPlayStepDone done)>;
    using EditorCameraResolverFn  = std::function<EditorCamera *(std::string_view viewportId)>;
    using EditorWorldSaveFn       = std::function<bool(std::string &outError)>;
    using EditorWorldOpenFn       = std::function<bool(std::string_view path, std::string &outError)>;
    using EditorWorldCreateFn     = std::function<bool(std::string_view path, std::string &outError)>;
    using EditorSceneDocumentFn   = std::function<SceneDocument *()>;
    using EditorBeforeSceneEditFn = std::function<void()>;
    using EditorAfterSceneEditFn  = std::function<void(bool rebuildBindings)>;

    // Non-singleton editor host services bound by SandboxModule (or test harnesses) on the main thread.
    struct EditorHostServices {
        PlaySession            *playSession     = nullptr;
        LogService             *logService      = nullptr;
        FrameProfilerModel     *profilerModel   = nullptr;
        ViewportManager        *viewportManager = nullptr;
        EditorCameraResolverFn  cameraResolver;
        EditorWorldSaveFn       saveWorld;
        EditorWorldOpenFn       openWorld;
        EditorWorldCreateFn     createWorld;
        EditorViewportCaptureFn captureViewport;
        EditorPlayStepFn        stepPlaySession;
        EditorSceneDocumentFn   getSceneDocument;
        EditorBeforeSceneEditFn beforeSceneEdit;
        EditorAfterSceneEditFn  afterSceneEdit;
    };

    // Process-wide cross-DLL registry inside EditorCore so plugins (e.g. McpEditorModule) consume host services
    // without SandboxModule ever depending on plugins.
    class EditorHostServiceRegistry : public Singleton<EditorHostServiceRegistry> {
        friend class Singleton<EditorHostServiceRegistry>;

    public:
        using ProjectRootListener = std::function<void(std::string_view projectRoot)>;

        void               BindServices(EditorHostServices services);
        void               ClearServices();
        EditorHostServices GetServices() const;

        void        SetProjectRoot(std::string root);
        std::string GetProjectRoot() const;

        uint64_t AddProjectRootListener(ProjectRootListener listener);
        void     RemoveProjectRootListener(uint64_t listenerId);

    private:
        EditorHostServiceRegistry()           = default;
        ~EditorHostServiceRegistry() override = default;

        mutable std::mutex                             mutex;
        EditorHostServices                             bound;
        std::string                                    projectRoot;
        uint64_t                                       nextListenerId = 1;
        std::unordered_map<uint64_t, ProjectRootListener> listeners;
    };

} // namespace sky::editor
