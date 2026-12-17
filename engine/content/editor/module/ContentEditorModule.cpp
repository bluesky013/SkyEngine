#include <content/editor/CurveEditor.h>
#include <content/editor/LayeredSceneDocument.h>
#include <content/editor/WorldEditorUi.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <editor/ui/AssetViewProvider.h>
#include <editor/widgets/IWorldEditorUi.h>
#include <framework/interface/IModule.h>
#include <framework/interface/Interface.h>

namespace sky::content::editor {
    class ContentEditorModule final : public IModule {
    public:
        bool Init(const StartArguments &) override
        {
            if (provider || worldUi || sky::editor::AssetViewProviderRegistry::Get()->Find("Curve") ||
                Interface<sky::editor::IWorldEditorUi>::Get()->GetApi()) {
                return false;
            }
            auto nextProvider = sky::curve::editor::CreateCurveViewProvider();
            auto nextWorldUi  = sky::editor::CreateWorldEditorUi();
            if (!nextProvider || !nextWorldUi) {
                return false;
            }
            auto      *sceneRegistry = sky::editor::SceneDocumentBackendRegistry::Get();
            const auto factory       = [](const auto &context) { return std::make_shared<sky::editor::LayeredSceneDocument>(context); };
            registeredWorld          = sceneRegistry->Register(".world", "Content.Editor", factory, sky::editor::LayeredSceneDocument::Prepare);
            if (!registeredWorld) {
                return false;
            }
            provider = std::move(nextProvider);
            worldUi  = std::move(nextWorldUi);
            sky::editor::AssetViewProviderRegistry::Get()->Register("Curve", provider.get());
            Interface<sky::editor::IWorldEditorUi>::Get()->Register(*worldUi);
            return true;
        }
        void Shutdown() override
        {
            if (registeredWorld) {
                sky::editor::SceneDocumentBackendRegistry::Get()->Unregister(".world", "Content.Editor");
                registeredWorld = false;
            }
            if (!provider) {
                return;
            }
            sky::editor::AssetViewProviderRegistry::Get()->Unregister("Curve", provider.get());
            if (Interface<sky::editor::IWorldEditorUi>::Get()->GetApi() == worldUi.get()) {
                Interface<sky::editor::IWorldEditorUi>::Get()->UnRegister();
            }
            worldUi.reset();
            provider.reset();
        }

    private:
        bool                                             registeredWorld = false;
        std::unique_ptr<sky::editor::IAssetViewProvider> provider;
        std::unique_ptr<sky::editor::IWorldEditorUi>     worldUi;
    };
} // namespace sky::content::editor
REGISTER_MODULE_TAGGED(sky::content::editor::ContentEditorModule)
