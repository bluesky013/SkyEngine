//
// Aurora editor extension module implementation (registration-only).
//

#include <aurora/editor/AuroraEditorModule.h>

#include <aurora/editor/AuroraAssetViews.h>
#include <aurora/editor/AuroraEditorExtension.h>
#include <aurora/editor/MeshGeneratorDocument.h>
#include <core/logger/Logger.h>
#include <editor/core/extension/EditorExtensionRegistry.h>
#include <framework/serialization/SerializationContext.h>
#ifdef SKY_AURORA_EDITOR_HAS_MCP
#include <aurora/editor/AuroraMcpProvider.h>
#include <mcp/McpRegistry.h>
#endif

#include <memory>

namespace sky::aurora::editor {

    struct AuroraEditorModule::Impl {
#ifdef SKY_AURORA_EDITOR_HAS_MCP
        std::unique_ptr<AuroraMcpProvider> mcpProvider;
#endif
    };

    AuroraEditorModule::AuroraEditorModule() : impl(std::make_unique<Impl>())
    {
    }

    AuroraEditorModule::~AuroraEditorModule() = default;

    void AuroraEditorModule::RegisterMeta()
    {
        ReflectAuroraAssetViews(SerializationContext::Get());
        ReflectMeshCreationSettings(SerializationContext::Get());
        ReflectMeshGeneratorDocument(SerializationContext::Get());
    }

    bool AuroraEditorModule::Init(const StartArguments &args)
    {
        (void)args;

        // Stage the aurora editor extension; the editor host drains it (SandboxModule::BuildEditor)
        // and calls Register() for the per-asset views + GetIconDirectories() for the icon root.
        stagedExtension = sky::editor::EditorExtensionRegistry::Get()->Add(std::make_unique<AuroraEditorExtension>());
#ifdef SKY_AURORA_EDITOR_HAS_MCP
        if (auto *mcpReg = sky::mcp::McpRegistry::Get(); mcpReg != nullptr && impl != nullptr) {
            impl->mcpProvider = std::make_unique<AuroraMcpProvider>();
            if (!impl->mcpProvider->Register(*mcpReg)) {
                LOG_W("AuroraEditorModule", "AuroraMcpProvider failed to register one or more MCP tools");
            }
        }
#endif
        return true;
    }

    void AuroraEditorModule::Shutdown()
    {
#ifdef SKY_AURORA_EDITOR_HAS_MCP
        if (impl != nullptr && impl->mcpProvider != nullptr) {
            if (auto *mcpReg = sky::mcp::McpRegistry::Get(); mcpReg != nullptr) {
                impl->mcpProvider->Unregister(*mcpReg);
            }
            impl->mcpProvider.reset();
        }
#endif
        stagedExtension.Reset();
        UnregisterAuroraAssetViews();
    }

} // namespace sky::aurora::editor
