#include <content/editor/CurveEditor.h>
#include <content/editor/WorldEditorUi.h>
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
                Interface<sky::editor::IWorldEditorUi>::Get()->GetApi())
                return false;
            auto nextProvider = sky::curve::editor::CreateCurveViewProvider();
            auto nextWorldUi  = sky::editor::CreateWorldEditorUi();
            if (!nextProvider || !nextWorldUi)
                return false;
            provider = std::move(nextProvider);
            worldUi  = std::move(nextWorldUi);
            sky::editor::AssetViewProviderRegistry::Get()->Register("Curve", provider.get());
            Interface<sky::editor::IWorldEditorUi>::Get()->Register(*worldUi);
            return true;
        }
        void Shutdown() override
        {
            if (!provider)
                return;
            sky::editor::AssetViewProviderRegistry::Get()->Unregister("Curve", provider.get());
            if (Interface<sky::editor::IWorldEditorUi>::Get()->GetApi() == worldUi.get())
                Interface<sky::editor::IWorldEditorUi>::Get()->UnRegister();
            worldUi.reset();
            provider.reset();
        }

    private:
        std::unique_ptr<sky::editor::IAssetViewProvider> provider;
        std::unique_ptr<sky::editor::IWorldEditorUi>     worldUi;
    };
} // namespace sky::content::editor
REGISTER_MODULE_TAGGED(sky::content::editor::ContentEditorModule)
