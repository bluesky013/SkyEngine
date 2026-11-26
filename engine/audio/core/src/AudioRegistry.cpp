//
// Created on 2026/09/21.
//

#include <audio/AudioRegistry.h>

#include <audio/AudioClip.h>
#include <audio/AudioEngine.h>
#include <audio/AudioSource.h>

namespace sky {

    AudioRegistry::AudioRegistry() = default;

    AudioRegistry::~AudioRegistry() = default;

    bool AudioRegistry::CreateEngine()
    {
        if (factory == nullptr) {
            return false;
        }

        if (engine != nullptr) {
            return true;
        }

        engine.reset(factory->CreateAudioEngine());
        if (engine == nullptr) {
            return false;
        }

        if (!engine->Init()) {
            engine.reset();
            return false;
        }

        return true;
    }

    void AudioRegistry::DestroyEngine()
    {
        if (engine != nullptr) {
            engine->Shutdown();
            engine.reset();
        }
    }

    AudioSource *AudioRegistry::CreateSource()
    {
        return engine != nullptr ? engine->CreateSource() : nullptr;
    }

    AudioClip *AudioRegistry::CreateClip(const AudioClipDesc &desc)
    {
        return engine != nullptr ? engine->CreateClip(desc) : nullptr;
    }

    void AudioRegistry::Register(Impl *impl)
    {
        factory.reset(impl);
    }

    void AudioRegistry::UnRegister()
    {
        DestroyEngine();
        factory.reset();
    }

} // namespace sky
