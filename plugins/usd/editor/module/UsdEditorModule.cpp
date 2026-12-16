#include <usd/editor/UsdEditorActions.h>

#include <editor/core/extension/EditorExtensionRegistry.h>
#include <framework/interface/IModule.h>

namespace sky::usd {

    class UsdEditorModule final : public IModule {
    public:
        void RegisterMeta() override
        {
        }

        bool Init(const StartArguments &) override
        {
            if (!editor_ext::IsUsdExportReady()) {
                return false;
            }
            editor::EditorExtensionRegistry::Get()->Add(editor_ext::CreateUsdEditorExtension());
            return true;
        }

        void Shutdown() override
        {
            editor_ext::UnregisterUsdEditorActions();
        }
    };

} // namespace sky::usd

REGISTER_MODULE(sky::usd::UsdEditorModule)
