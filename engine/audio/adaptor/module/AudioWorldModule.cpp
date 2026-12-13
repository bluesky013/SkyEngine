//
// Created on 2026/11/26.
//

#include <audio/AudioSystem.h>
#include <audio/AudioWorldHost.h>
#include <audio/components/AudioListenerComponent.h>
#include <audio/components/AudioSourceComponent.h>
#include <framework/application/ModuleManager.h>
#include <framework/interface/IModule.h>
#include <framework/interface/ISystem.h>
#include <framework/interface/Interface.h>
#include <framework/world/WorldSubSystemRegistry.h>

namespace sky {
    class AudioWorldModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            auto *context = SerializationContext::Get();
            AudioSourceComponent::Reflect(context);
            AudioListenerComponent::Reflect(context);
        }

        bool Init(const StartArguments &) override
        {
            if (host) {
                return true;
            }
            const auto *system  = Interface<ISystemNotify>::Get()->GetApi();
            const auto *manager = system != nullptr ? system->GetModuleManager() : nullptr;
            if (manager == nullptr || !manager->IsModuleInitialized("Audio.Metadata")) {
                return false;
            }
            auto                       nextHost = std::make_unique<AudioWorldHost>();
            WorldSubSystemRegistration registration;
            registration.factory = [this](World &, const Any &) { return host->CreateSystem(); };
            if (!WorldSubSystemRegistry::Get().Register(Name(AudioSystem::NAME.data()), std::move(registration))) {
                return false;
            }
            host = std::move(nextHost);
            return true;
        }

        void Shutdown() override
        {
            if (!host) {
                return;
            }
            WorldSubSystemRegistry::Get().Unregister(Name(AudioSystem::NAME.data()));
            host->Drain();
            host.reset();
        }

    private:
        std::unique_ptr<AudioWorldHost> host;
    };
} // namespace sky

REGISTER_MODULE_TAGGED(sky::AudioWorldModule)
