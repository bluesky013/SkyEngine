#include <content/world/WorldAssetLoader.h>

#include <framework/interface/IModule.h>
#include <framework/interface/Interface.h>

namespace sky::content {
    class ContentWorldModule final : public IModule {
    public:
        bool Init(const StartArguments &) override
        {
            if (loader)
                return true;
            auto *service = Interface<IWorldAssetLoader>::Get();
            if (service->GetApi())
                return false;
            loader = CreateWorldAssetLoader();
            if (!loader)
                return false;
            service->Register(*loader);
            return true;
        }
        void Shutdown() override
        {
            if (!loader)
                return;
            auto *service = Interface<IWorldAssetLoader>::Get();
            if (service->GetApi() == loader.get())
                service->UnRegister();
            loader.reset();
        }

    private:
        std::unique_ptr<IWorldAssetLoader> loader;
    };
} // namespace sky::content

REGISTER_MODULE_TAGGED(sky::content::ContentWorldModule)
