//
// Created on 2026/09/21.
//

#include <audio/components/AudioSourceComponent.h>

#include <audio/AudioClip.h>
#include <audio/AudioClipAsset.h>
#include <audio/AudioClipResource.h>
#include <audio/AudioEngine.h>
#include <audio/AudioSource.h>
#include <audio/AudioSystem.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>

namespace sky {

    AudioSourceComponent::AudioSourceComponent() = default;

    AudioSourceComponent::~AudioSourceComponent()
    {
        ReleasePlayback();
    }

    void AudioSourceComponent::Reflect(SerializationContext *context)
    {
        context->Register<AudioSourceComponent>(kAudioSourceComponentName);
        ComponentFactory::Get()->RegisterComponent<AudioSourceComponent>("Audio", {Name(AudioSystem::NAME.data())});
    }

    void AudioSourceComponent::OnDataChanged(std::string_view fieldName)
    {
        ApplySourceParams();
        if (fieldName.empty() || fieldName == "clip") {
            LoadClipResource();
        }
    }

    ComponentPreparation AudioSourceComponent::PrepareForWorld(World &, std::string &error)
    {
        return clipSlot.Prepare(data.clip, error);
    }

    ComponentPreparation AudioSourceComponent::PollWorldPreparation(std::string &error)
    {
        const auto result = clipSlot.Poll(data.clip, error);
        if (result == ComponentPreparation::Ready && source != nullptr && !clip) {
            PollClipAsset();
        }
        return result;
    }

    void AudioSourceComponent::CancelPreparation()
    {
        clipSlot.Reset();
        pendingPlayOnLoad = false;
    }

    void AudioSourceComponent::SetClip(const Uuid &id)
    {
        data.clip = id;
        LoadClipResource();
    }

    void AudioSourceComponent::SetVolume(float value)
    {
        data.volume = value;
        if (source != nullptr) {
            source->SetVolume(value);
        }
    }

    void AudioSourceComponent::SetPitch(float value)
    {
        data.pitch = value;
        if (source != nullptr) {
            source->SetPitch(value);
        }
    }

    void AudioSourceComponent::SetLoop(bool value)
    {
        data.loop = value;
        if (source != nullptr) {
            source->SetLoop(value);
        }
    }

    void AudioSourceComponent::SetPlayOnStart(bool value)
    {
        data.playOnStart = value;
    }

    void AudioSourceComponent::SetSpatialBlend(float value)
    {
        data.spatialBlend = value;
        if (source != nullptr) {
            source->SetSpatialBlend(value);
        }
    }

    void AudioSourceComponent::SetMinDistance(float value)
    {
        data.minDistance = value;
        if (source != nullptr) {
            source->SetAttenuation(AttenuationModel::Inverse, data.minDistance, data.maxDistance);
        }
    }

    void AudioSourceComponent::SetMaxDistance(float value)
    {
        data.maxDistance = value;
        if (source != nullptr) {
            source->SetAttenuation(AttenuationModel::Inverse, data.minDistance, data.maxDistance);
        }
    }

    void AudioSourceComponent::SetBus(const std::string &value)
    {
        data.bus = value;
        if (source == nullptr) {
            return;
        }

        auto *engine = system != nullptr ? system->GetEngine() : nullptr;
        source->SetBus(engine != nullptr ? engine->GetBus(value) : nullptr);
    }

    void AudioSourceComponent::ApplySourceParams()
    {
        auto *engine = system != nullptr ? system->GetEngine() : nullptr;
        if (source == nullptr || engine == nullptr) {
            return;
        }

        source->SetVolume(data.volume);
        source->SetPitch(data.pitch);
        source->SetLoop(data.loop);
        source->SetSpatialBlend(data.spatialBlend);
        source->SetAttenuation(AttenuationModel::Inverse, data.minDistance, data.maxDistance);
        source->SetBus(engine->GetBus(data.bus));
    }

    void AudioSourceComponent::LoadClipResource()
    {
        if (source != nullptr) {
            source->SetClip(nullptr);
        }
        clip              = nullptr;
        pendingPlayOnLoad = false;
        if (!data.clip) {
            clipSlot.Reset();
            return;
        }
        if (system == nullptr || system->GetEngine() == nullptr) {
            return;
        }
        clipSlot.Request(data.clip);
        clipSlot.InvalidateApplied();
        PollClipAsset();
    }

    void AudioSourceComponent::PollClipAsset()
    {
        if (clip || source == nullptr || system == nullptr || system->GetEngine() == nullptr) {
            return;
        }
        clipSlot.ConsumeIfReady([this](const AudioClipAssetPtr &loaded) {
            clip = CreateAudioClipFromAsset(loaded);
            if (clip) {
                source->SetClip(clip.Get());
                if (pendingPlayOnLoad && actor != nullptr && actor->GetWorld() != nullptr && actor->GetWorld()->IsSimulating()) {
                    source->Play();
                }
            }
            pendingPlayOnLoad = false;
        });
        if (!clipSlot.HasPending() && !clip) {
            pendingPlayOnLoad = false;
        }
    }

    void AudioSourceComponent::OnSimulationStart()
    {
        if (!data.playOnStart || source == nullptr) {
            return;
        }
        PollClipAsset();
        if (data.clip && !clip && clipSlot.HasPending()) {
            pendingPlayOnLoad = true;
            return;
        }
        if (!source->IsPlaying()) {
            source->Play();
        }
    }

    void AudioSourceComponent::OnSimulationStop()
    {
        pendingPlayOnLoad = false;
        if (source != nullptr) {
            source->Stop();
        }
    }

    void AudioSourceComponent::SyncTransform()
    {
        if (source == nullptr || actor == nullptr) {
            return;
        }

        auto *transform = actor->GetComponent<TransformComponent>();
        if (transform == nullptr) {
            return;
        }

        source->SetPosition(transform->GetWorldTransform().translation);
    }

    bool AudioSourceComponent::TryAttachToWorld(std::string &error)
    {
        if (actor == nullptr || actor->GetWorld() == nullptr || AudioSystem::Find(*actor->GetWorld()) == nullptr) {
            error = "AudioSourceComponent requires world subsystem Audio";
            return false;
        }
        OnAttachToWorld();
        return true;
    }

    void AudioSourceComponent::OnAttachToWorld()
    {
        system       = actor != nullptr && actor->GetWorld() != nullptr ? AudioSystem::Find(*actor->GetWorld()) : nullptr;
        auto *engine = system != nullptr ? system->GetEngine() : nullptr;
        if (engine == nullptr) {
            return;
        }

        source = engine->CreateSource();
        if (source == nullptr) {
            return;
        }

        ApplySourceParams();
        LoadClipResource();
        SyncTransform();

        if (actor != nullptr && actor->GetWorld() != nullptr && actor->GetWorld()->IsSimulating()) {
            OnSimulationStart();
        }
    }

    void AudioSourceComponent::OnDetachFromWorld()
    {
        ReleasePlayback();
        clipSlot.Reset();
        pendingPlayOnLoad = false;
        system            = nullptr;
    }

    void AudioSourceComponent::ReleasePlayback()
    {
        pendingPlayOnLoad = false;
        if (source != nullptr) {
            source->Stop();
            delete source;
            source = nullptr;
        }
        clip   = nullptr;
        system = nullptr;
    }

} // namespace sky
