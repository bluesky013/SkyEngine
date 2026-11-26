//
// Created on 2026/11/26.
//

#include <audio/AudioBus.h>
#include <audio/AudioEngine.h>
#include <audio/AudioListener.h>
#include <audio/AudioRegistry.h>
#include <audio/AudioSource.h>
#include <audio/AudioSystem.h>
#include <audio/AudioWorldHost.h>
#include <audio/components/AudioSourceComponent.h>
#include <framework/world/TransformComponent.h>
#include <gtest/gtest.h>

using namespace sky;

namespace {
    struct PlaybackState {
        bool device              = false;
        bool releasedAfterDevice = false;
        int  sources             = 0;
        int  positionUpdates     = 0;
    };

    class TestSource final : public AudioSource {
    public:
        explicit TestSource(PlaybackState &state) : state(state)
        {
            ++state.sources;
        }
        ~TestSource() override
        {
            state.releasedAfterDevice |= !state.device;
            --state.sources;
        }
        void Play() override
        {
        }
        void Pause() override
        {
        }
        void Stop() override
        {
        }
        bool IsPlaying() const override
        {
            return false;
        }
        void SetClip(AudioClip *) override
        {
        }
        void SetVolume(float) override
        {
        }
        void SetPitch(float) override
        {
        }
        void SetLoop(bool) override
        {
        }
        void SetBus(AudioBus *) override
        {
        }
        void SetSpatialBlend(float) override
        {
        }
        void SetPosition(const Vector3 &) override
        {
            ++state.positionUpdates;
        }
        void SetVelocity(const Vector3 &) override
        {
        }
        void SetAttenuation(AttenuationModel, float, float) override
        {
        }
        void SetDopplerFactor(float) override
        {
        }

    private:
        PlaybackState &state;
    };

    class TestEngine final : public AudioEngine {
    public:
        explicit TestEngine(PlaybackState &state) : state(state)
        {
        }

    private:
        bool OnInitDevice() override
        {
            state.device = true;
            return true;
        }
        void OnShutdownDevice() override
        {
            state.device = false;
        }
        AudioBus *CreateBusImpl(const std::string &name) override
        {
            return new AudioBus(name);
        }
        AudioListener *CreateListenerImpl() override
        {
            return nullptr;
        }
        AudioSource *CreateSourceImpl() override
        {
            return new TestSource(state);
        }
        AudioClip *CreateClipImpl(const AudioClipDesc &) override
        {
            return nullptr;
        }
        PlaybackState &state;
    };

    class TestFactory final : public AudioRegistry::Impl {
    public:
        explicit TestFactory(PlaybackState &state) : state(state)
        {
        }
        AudioEngine *CreateAudioEngine() override
        {
            return new TestEngine(state);
        }

    private:
        PlaybackState &state;
    };
} // namespace

TEST(AudioWorldTest, DrainReleasesAttachedAndOneShotSourcesBeforeDevice)
{
    PlaybackState state;
    auto         *registry = AudioRegistry::Get();
    registry->Register(new TestFactory(state));
    ASSERT_TRUE(registry->CreateEngine());
    AudioWorldHost host;
    WorldPtr       world  = World::CreateWorld();
    auto           system = host.CreateSystem();
    auto          *audio  = system.get();
    world->AddSubSystem(Name(AudioSystem::NAME.data()), system.release());
    auto *component = world->CreateActor()->AddComponent<AudioSourceComponent>();
    ASSERT_NE(component, nullptr);
    ASSERT_NE(component->GetSource(), nullptr);
    ASSERT_NE(audio->Play(nullptr), nullptr);
    EXPECT_EQ(state.sources, 2);
    const int updates = state.positionUpdates;
    world->Tick(0.01f);
    EXPECT_EQ(state.positionUpdates, updates + 1);

    host.Drain();
    EXPECT_EQ(state.sources, 0);
    EXPECT_EQ(component->GetSource(), nullptr);
    EXPECT_EQ(audio->GetEngine(), nullptr);
    EXPECT_EQ(audio->Play(nullptr), nullptr);
    EXPECT_EQ(host.CreateSystem(), nullptr);
    registry->UnRegister();
    component->SetVolume(0.5f);
    world->Tick(0.01f);
    world.Reset(nullptr);
    EXPECT_FALSE(state.releasedAfterDevice);
}

TEST(AudioWorldTest, SilentWorldAcceptsSourceAndDrainsWithoutDevice)
{
    AudioRegistry::Get()->UnRegister();
    AudioWorldHost host;
    WorldPtr       world = World::CreateWorld();
    world->AddSubSystem(Name(AudioSystem::NAME.data()), host.CreateSystem().release());
    auto *component = world->CreateActor()->AddComponent<AudioSourceComponent>();
    ASSERT_NE(component, nullptr);
    EXPECT_EQ(component->GetSource(), nullptr);
    world->Tick(0.01f);
    host.Drain();
    world.Reset(nullptr);
}

TEST(AudioWorldTest, SourceRejectsAttachmentWithoutRequiredWorldSystem)
{
    WorldPtr world = World::CreateWorld();
    auto    *actor = world->CreateActor();
    EXPECT_EQ(actor->AddComponent<AudioSourceComponent>(), nullptr);
    EXPECT_EQ(actor->GetComponent<AudioSourceComponent>(), nullptr);
}

TEST(AudioWorldTest, DestroyingWorldBeforeHostRemovesTrackedSystem)
{
    AudioRegistry::Get()->UnRegister();
    AudioWorldHost host;
    WorldPtr       world = World::CreateWorld();
    world->AddSubSystem(Name(AudioSystem::NAME.data()), host.CreateSystem().release());
    world.Reset(nullptr);
    host.Drain();
    EXPECT_EQ(host.CreateSystem(), nullptr);
}

TEST(AudioWorldTest, ForeignSubsystemUnderAudioNameCannotAcquireSource)
{
    WorldPtr world = World::CreateWorld();
    world->AddSubSystem(Name(AudioSystem::NAME.data()), new IWorldSubSystem());
    EXPECT_EQ(AudioSystem::Find(*world), nullptr);
    auto *actor = world->CreateActor();
    EXPECT_EQ(actor->AddComponent<AudioSourceComponent>(), nullptr);
}
