//
// Created on 2026/12/15.
//

#pragma once

#include <core/util/Uuid.h>
#include <editor/core/extension/EditorHostServices.h>
#include <mcp/IMcpProvider.h>
#include <mcp/McpTypes.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace sky::mcp {

    // Registers editor-tier MCP resources and tools (SceneDocument / Multi-Layer, World, Actor,
    // Property/Undo, Asset, Log, Profiler, PIE, Viewport) backed by EditorCore's EditorHostServiceRegistry.
    class McpEditorProvider final : public IMcpProvider {
    public:
        McpEditorProvider();
        ~McpEditorProvider() override;

        std::string_view GetProviderId() const override;
        bool             Register(McpRegistry &reg) override;
        void             Unregister(McpRegistry &reg) override;

        // Cancels all in-flight async viewport capture requests with McpErrorCode::CANCELLED.
        void CancelPendingCaptures();

        // Cancels all in-flight async asset_cook(wait: true) requests with McpErrorCode::CANCELLED.
        void CancelPendingCooks();

        // Cancels all in-flight async pie_control(action: "step") requests with McpErrorCode::CANCELLED.
        void CancelPendingPlaySteps();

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

        struct PendingCook {
            uint64_t          token              = 0;
            uint32_t          observerId         = 0;
            uint64_t          startStateRevision = 0;
            Uuid              assetUuid;
            std::atomic<bool> completed{false};
            McpContinuation   done;
        };

        struct CookRegistry {
            std::atomic<uint64_t>                                      nextToken{1};
            std::mutex                                                 mutex;
            std::unordered_map<uint64_t, std::shared_ptr<PendingCook>> pending;
        };

        struct PendingPlayStep {
            uint64_t          token = 0;
            std::atomic<bool> completed{false};
            McpContinuation   done;
        };

        struct PlayStepRegistry {
            std::atomic<uint64_t>                                          nextToken{1};
            std::mutex                                                     mutex;
            std::unordered_map<uint64_t, std::shared_ptr<PendingPlayStep>> pending;
        };

        std::shared_ptr<CaptureRegistry>  captureState;
        std::shared_ptr<CookRegistry>     cookState;
        std::shared_ptr<PlayStepRegistry> playStepState;
    };

} // namespace sky::mcp
