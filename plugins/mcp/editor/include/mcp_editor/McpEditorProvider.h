//
// Created on 2026/12/15.
//

#pragma once

#include <core/environment/Singleton.h>
#include <mcp/IMcpProvider.h>
#include <mcp/McpTypes.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace sky::editor {
    struct EditorCamera;
    class FrameProfilerModel;
    class LogService;
    class PlaySession;
    class ViewportManager;
} // namespace sky::editor

namespace sky::mcp {

    using McpViewportCaptureDone =
        std::function<void(bool ok, std::string pngBase64OrError, uint32_t width, uint32_t height)>;
    using McpViewportCaptureFn =
        std::function<bool(std::string_view viewportId, uint32_t maxWidth, McpViewportCaptureDone done)>;
    using McpCameraResolverFn  = std::function<editor::EditorCamera *(std::string_view viewportId)>;
    using McpWorldSaveFn       = std::function<bool(std::string &outError)>;
    using McpResourceChangedFn = std::function<void(std::string_view uri)>;

    // Non-singleton host services bound by SandboxModule (or test harnesses) on the main thread.
    struct McpEditorHostServices {
        editor::PlaySession        *playSession      = nullptr;
        editor::LogService         *logService       = nullptr;
        editor::FrameProfilerModel *profilerModel    = nullptr;
        editor::ViewportManager    *viewportManager  = nullptr;
        McpCameraResolverFn         cameraResolver;
        McpWorldSaveFn              saveWorld;
        McpViewportCaptureFn        captureViewport;
        McpResourceChangedFn        notifyResourceUpdated;
    };

    // Process-wide cross-DLL bridge between Sandbox editor host and McpEditorProvider.
    class McpEditorHostBridge : public Singleton<McpEditorHostBridge> {
        friend class Singleton<McpEditorHostBridge>;

    public:
        void                  BindServices(McpEditorHostServices services);
        void                  ClearServices();
        McpEditorHostServices GetServices() const;

    private:
        McpEditorHostBridge()           = default;
        ~McpEditorHostBridge() override = default;

        mutable std::mutex    servicesMutex;
        McpEditorHostServices bound;
    };

    // Registers editor-tier MCP resources and tools (World, Actor, Property/Undo, Asset, Log, Profiler, PIE, Viewport).
    class McpEditorProvider final : public IMcpProvider {
    public:
        McpEditorProvider();
        ~McpEditorProvider() override;

        std::string_view GetProviderId() const override;
        bool             Register(McpRegistry &reg) override;
        void             Unregister(McpRegistry &reg) override;

        // Cancels all in-flight async viewport capture requests with McpErrorCode::CANCELLED.
        void CancelPendingCaptures();

    private:
        struct PendingCapture {
            uint64_t          token = 0;
            std::atomic<bool> completed{false};
            McpContinuation   done;
        };

        struct CaptureRegistry {
            std::atomic<uint64_t>                                         nextToken{1};
            std::mutex                                                    mutex;
            std::unordered_map<uint64_t, std::shared_ptr<PendingCapture>> pending;
        };

        std::shared_ptr<CaptureRegistry> captureState;
    };

} // namespace sky::mcp
