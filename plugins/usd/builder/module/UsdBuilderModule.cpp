#include <framework/asset/AssetBuilderManager.h>
#include <framework/interface/IModule.h>
#include <usd/UsdComponentAdapter.h>
#include <usd/UsdSceneBuilder.h>
#include <usd/UsdTypes.h>

namespace sky::usd {

    class UsdBuilderModule final : public IModule {
    public:
        bool Init(const StartArguments &) override
        {
            if (!CheckSdkReady())
                return false;
            UsdComponentAdapterRegistry::Get()->EnsureBuiltinAdapters();
            // AssetBuilderManager owns registered builders via unique_ptr; UnRegisterBuilder destroys it.
            builder = new UsdSceneBuilder();
            AssetBuilderManager::Get()->RegisterBuilder(builder);
            return true;
        }

        void Shutdown() override
        {
            if (builder) {
                AssetBuilderManager::Get()->UnRegisterBuilder(builder);
                builder = nullptr;
            }
        }

    private:
        UsdSceneBuilder *builder = nullptr;
    };

} // namespace sky::usd

REGISTER_MODULE(sky::usd::UsdBuilderModule)
