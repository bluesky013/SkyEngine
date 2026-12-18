#include "animation/editor/CharacterPreviewView.h"
#include "animation/editor/GraphEditor.h"
#include "animation/editor/GraphProperties.h"

#include <animation/editor/AnimationAssetViews.h>
#include <animation/editor/AnimationEditorExtension.h>
#include <editor/core/extension/EditorExtensionRegistry.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>

#if defined(SKY_ANIMATION_EDITOR_HAS_MCP)
#include <animation/editor/AnimationMcpProvider.h>
#include <mcp/McpRegistry.h>
#endif

#include <memory>

namespace sky::animation::editor {

    class GraphViewProvider final : public sky::editor::IAssetViewProvider {
    public:
        bool UsesDocumentWindow() const override
        {
            return true;
        }
        sky::editor::AssetViewDocument OpenDocument(const Uuid &asset, const std::string &type) override
        {
            if (type != "AnimationGraph" && type != "AnimationClip" && type != "AuroraSkeleton") {
                return {};
            }
            auto preview = std::make_shared<CharacterPreview>(asset, type);
            if (type == "AnimationGraph") {
                auto document = std::make_unique<GraphDocument>(asset);
                document->Load();
                return sky::editor::AssetViewDocument{CreateGraphEditor(std::move(document), std::move(preview))};
            }
            return sky::editor::AssetViewDocument{CreateCharacterEditor(std::move(preview))};
        }
    };

    class AnimationEditorModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            RegisterGraphProperties();
            RegisterCharacterPreviewViewTypes();
            ReflectAnimationAssetViews(SerializationContext::Get());
        }

        bool Init(const StartArguments &) override
        {
            if (initialized) {
                return true;
            }
            auto *registry = sky::editor::AssetViewProviderRegistry::Get();
            for (const auto *type : {"AnimationGraph", "AnimationClip", "AuroraSkeleton"}) {
                if (registry->Find(type) != nullptr) {
                    return false;
                }
            }
            for (const auto *type : {"AnimationGraph", "AnimationClip", "AuroraSkeleton"}) {
                registry->Register(type, &provider);
            }
            stagedExtension = sky::editor::EditorExtensionRegistry::Get()->Add(std::make_unique<AnimationEditorExtension>());

#if defined(SKY_ANIMATION_EDITOR_HAS_MCP)
            if (auto *mcpReg = sky::mcp::McpRegistry::Get()) {
                mcpProvider = std::make_unique<AnimationMcpProvider>();
                if (!mcpProvider->Register(*mcpReg)) {
                    mcpProvider.reset();
                }
            }
#endif
            initialized = true;
            return true;
        }

        void Shutdown() override
        {
            if (!initialized) {
                return;
            }
            initialized = false;
            stagedExtension.Reset();

#if defined(SKY_ANIMATION_EDITOR_HAS_MCP)
            if (mcpProvider) {
                if (auto *mcpReg = sky::mcp::McpRegistry::Get()) {
                    mcpProvider->Unregister(*mcpReg);
                }
                mcpProvider.reset();
            }
#endif
            UnregisterAnimationAssetViews();
            auto *registry = sky::editor::AssetViewProviderRegistry::Get();
            for (const auto *type : {"AnimationGraph", "AnimationClip", "AuroraSkeleton"}) {
                if (registry->Find(type) == &provider) {
                    registry->Unregister(type);
                }
            }
        }

    private:
        GraphViewProvider                  provider;
        sky::editor::ScopedEditorExtension stagedExtension;
        bool                               initialized = false;
#if defined(SKY_ANIMATION_EDITOR_HAS_MCP)
        std::unique_ptr<AnimationMcpProvider> mcpProvider;
#endif
    };

} // namespace sky::animation::editor

REGISTER_MODULE_TAGGED(sky::animation::editor::AnimationEditorModule)
