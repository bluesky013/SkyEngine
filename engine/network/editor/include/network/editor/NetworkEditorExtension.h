//
// Created on 2026/12/13.
//

#pragma once

#include <network/editor/NetworkDiagnosticsModel.h>

#include <editor/core/extension/EditorExtension.h>

#include <functional>
#include <memory>
#include <string>

namespace sky::net::editor {

    inline constexpr const char *ACTION_TOGGLE_DIAGNOSTICS = "network.diagnostics.toggle";
    inline constexpr const char *ACTION_RESET_DIAGNOSTICS  = "network.diagnostics.reset";
    inline constexpr const char *ACTION_DRAIN_SERVER       = "network.diagnostics.drain";
    inline constexpr const char *ACTION_EXPORT_DIAGNOSTICS = "network.diagnostics.export";

    // Registers network diagnostics chrome actions through EditorActionRegistry without toolkit dependencies.
    class NetworkEditorExtension final : public sky::editor::EditorExtension {
    public:
        using ExportHandler = std::function<void(const std::string &)>;

        explicit NetworkEditorExtension(NetworkDiagnosticsModel *model = nullptr);
        explicit NetworkEditorExtension(std::shared_ptr<NetworkDiagnosticsModel> model);
        ~NetworkEditorExtension() override;

        const char *GetName() const override { return "NetworkEditor"; }
        void        Register() override;
        void        Unregister() override;

        void BindModel(NetworkDiagnosticsModel *model);
        void BindModel(std::shared_ptr<NetworkDiagnosticsModel> model);
        void BindHost(NetworkHost *host) { attachedHost = host; }
        void SetExportHandler(ExportHandler handler) { exportHandler = std::move(handler); }

    private:
        std::shared_ptr<NetworkDiagnosticsModel> ownedModel;
        NetworkDiagnosticsModel                 *diagnosticsModel = nullptr;
        NetworkHost                             *attachedHost     = nullptr;
        ExportHandler                            exportHandler;
        bool                                     registered       = false;
    };

} // namespace sky::net::editor
