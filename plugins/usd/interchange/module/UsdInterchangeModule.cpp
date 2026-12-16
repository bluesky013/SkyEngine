#include <content/scene/SceneInterchange.h>
#include <framework/interface/IModule.h>
#include <usd/UsdSceneExporter.h>
#include <usd/UsdSceneImporter.h>
#include <usd/UsdSchemaExporter.h>
#include <usd/UsdTypes.h>

namespace sky::usd {

    class UsdInterchangeModule final : public IModule {
    public:
        void RegisterMeta() override
        {
        }

        bool Init(const StartArguments &) override
        {
            if (!CheckSdkReady()) {
                return false;
            }
            UsdSchemaExporterRegistry::Get()->EnsureBuiltinExporters();
            auto *registry = scene::SceneInterchangeRegistry::Get();
            registeredExporter = registry->RegisterExporter(std::make_shared<UsdSceneExporter>());
            registeredImporter = registeredExporter && registry->RegisterImporter(std::make_shared<UsdSceneImporter>());
            if (!registeredImporter && registeredExporter) {
                registry->UnregisterExporter("usd");
                registeredExporter = false;
            }
            return registeredExporter && registeredImporter;
        }

        void Shutdown() override
        {
            auto *registry = scene::SceneInterchangeRegistry::Get();
            if (registeredImporter) {
                registry->UnregisterImporter("usd");
                registeredImporter = false;
            }
            if (registeredExporter) {
                registry->UnregisterExporter("usd");
                registeredExporter = false;
            }
        }

    private:
        bool registeredExporter = false;
        bool registeredImporter = false;
    };

} // namespace sky::usd

REGISTER_MODULE(sky::usd::UsdInterchangeModule)
