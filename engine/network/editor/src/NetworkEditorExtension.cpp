//
// Created on 2026/12/13.
//

#include <network/editor/NetworkEditorExtension.h>

#include <network/NetworkHost.h>

#include <editor/core/extension/EditorActionRegistry.h>

namespace sky::net::editor {

    NetworkEditorExtension::NetworkEditorExtension(NetworkDiagnosticsModel *model) : diagnosticsModel(model) {}

    NetworkEditorExtension::NetworkEditorExtension(std::shared_ptr<NetworkDiagnosticsModel> model)
        : ownedModel(std::move(model)), diagnosticsModel(ownedModel.get())
    {
    }

    NetworkEditorExtension::~NetworkEditorExtension()
    {
        Unregister();
    }

    void NetworkEditorExtension::BindModel(NetworkDiagnosticsModel *model)
    {
        ownedModel.reset();
        diagnosticsModel = model;
    }

    void NetworkEditorExtension::BindModel(std::shared_ptr<NetworkDiagnosticsModel> model)
    {
        ownedModel       = std::move(model);
        diagnosticsModel = ownedModel.get();
    }

    void NetworkEditorExtension::Register()
    {
        if (registered) {
            return;
        }
        auto *registry = sky::editor::EditorActionRegistry::Get();
        if (registry == nullptr) {
            return;
        }

        sky::editor::EditorAction toggleAction;
        toggleAction.id        = ACTION_TOGGLE_DIAGNOSTICS;
        toggleAction.label     = "Auto-Sample Network Diagnostics";
        toggleAction.menu      = sky::editor::EditorMenu::View;
        toggleAction.submenu   = "Network";
        toggleAction.order     = 10;
        toggleAction.checkable = true;
        toggleAction.checked   = [this]() {
            return diagnosticsModel != nullptr && diagnosticsModel->Config().autoSampleEnabled;
        };
        toggleAction.enabled = [this]() { return diagnosticsModel != nullptr; };
        toggleAction.invoke  = [this]() {
            if (diagnosticsModel != nullptr) {
                auto &cfg = diagnosticsModel->MutableConfig();
                cfg.autoSampleEnabled = !cfg.autoSampleEnabled;
            }
        };
        registry->Add(std::move(toggleAction));

        sky::editor::EditorAction resetAction;
        resetAction.id      = ACTION_RESET_DIAGNOSTICS;
        resetAction.label   = "Reset Network Diagnostics";
        resetAction.menu    = sky::editor::EditorMenu::View;
        resetAction.submenu = "Network";
        resetAction.order   = 20;
        resetAction.enabled = [this]() { return diagnosticsModel != nullptr && diagnosticsModel->HasSamples(); };
        resetAction.invoke  = [this]() {
            if (diagnosticsModel != nullptr) {
                diagnosticsModel->Reset();
            }
        };
        registry->Add(std::move(resetAction));

        sky::editor::EditorAction drainAction;
        drainAction.id      = ACTION_DRAIN_SERVER;
        drainAction.label   = "Drain Attached Network Host";
        drainAction.menu    = sky::editor::EditorMenu::View;
        drainAction.submenu = "Network";
        drainAction.order   = 30;
        drainAction.enabled = [this]() {
            return attachedHost != nullptr && attachedHost->GetLifecycleState() == NetworkLifecycle::Accepting;
        };
        drainAction.invoke = [this]() {
            if (attachedHost != nullptr) {
                attachedHost->DrainToClosed();
            }
        };
        registry->Add(std::move(drainAction));

        sky::editor::EditorAction exportAction;
        exportAction.id      = ACTION_EXPORT_DIAGNOSTICS;
        exportAction.label   = "Export Network Diagnostics Summary";
        exportAction.menu    = sky::editor::EditorMenu::View;
        exportAction.submenu = "Network";
        exportAction.order   = 40;
        exportAction.enabled = [this]() { return diagnosticsModel != nullptr && exportHandler != nullptr; };
        exportAction.invoke  = [this]() {
            if (diagnosticsModel != nullptr && exportHandler) {
                exportHandler(diagnosticsModel->FormatSummaryText());
            }
        };
        registry->Add(std::move(exportAction));

        registered = true;
    }

    void NetworkEditorExtension::Unregister()
    {
        if (!registered) {
            return;
        }
        auto *registry = sky::editor::EditorActionRegistry::Get();
        if (registry != nullptr) {
            registry->Remove("", ACTION_TOGGLE_DIAGNOSTICS);
            registry->Remove("", ACTION_RESET_DIAGNOSTICS);
            registry->Remove("", ACTION_DRAIN_SERVER);
            registry->Remove("", ACTION_EXPORT_DIAGNOSTICS);
        }
        registered = false;
    }

} // namespace sky::net::editor
