//
// Created on 2026/09/21.
//

#include <audio/AudioBus.h>
#include <audio/AudioClip.h>
#include <audio/AudioEngine.h>
#include <audio/AudioListener.h>
#include <audio/AudioRegistry.h>
#include <gtest/gtest.h>

using namespace sky;

namespace {

    struct EngineCalls {
        bool     allowInit   = true;
        uint32_t initialized = 0;
        uint32_t shutdown    = 0;
        uint32_t destroyed   = 0;
    };

    class TestListener : public AudioListener {
    public:
        void SetPosition(const Vector3 &) override
        {
        }
        void SetOrientation(const Vector3 &, const Vector3 &) override
        {
        }
    };

    class TestEngine : public AudioEngine {
    public:
        explicit TestEngine(EngineCalls &inCalls) : calls(inCalls)
        {
        }
        ~TestEngine() override
        {
            ++calls.destroyed;
        }

    private:
        bool OnInitDevice() override
        {
            ++calls.initialized;
            return calls.allowInit;
        }
        void OnShutdownDevice() override
        {
            ++calls.shutdown;
        }
        AudioBus *CreateBusImpl(const std::string &name) override
        {
            return new AudioBus(name);
        }
        AudioListener *CreateListenerImpl() override
        {
            return new TestListener();
        }
        AudioSource *CreateSourceImpl() override
        {
            return nullptr;
        }
        AudioClip *CreateClipImpl(const AudioClipDesc &) override
        {
            return nullptr;
        }

        EngineCalls &calls;
    };

    class TestFactory : public AudioRegistry::Impl {
    public:
        explicit TestFactory(EngineCalls &inCalls) : calls(inCalls)
        {
        }
        AudioEngine *CreateAudioEngine() override
        {
            return new TestEngine(calls);
        }

    private:
        EngineCalls &calls;
    };

    class RegistryScope {
    public:
        RegistryScope()
        {
            AudioRegistry::Get()->UnRegister();
        }
        ~RegistryScope()
        {
            AudioRegistry::Get()->UnRegister();
        }
    };

    class TestClip : public AudioClip {
    public:
        bool Load() override
        {
            loaded = true;
            return true;
        }
        void Unload() override
        {
            loaded = false;
        }
        bool IsLoaded() const override
        {
            return loaded;
        }

    private:
        bool loaded = false;
    };

} // namespace

TEST(AudioTest, NullBackendContract)
{
    auto *registry = AudioRegistry::Get();
    registry->UnRegister();

    EXPECT_FALSE(registry->HasBackend());
    EXPECT_FALSE(registry->CreateEngine());
    EXPECT_EQ(registry->GetEngine(), nullptr);
    EXPECT_EQ(registry->CreateSource(), nullptr);
    EXPECT_EQ(registry->CreateClip(AudioClipDesc{}), nullptr);
}

TEST(AudioTest, RegistryOwnsDeviceSessionWithoutFramework)
{
    EngineCalls   calls;
    RegistryScope scope;
    auto         *registry = AudioRegistry::Get();
    registry->Register(new TestFactory(calls));
    ASSERT_TRUE(registry->CreateEngine());
    auto *engine = registry->GetEngine();
    ASSERT_NE(engine, nullptr);
    EXPECT_TRUE(engine->IsValid());
    ASSERT_NE(engine->GetMasterBus(), nullptr);
    ASSERT_NE(engine->GetBus(audio::MUSIC_BUS), nullptr);
    EXPECT_EQ(engine->GetBus(audio::MUSIC_BUS)->GetParent(), engine->GetMasterBus());
    EXPECT_TRUE(registry->CreateEngine());
    EXPECT_EQ(calls.initialized, 1U);
    registry->DestroyEngine();
    EXPECT_EQ(calls.shutdown, 1U);
    EXPECT_EQ(calls.destroyed, 1U);
    EXPECT_TRUE(registry->HasBackend());
    EXPECT_EQ(registry->GetEngine(), nullptr);
    EXPECT_TRUE(registry->CreateEngine());
    registry->UnRegister();
    EXPECT_EQ(calls.initialized, 2U);
    EXPECT_EQ(calls.shutdown, 2U);
    EXPECT_EQ(calls.destroyed, 2U);
    EXPECT_FALSE(registry->HasBackend());
}

TEST(AudioTest, FailedDeviceInitializationCanRetry)
{
    EngineCalls calls;
    calls.allowInit = false;
    RegistryScope scope;
    auto         *registry = AudioRegistry::Get();
    registry->Register(new TestFactory(calls));
    EXPECT_FALSE(registry->CreateEngine());
    EXPECT_EQ(registry->GetEngine(), nullptr);
    EXPECT_EQ(calls.destroyed, 1U);
    calls.allowInit = true;
    EXPECT_TRUE(registry->CreateEngine());
    EXPECT_EQ(calls.initialized, 2U);
    registry->UnRegister();
    EXPECT_EQ(calls.shutdown, 1U);
    EXPECT_EQ(calls.destroyed, 2U);
}

TEST(AudioTest, BusVolumePropagates)
{
    AudioBus master("master");
    AudioBus child("sfx", &master);
    AudioBus grandChild("reverb", &child);

    master.SetVolume(0.5f);
    child.SetVolume(0.5f);
    grandChild.SetVolume(0.5f);

    EXPECT_FLOAT_EQ(master.GetEffectiveVolume(), 0.5f);
    EXPECT_FLOAT_EQ(child.GetEffectiveVolume(), 0.25f);
    EXPECT_FLOAT_EQ(grandChild.GetEffectiveVolume(), 0.125f);

    child.SetVolume(0.f);
    EXPECT_FLOAT_EQ(child.GetEffectiveVolume(), 0.f);
    EXPECT_FLOAT_EQ(grandChild.GetEffectiveVolume(), 0.f);
}

TEST(AudioTest, BusReparentUpdatesEffectiveVolume)
{
    AudioBus quiet("quiet");
    quiet.SetVolume(0.25f);

    AudioBus loud("loud");
    loud.SetVolume(0.8f);

    AudioBus bus("bus", &quiet);
    EXPECT_FLOAT_EQ(bus.GetEffectiveVolume(), 0.25f);

    bus.SetParent(&loud);
    EXPECT_FLOAT_EQ(bus.GetEffectiveVolume(), 0.8f);
}

TEST(AudioTest, ClipMetadata)
{
    TestClip      clip;
    AudioClipDesc desc;
    desc.duration   = 3.5f;
    desc.channels   = 2;
    desc.sampleRate = 48000;
    desc.loadMode   = AudioLoadMode::Streaming;
    desc.defaultBus = "music";
    desc.loop       = true;
    clip.SetDesc(desc);

    EXPECT_FLOAT_EQ(clip.GetDuration(), 3.5f);
    EXPECT_EQ(clip.GetChannels(), 2u);
    EXPECT_EQ(clip.GetSampleRate(), 48000u);
    EXPECT_EQ(clip.GetLoadMode(), AudioLoadMode::Streaming);
    EXPECT_EQ(clip.GetDefaultBus(), "music");
    EXPECT_TRUE(clip.IsLoop());
    EXPECT_TRUE(clip.Load());
    EXPECT_TRUE(clip.IsLoaded());
}
