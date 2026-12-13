//
// Created on 2026/09/21.
//

#include "MinAudioBackend.h"

#include <audio/AudioRegistry.h>
#include <framework/interface/IModule.h>

#include <core/logger/Logger.h>

static const char *TAG = "AudioModule";

namespace sky {

    class MinAudioFactory : public AudioRegistry::Impl {
    public:
        MinAudioFactory()           = default;
        ~MinAudioFactory() override = default;

        AudioEngine *CreateAudioEngine() override
        {
            return new MinAudioEngine();
        }
    };

    class AudioModule : public IModule {
    public:
        AudioModule()           = default;
        ~AudioModule() override = default;

        bool Init(const StartArguments &args) override
        {
            if (registered) {
                return true;
            }
            if (AudioRegistry::Get()->HasBackend()) {
                return false;
            }
            AudioRegistry::Get()->Register(new MinAudioFactory());
            registered = true;
            if (!AudioRegistry::Get()->CreateEngine()) {
                LOG_W(TAG, "Audio engine unavailable, audio runs in silent mode.");
            }
            return true;
        }

        void Shutdown() override
        {
            if (registered) {
                AudioRegistry::Get()->UnRegister();
                registered = false;
            }
        }

    private:
        bool registered = false;
    };

} // namespace sky
REGISTER_MODULE_TAGGED(sky::AudioModule)
