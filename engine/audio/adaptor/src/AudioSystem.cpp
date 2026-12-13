//
// Created on 2026/09/21.
//

#include <audio/AudioSystem.h>

#include <audio/AudioEngine.h>
#include <audio/AudioListener.h>
#include <audio/AudioRegistry.h>
#include <audio/AudioSource.h>
#include <audio/AudioWorldHost.h>
#include <audio/components/AudioListenerComponent.h>
#include <audio/components/AudioSourceComponent.h>
#include <core/environment/Singleton.h>
#include <core/logger/Logger.h>
#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>

#include <algorithm>
#include <unordered_map>

namespace sky {

    class AudioWorldBindings : public Singleton<AudioWorldBindings> {
    public:
        std::unordered_map<World *, AudioSystem *> systems;
    };

    AudioSystem *AudioSystem::Find(World &world)
    {
        const auto &bindings = AudioWorldBindings::Get()->systems;
        const auto  found    = bindings.find(&world);
        return found != bindings.end() && world.GetSubSystem(Name(NAME.data())) == found->second ? found->second : nullptr;
    }

    struct AudioWorldState {
        std::vector<AudioSystem *> systems;
        bool                       stopped = false;
    };

    AudioWorldHost::AudioWorldHost() : state(std::make_shared<AudioWorldState>())
    {
    }

    AudioWorldHost::~AudioWorldHost()
    {
        Drain();
    }

    std::unique_ptr<AudioSystem> AudioWorldHost::CreateSystem()
    {
        return state->stopped ? nullptr : std::unique_ptr<AudioSystem>(new AudioSystem(state));
    }

    void AudioWorldHost::Drain()
    {
        state->stopped = true;
        for (auto *system : state->systems) {
            system->Stop();
        }
    }

    AudioSystem::AudioSystem() = default;

    AudioSystem::AudioSystem(std::shared_ptr<AudioWorldState> inState) : state(std::move(inState))
    {
        state->systems.push_back(this);
    }

    AudioSystem::~AudioSystem()
    {
        if (world != nullptr) {
            OnDetachFromWorld(*world);
        } else {
            Stop();
        }
        if (state) {
            std::erase(state->systems, this);
        }
    }

    AudioSource *AudioSystem::Play(AudioClip *clip, const AudioPlaybackDesc &desc)
    {
        if (engine == nullptr) {
            return nullptr;
        }

        auto *source = engine->CreateSource();
        if (source == nullptr) {
            return nullptr;
        }

        source->SetClip(clip);
        source->SetVolume(desc.volume);
        source->SetPitch(desc.pitch);
        source->SetLoop(desc.loop);
        source->SetSpatialBlend(desc.spatialBlend);
        source->SetAttenuation(desc.attenuation, desc.minDistance, desc.maxDistance);
        source->SetDopplerFactor(desc.dopplerFactor);

        sources.push_back({CounterPtr<AudioClip>(clip), std::unique_ptr<AudioSource>(source)});
        source->Play();
        return source;
    }

    void AudioSystem::OnAttachToWorld(World &inWorld)
    {
        if (inWorld.GetSubSystem(Name(NAME.data())) != this || !AudioWorldBindings::Get()->systems.emplace(&inWorld, this).second) {
            LOG_E("AudioSystem", "AudioSystem must own the world's Audio subsystem slot.");
            stopped = true;
            return;
        }
        world  = &inWorld;
        engine = !stopped && (!state || !state->stopped) ? AudioRegistry::Get()->GetEngine() : nullptr;
    }

    void AudioSystem::OnDetachFromWorld(World &inWorld)
    {
        Stop();
        auto      &bindings = AudioWorldBindings::Get()->systems;
        const auto found    = bindings.find(&inWorld);
        if (found != bindings.end() && found->second == this) {
            bindings.erase(found);
        }
        world = nullptr;
    }

    void AudioSystem::Stop()
    {
        if (world != nullptr) {
            for (const auto &actor : world->GetActors()) {
                if (auto *component = actor->GetComponent<AudioSourceComponent>(); component != nullptr) {
                    component->ReleasePlayback();
                }
            }
        }
        sources.clear();
        engine  = nullptr;
        stopped = true;
    }

    void AudioSystem::StartSimulation()
    {
        if (world == nullptr || stopped) {
            return;
        }
        for (const auto &actor : world->GetActors()) {
            if (auto *component = actor->GetComponent<AudioSourceComponent>(); component != nullptr) {
                component->OnSimulationStart();
            }
        }
    }

    void AudioSystem::StopSimulation()
    {
        if (world != nullptr) {
            for (const auto &actor : world->GetActors()) {
                if (auto *component = actor->GetComponent<AudioSourceComponent>(); component != nullptr) {
                    component->OnSimulationStop();
                }
            }
        }
        sources.clear();
    }

    void AudioSystem::Tick(float time)
    {
        if (world == nullptr) {
            return;
        }

        UpdateListener(*world);

        for (const auto &actor : world->GetActors()) {
            if (auto *component = actor->GetComponent<AudioSourceComponent>(); component != nullptr) {
                component->PollClipAsset();
                component->SyncTransform();
            }
        }
    }

    void AudioSystem::UpdateListener(World &inWorld)
    {
        if (engine == nullptr) {
            return;
        }

        auto *listener = engine->GetListener();
        if (listener == nullptr) {
            return;
        }

        for (const auto &actor : inWorld.GetActors()) {
            auto *component = actor->GetComponent<AudioListenerComponent>();
            if (component == nullptr || !component->IsActive()) {
                continue;
            }

            auto *transform = actor->GetComponent<TransformComponent>();
            if (transform == nullptr) {
                continue;
            }

            const auto &worldTrans = transform->GetWorldTransform();
            listener->SetPosition(worldTrans.translation);
            listener->SetOrientation(worldTrans.rotation * Vector3(0.f, 0.f, 1.f), worldTrans.rotation * Vector3(0.f, 1.f, 0.f));
            return;
        }
    }

} // namespace sky
