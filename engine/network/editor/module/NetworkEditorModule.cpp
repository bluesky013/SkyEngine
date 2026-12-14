//
// Created on 2026/12/13.
//

#include <network/editor/NetworkDiagnosticsModel.h>
#include <network/editor/NetworkEditorExtension.h>

#include <editor/core/extension/EditorExtensionRegistry.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>

#include <memory>

namespace sky::net::editor {

    // Editor-side module registering reflected diagnostics config and staging NetworkEditorExtension.
    class NetworkEditorModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            RegisterNetworkEditorMeta(SerializationContext::Get());
        }

        bool Init(const StartArguments &) override
        {
            if (initialized) {
                return true;
            }
            if (!extensionStaged) {
                auto sharedModel = std::make_shared<NetworkDiagnosticsModel>();
                if (auto *registry = sky::editor::EditorExtensionRegistry::Get()) {
                    registry->Add(std::make_unique<NetworkEditorExtension>(std::move(sharedModel)));
                    extensionStaged = true;
                }
            }
            initialized = true;
            return true;
        }

        void Shutdown() override
        {
            initialized = false;
        }

    private:
        bool initialized     = false;
        bool extensionStaged = false;
    };

} // namespace sky::net::editor

REGISTER_MODULE_TAGGED(sky::net::editor::NetworkEditorModule)
