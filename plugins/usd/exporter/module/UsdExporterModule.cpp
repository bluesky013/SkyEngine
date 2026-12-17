#include <content/scene/SceneInterchange.h>
#include <framework/interface/IModule.h>
#include <usd/UsdSceneExporter.h>
#include <usd/UsdSchemaExporter.h>
#include <usd/UsdTypes.h>

namespace sky::usd {

    class UsdExporterModule final : public IModule {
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
            registeredExporter = scene::SceneInterchangeRegistry::Get()->RegisterExporter(std::make_shared<UsdSceneExporter>());
            return registeredExporter;
        }

        void Shutdown() override
        {
            if (registeredExporter) {
                scene::SceneInterchangeRegistry::Get()->UnregisterExporter("usd");
                registeredExporter = false;
            }
        }

    private:
        bool registeredExporter = false;
    };

} // namespace sky::usd

REGISTER_MODULE(sky::usd::UsdExporterModule)
