//
// Created on 2026/09/21.
//

#include <builder/audio/AudioBuilder.h>
#include <framework/application/ModuleManager.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/interface/IModule.h>
#include <framework/interface/ISystem.h>
#include <framework/interface/Interface.h>

namespace sky::builder {

    class AudioBuilderModule : public IModule {
    public:
        AudioBuilderModule()           = default;
        ~AudioBuilderModule() override = default;

        void RegisterMeta() override
        {
            AssetBuilderManager::Get()->RegisterBuilder(new AudioBuilder());
        }

        bool Init(const StartArguments &) override
        {
            const auto *system  = Interface<ISystemNotify>::Get()->GetApi();
            const auto *manager = system ? system->GetModuleManager() : nullptr;
            return manager && manager->IsModuleInitialized("Audio.Metadata");
        }
    };

} // namespace sky::builder
REGISTER_MODULE_TAGGED(sky::builder::AudioBuilderModule)
