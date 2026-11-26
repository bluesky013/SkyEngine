//
// Created on 2026/09/21.
//

#include "MinAudioBackend.h"

#include <audio/AudioRegistry.h>
#include <audio/AudioSystem.h>
#include <audio/components/AudioSourceComponent.h>
#include <framework/application/ModuleManager.h>
#include <framework/interface/ISystem.h>
#include <framework/interface/Interface.h>
#include <framework/world/WorldDesc.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include <gtest/gtest.h>

using namespace sky;

#if SKY_AUDIO_TEST_STATIC_MODULES
extern "C" bool SkyEngineRegisterStaticModules(sky::ModuleManager &manager);
#endif

namespace {
    void RegisterStaticModules(ModuleManager &manager)
    {
#if SKY_AUDIO_TEST_STATIC_MODULES
        EXPECT_TRUE(SkyEngineRegisterStaticModules(manager));
#endif
    }

    class AudioModuleSession final : public ISystemNotify {
    public:
        AudioModuleSession()
        {
            RegisterStaticModules(manager);
            Interface<ISystemNotify>::Get()->Register(*this);
        }
        ~AudioModuleSession() override
        {
            EXPECT_TRUE(manager.UnLoadModules());
            Interface<ISystemNotify>::Get()->UnRegister();
        }
        void SetExit() override
        {
        }
        ModuleManager *GetModuleManager() const override
        {
            return &manager;
        }
        bool Start()
        {
            StartArguments arguments;
            return manager.TopoSort() && manager.LoadModules(arguments) && manager.StartModules();
        }
        mutable ModuleManager manager;
    };

    class NullAudioFactory final : public AudioRegistry::Impl {
    public:
        AudioEngine *CreateAudioEngine() override
        {
            return new MinAudioEngine(true);
        }
    };
} // namespace

TEST(AudioModuleLoadTest, LoadsModuleAndRegistersBackend)
{
    auto *registry = AudioRegistry::Get();
    registry->UnRegister();
    ASSERT_FALSE(registry->HasBackend());

    ModuleManager manager;
    RegisterStaticModules(manager);
    ASSERT_TRUE(manager.RegisterModule({"AudioModule", {}}));
    ASSERT_TRUE(manager.TopoSort());

    StartArguments args;
    ASSERT_TRUE(manager.LoadModules(args));
    ASSERT_TRUE(manager.StartModules());

    EXPECT_TRUE(registry->HasBackend());
    EXPECT_TRUE(manager.UnLoadModules());
    EXPECT_FALSE(registry->HasBackend());
}

TEST(AudioModuleLoadTest, WorldSessionDrainsNullDeviceSourcesBeforeRetainedWorldDestruction)
{
    auto *registry = AudioRegistry::Get();
    registry->Register(new NullAudioFactory());
    ASSERT_TRUE(registry->CreateEngine());

    AudioModuleSession session;
    ASSERT_TRUE(session.manager.RegisterModule({"Audio.Metadata", {}}));
    ASSERT_TRUE(session.manager.RegisterModule({"Audio.World", {"Audio.Metadata"}}));
    ASSERT_TRUE(session.Start());
    WorldPtr  world = World::CreateWorld();
    WorldDesc description;
    description.subSystems.push_back({Name(AudioSystem::NAME.data()), {}, true});
    ASSERT_TRUE(world->Build(description));
    auto *component = world->CreateActor()->AddComponent<AudioSourceComponent>();
    ASSERT_NE(component, nullptr);
    ASSERT_NE(component->GetSource(), nullptr);

    CounterPtr<AudioClip> clip(registry->CreateClip({}));
    ASSERT_TRUE(clip);
    // A valid mono PCM frame exercises sound teardown while the null device is live.
    clip->SetEncodedData({'R', 'I',  'F',  'F', 38, 0, 0,    0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16,  0, 0, 0, 1, 0, 1,
                          0,   0x80, 0xbb, 0,   0,  0, 0x77, 1, 0,   2,   0,   16,  0,   'd', 'a', 't', 'a', 2, 0, 0, 0, 0, 0});
    ASSERT_TRUE(clip->Load());
    auto *audio = AudioSystem::Find(*world);
    ASSERT_NE(audio, nullptr);
    ASSERT_NE(audio->Play(clip.Get()), nullptr);
    EXPECT_TRUE(session.manager.UnLoadModules());
    EXPECT_FALSE(WorldSubSystemRegistry::Get().IsRegistered(Name(AudioSystem::NAME.data())));
    EXPECT_EQ(component->GetSource(), nullptr);
    EXPECT_EQ(audio->GetEngine(), nullptr);
    registry->UnRegister();
    EXPECT_TRUE(clip->IsLoaded());
    clip->Unload();
    EXPECT_TRUE(clip->Load());
    world->Tick(0.01f);
    component->SetClip({});
    world.Reset(nullptr);
    clip.Reset(nullptr);
}

TEST(AudioModuleLoadTest, BackendConflictLeavesExistingOwnerIntact)
{
    auto *registry = AudioRegistry::Get();
    registry->Register(new NullAudioFactory());
    ASSERT_TRUE(registry->CreateEngine());
    auto         *engine = registry->GetEngine();
    ModuleManager manager;
    RegisterStaticModules(manager);
    ASSERT_TRUE(manager.RegisterModule({"AudioModule", {}}));
    ASSERT_TRUE(manager.TopoSort());
    StartArguments args;
    EXPECT_FALSE(manager.LoadModules(args));
    EXPECT_EQ(registry->GetEngine(), engine);
    EXPECT_TRUE(manager.UnLoadModules());
    EXPECT_EQ(registry->GetEngine(), engine);
    registry->UnRegister();
}
