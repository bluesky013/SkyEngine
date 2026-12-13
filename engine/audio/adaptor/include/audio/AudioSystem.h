//
// Created on 2026/09/21.
//

#pragma once

#include <audio/AudioClip.h>
#include <audio/AudioTypes.h>
#include <framework/world/World.h>

#include <memory>
#include <vector>

namespace sky {

    class AudioEngine;
    class AudioSource;
    class AudioWorldHost;
    struct AudioWorldState;

    class AudioSystem : public IWorldSubSystem {
    public:
        // Manually owned systems must be destroyed before their audio device.
        AudioSystem();
        ~AudioSystem() override;

        static constexpr std::string_view NAME = "Audio";
        static AudioSystem               *Find(World &world);

        AudioEngine *GetEngine() const
        {
            return engine;
        }

        AudioSource *Play(AudioClip *clip, const AudioPlaybackDesc &desc = {});

    private:
        friend class AudioWorldHost;
        explicit AudioSystem(std::shared_ptr<AudioWorldState> state);
        void Stop();
        void OnAttachToWorld(World &inWorld) override;
        void OnDetachFromWorld(World &inWorld) override;
        void StartSimulation() override;
        void StopSimulation() override;
        void Tick(float time) override;

        void UpdateListener(World &inWorld);

        AudioEngine *engine = nullptr;
        World       *world  = nullptr;

        struct PlayingSource {
            CounterPtr<AudioClip>        clip;
            std::unique_ptr<AudioSource> source;
        };
        std::vector<PlayingSource>       sources;
        std::shared_ptr<AudioWorldState> state;
        bool                             stopped = false;
    };

} // namespace sky
