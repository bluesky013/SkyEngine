//
// Created on 2026/09/21.
//

#pragma once

#include <audio/AudioClip.h>
#include <audio/AudioClipAsset.h>
#include <audio/AudioComponentData.h>
#include <core/template/ReferenceObject.h>
#include <core/util/Uuid.h>
#include <framework/world/AsyncAssetSlot.h>
#include <framework/world/Component.h>

#include <string>
#include <string_view>

namespace sky {

    class SerializationContext;
    class AudioSource;
    class AudioSystem;

    class AudioSourceComponent : public ComponentAdaptor<AudioSourceData> {
    public:
        AudioSourceComponent();
        ~AudioSourceComponent() override;

        static void Reflect(SerializationContext *context);
        COMPONENT_RUNTIME_INFO(AudioSourceComponent)

        void        SetClip(const Uuid &id);
        const Uuid &GetClip() const
        {
            return data.clip;
        }

        void  SetVolume(float value);
        float GetVolume() const
        {
            return data.volume;
        }

        void  SetPitch(float value);
        float GetPitch() const
        {
            return data.pitch;
        }

        void SetLoop(bool value);
        bool GetLoop() const
        {
            return data.loop;
        }

        void SetPlayOnStart(bool value);
        bool GetPlayOnStart() const
        {
            return data.playOnStart;
        }

        void  SetSpatialBlend(float value);
        float GetSpatialBlend() const
        {
            return data.spatialBlend;
        }

        void  SetMinDistance(float value);
        float GetMinDistance() const
        {
            return data.minDistance;
        }

        void  SetMaxDistance(float value);
        float GetMaxDistance() const
        {
            return data.maxDistance;
        }

        void               SetBus(const std::string &value);
        const std::string &GetBus() const
        {
            return data.bus;
        }

        ComponentPreparation PrepareForWorld(World &world, std::string &error) override;
        ComponentPreparation PollWorldPreparation(std::string &error) override;
        void                 CancelPreparation() override;
        void                 OnDataChanged(std::string_view fieldName) override;

        void SyncTransform();
        void PollClipAsset();
        void OnSimulationStart();
        void OnSimulationStop();

        AudioSource *GetSource() const
        {
            return source;
        }
        AudioClip *GetClipResource() const
        {
            return clip.Get();
        }

    private:
        friend class AudioSystem;
        bool TryAttachToWorld(std::string &error) override;
        void OnAttachToWorld() override;
        void OnDetachFromWorld() override;

        void ApplySourceParams();
        void LoadClipResource();
        void ReleasePlayback();

        AudioSource              *source = nullptr;
        AudioSystem              *system = nullptr;
        CounterPtr<AudioClip>     clip;
        AsyncAssetSlot<AudioClip> clipSlot;
        bool                      pendingPlayOnLoad = false;
    };

} // namespace sky
