#include <content/builder/CurveBuilder.h>
#include <content/builder/WorldBuilder.h>

#include <framework/asset/AssetBuilderManager.h>
#include <framework/interface/IModule.h>

namespace sky::builder {

    class ContentBuilderModule : public IModule {
    public:
        ContentBuilderModule()           = default;
        ~ContentBuilderModule() override = default;

        void RegisterMeta() override
        {
            AssetBuilderManager::Get()->RegisterBuilder(new WorldBuilder());
            curve::RegisterCurveBuilder();
        }

        bool Init(const StartArguments &args) override
        {
            return true;
        }

        void Tick(float delta) override
        {
        }
    };

} // namespace sky::builder
REGISTER_MODULE_TAGGED(sky::builder::ContentBuilderModule)
