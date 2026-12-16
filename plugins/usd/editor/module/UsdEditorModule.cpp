#include <usd/editor/UsdEditorActions.h>

#include <framework/interface/IModule.h>

namespace sky::usd {

    class UsdEditorModule final : public IModule {
    public:
        void RegisterMeta() override
        {
        }

        bool Init(const StartArguments &) override
        {
            registered = editor_ext::RegisterUsdEditorActions();
            return registered;
        }

        void Shutdown() override
        {
            if (registered) {
                editor_ext::UnregisterUsdEditorActions();
                registered = false;
            }
        }

    private:
        bool registered = false;
    };

} // namespace sky::usd

REGISTER_MODULE(sky::usd::UsdEditorModule)
