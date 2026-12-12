#include <usd/editor/UsdSceneDocument.h>

#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <framework/interface/IModule.h>

namespace sky::usd {

    class UsdEditorModule final : public IModule {
    public:
        void RegisterMeta() override
        {
        }

        bool Init(const StartArguments &) override
        {
            if (!UsdSceneDocument::IsSdkReady())
                return false;
            auto      *registry = editor::SceneDocumentBackendRegistry::Get();
            const auto factory  = [](const auto &context) { return std::make_shared<UsdSceneDocument>(context); };
            registeredUsda      = registry->Register(".usda", "SkyUsd.Editor", factory, UsdSceneDocument::Prepare);
            registeredUsd       = registeredUsda && registry->Register(".usd", "SkyUsd.Editor", factory, UsdSceneDocument::Prepare);
            if (!registeredUsd && registeredUsda) {
                registry->Unregister(".usda", "SkyUsd.Editor");
                registeredUsda = false;
            }
            return registeredUsda && registeredUsd;
        }

        void Shutdown() override
        {
            auto *registry = editor::SceneDocumentBackendRegistry::Get();
            if (registeredUsd)
                registry->Unregister(".usd", "SkyUsd.Editor");
            if (registeredUsda)
                registry->Unregister(".usda", "SkyUsd.Editor");
            registeredUsda = false;
            registeredUsd  = false;
        }

    private:
        bool registeredUsda = false;
        bool registeredUsd  = false;
    };

} // namespace sky::usd

REGISTER_MODULE(sky::usd::UsdEditorModule)
