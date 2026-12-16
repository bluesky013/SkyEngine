//
// Created on 2026/11/11.
//
#include <content/assets/ContentReflection.h>
#include <content/assets/WorldSource.h>
#include <weather/particle/WeatherParticleInputs.h>

#include <content/assets/WorldAsset.h>
#include <framework/interface/Interface.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/SerializationUtil.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/WorldDesc.h>
#include <gtest/gtest.h>
#include <particle/assets/ParticlePreviewEffectRegistry.h>
#include <particle/world/ParticleSystem.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <sstream>
#include <weather/IWeatherSession.h>
#include <weather/assets/WeatherArchive.h>
#include <weather/particle/PrecipitationComponent.h>
#include <weather/world/WeatherSystem.h>

#if __has_include(<weather/WeatherSession.h>) || __has_include(<aurora/renderer/IRenderFeature.h>)
    #error Weather Particle integration must not inherit simulation host or renderer implementation headers.
#endif

using namespace sky;
using namespace sky::weather;
using namespace sky::particle;

namespace {
    class CountingSession final : public IWeatherSession {
    public:
        std::shared_ptr<IWeatherSession> actual;
        mutable uint32_t                 acquired   = 0;
        bool                             wrongWorld = false;
        WeatherResult<uint64_t>          Enqueue(const WeatherCommand &value) override
        {
            return actual->Enqueue(value);
        }
        std::shared_ptr<const WeatherSnapshot> AcquireSnapshot() const override
        {
            ++acquired;
            auto copy = std::make_shared<WeatherSnapshot>(*actual->AcquireSnapshot());
            if (wrongWorld)
                copy->stamp.world = Uuid::Create();
            return copy;
        }
        std::vector<WeatherCommandCompletion> DrainCompletions() override
        {
            return actual->DrainCompletions();
        }
        WeatherDiagnostics GetDiagnostics() const override
        {
            return actual->GetDiagnostics();
        }
        WeatherStatus Save(WeatherCheckpoint &out) const override
        {
            return actual->Save(out);
        }
        WeatherStatus Restore(const WeatherCheckpoint &in) override
        {
            return actual->Restore(in);
        }
    };
    class CountingProvider final : public IWeatherWorldProvider {
    public:
        std::shared_ptr<CountingSession>                session  = std::make_shared<CountingSession>();
        uint32_t                                        resolved = 0;
        WeatherResult<std::shared_ptr<IWeatherSession>> Resolve(const Uuid &) override
        {
            ++resolved;
            return std::shared_ptr<IWeatherSession>(session);
        }
    };
    class Sink final : public IParticleRenderSink {
    public:
        std::shared_ptr<const ParticleRenderFrame> frame;
        Uuid                                       removed;
        void                                       Submit(std::shared_ptr<const ParticleRenderFrame> value) override
        {
            frame = std::move(value);
        }
        void RemoveWorld(const Uuid &world) override
        {
            removed = world;
            if (frame && frame->world == world)
                frame.reset();
        }
    };
    class WeatherParticles : public testing::Test {
    protected:
        void SetUp() override
        {
            std::string error;
            ASSERT_TRUE(RegisterWeatherWorld(error)) << error;
            WorldDesc     desc;
            WeatherConfig config;
            config.stepSeconds      = 0.125;
            config.initial.rainRate = 20;
            config.initial.snowRate = 5;
            config.initial.wind     = {4, 0, 0};
            desc.subSystems.push_back({Name("Weather"), Any(config), true});
            world = WorldPtr(World::CreateWorld());
            ASSERT_TRUE(world->Build(desc)) << world->GetLastError();
            particles = new ParticleSystem();
            world->AddSubSystem(Name("Particle"), particles);
            original      = Interface<IWeatherWorldProvider>::Get()->GetApi();
            auto resolved = original->Resolve(world->GetRuntimeId());
            ASSERT_TRUE(std::holds_alternative<std::shared_ptr<IWeatherSession>>(resolved));
            counted.session->actual = std::get<std::shared_ptr<IWeatherSession>>(resolved);
            Interface<IWeatherWorldProvider>::Get()->UnRegister();
            Interface<IWeatherWorldProvider>::Get()->Register(counted);
            Interface<IParticleInputProvider>::Get()->Register(inputs);
            Interface<IParticleRenderSink>::Get()->Register(sink);
            world->StartSimulation();
        }
        void TearDown() override
        {
            world.Reset(nullptr);
            ParticlePreviewEffectRegistry::Get()->ClearAll();
            Interface<IParticleInputProvider>::Get()->UnRegister();
            Interface<IParticleRenderSink>::Get()->UnRegister();
            Interface<IWeatherWorldProvider>::Get()->UnRegister();
            if (original)
                Interface<IWeatherWorldProvider>::Get()->Register(*original);
            UnregisterWeatherWorld();
        }
        Actor *Add(bool snow = false, ParticleSimSpace space = ParticleSimSpace::WORLD)
        {
            ParticleEffectDesc  effect;
            ParticleEmitterDesc emitter;
            emitter.name                = Name("precipitation");
            emitter.space               = space;
            emitter.capacity            = 64;
            emitter.spawn.rate          = 4;
            emitter.spawn.warmupSeconds = 0.5f;
            ParticleModuleDesc init;
            init.type = ParticleModuleType::INITIALIZE;
            init.parameters.push_back({Name("lifetime"), ParticleValue{.constant = 10.f}});
            emitter.modules.push_back(init);
            emitter.renderers.push_back({});
            effect.emitters.push_back(emitter);
            const auto compiled = CompileParticleEffect(effect);
            if (!compiled.succeeded) {
                ADD_FAILURE() << "Compile failed";
                return nullptr;
            }
            auto data           = std::make_shared<ParticleEffectAssetData>();
            data->programs      = compiled.programs;
            data->valid         = true;
            const auto effectId = Uuid::Create();
            ParticlePreviewEffectRegistry::Get()->Set(world->GetRuntimeId(), effectId, data);
            auto *actor = world->CreateActor();
            if (!actor)
                return nullptr;
            auto *particle = actor->AddComponent<ParticleComponent>();
            auto *binding  = actor->AddComponent<PrecipitationComponent>();
            if (!particle || !binding)
                return nullptr;
            particle->SetEffect(effectId);
            particle->SetExternalInputs(true);
            auto settings          = binding->GetSettings();
            settings.referenceRate = 10.f;
            settings.snow          = snow;
            binding->SetSettings(settings);
            return actor;
        }
        float X() const
        {
            return sink.frame->emitters.front().instances.front().position.x;
        }
        WorldPtr               world;
        ParticleSystem        *particles = nullptr;
        IWeatherWorldProvider *original  = nullptr;
        CountingProvider       counted;
        WeatherParticleInputs  inputs;
        Sink                   sink;
    };
} // namespace

TEST_F(WeatherParticles, OneCommittedSnapshotDrivesRainSnowAndRetainedFrames)
{
    ASSERT_TRUE(Add());
    ASSERT_TRUE(Add(true));
    world->Tick(0.5f);
    ASSERT_TRUE(sink.frame);
    ASSERT_EQ(sink.frame->emitters.size(), 2u);
    EXPECT_EQ(counted.resolved, 1u);
    EXPECT_EQ(counted.session->acquired, 1u);
    const auto snapshot = counted.session->actual->AcquireSnapshot();
    size_t     small = 0, large = 0;
    for (const auto &emitter : sink.frame->emitters) {
        ASSERT_TRUE(emitter.inputSource);
        EXPECT_EQ(emitter.inputSource->revision, snapshot->stamp.revision);
        EXPECT_EQ(emitter.inputSource->world, snapshot->stamp.world);
        if (emitter.instances.size() == 1)
            ++small;
        if (emitter.instances.size() == 4)
            ++large;
        ASSERT_FALSE(emitter.instances.empty());
        EXPECT_FLOAT_EQ(emitter.instances.front().position.x, 2.f);
    }
    EXPECT_EQ(small, 1u);
    EXPECT_EQ(large, 1u);
    const auto retained = sink.frame;
    world->Tick(0.5f);
    EXPECT_FLOAT_EQ(retained->emitters.front().instances.front().position.x, 2.f);
    EXPECT_FLOAT_EQ(X(), 4.f);
}

TEST_F(WeatherParticles, PauseSeekExposureAndWorldResetHaveExplicitLifetime)
{
    auto *actor = Add();
    ASSERT_TRUE(actor);
    const auto actorId = actor->GetUuid();
    world->Tick(0.5f);
    ASSERT_EQ(particles->GetActiveParticleCount(), 4u);
    auto session = counted.session->actual;
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session->Enqueue({WeatherCommandType::PAUSE})));
    world->Tick(0.5f);
    EXPECT_FLOAT_EQ(X(), 2.f);
    EXPECT_EQ(particles->GetActiveParticleCount(), 4u);
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session->Enqueue({WeatherCommandType::SEEK, {}, 20.0})));
    world->Tick(0);
    EXPECT_EQ(particles->GetActiveParticleCount(), 0u);
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session->Enqueue({WeatherCommandType::RESUME})));
    world->Tick(0.5f);
    EXPECT_FLOAT_EQ(X(), 2.f);
    auto *binding     = actor->GetComponent<PrecipitationComponent>();
    auto  settings    = binding->GetSettings();
    settings.exposure = 0;
    binding->SetSettings(settings);
    world->Tick(0.5f);
    EXPECT_EQ(particles->GetActiveParticleCount(), 4u);
    EXPECT_FLOAT_EQ(X(), 4.f);
    const auto oldId = world->GetRuntimeId();
    world->Reset();
    EXPECT_EQ(particles->GetActiveParticleCount(), 0u);
    EXPECT_EQ(sink.removed, oldId);
    EXPECT_FALSE(sink.frame);
    EXPECT_FALSE(PrecipitationRegistry::Get()->Find(oldId, actorId));
    EXPECT_TRUE(session->AcquireSnapshot()->stopped);
}

TEST_F(WeatherParticles, MissingBindingAndServiceLossDoNotAdvanceAnyEmitter)
{
    auto *first  = Add();
    auto *second = Add(true);
    ASSERT_TRUE(first && second);
    world->Tick(0.5f);
    ASSERT_TRUE(sink.frame);
    const auto count    = particles->GetActiveParticleCount();
    const auto retained = sink.frame;
    auto      *binding  = second->GetComponent<PrecipitationComponent>();
    binding->OnDetachFromWorld();
    world->Tick(0.5f);
    EXPECT_FALSE(sink.frame);
    EXPECT_FALSE(particles->GetLastError().empty());
    EXPECT_EQ(particles->GetActiveParticleCount(), count);
    std::string error;
    ASSERT_TRUE(binding->TryAttachToWorld(error)) << error;
    counted.session->wrongWorld = true;
    world->Tick(0.5f);
    EXPECT_FALSE(sink.frame);
    EXPECT_EQ(particles->GetActiveParticleCount(), count);
    counted.session->wrongWorld = false;
    Interface<IParticleInputProvider>::Get()->UnRegister();
    world->Tick(0.5f);
    EXPECT_EQ(particles->GetActiveParticleCount(), count);
    Interface<IParticleInputProvider>::Get()->Register(inputs);
    world->Tick(0.5f);
    ASSERT_TRUE(sink.frame);
    EXPECT_TRUE(particles->GetLastError().empty());
    EXPECT_FLOAT_EQ(X(), 4.f);
    EXPECT_FLOAT_EQ(retained->emitters.front().instances.front().position.x, 2.f);
    second->RemoveComponent<PrecipitationComponent>();
    world->Tick(0.5f);
    EXPECT_FALSE(sink.frame);
    EXPECT_FALSE(particles->GetLastError().empty());
}

TEST_F(WeatherParticles, ConsumerAdvectionLimitRejectsWholeBatchAndRecoversWithoutAdvancing)
{
    auto *first  = Add();
    auto *second = Add(true);
    ASSERT_TRUE(first && second);
    world->Tick(0.5f);
    ASSERT_TRUE(sink.frame);
    const auto  retained   = sink.frame;
    const auto  count      = particles->GetActiveParticleCount();
    const float initialX   = X();
    auto       *binding    = second->GetComponent<PrecipitationComponent>();
    auto        settings   = binding->GetSettings();
    settings.windInfluence = 6.f;
    ASSERT_TRUE(binding->SetSettings(settings));
    const auto     session = counted.session->actual;
    WeatherCommand highWind;
    highWind.target      = session->AcquireSnapshot()->state;
    highWind.target.wind = {2000.f, 0.f, 0.f};
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session->Enqueue(highWind)));
    world->Tick(0.f);
    const auto snapshot = session->AcquireSnapshot();
    const auto mapped   = EvaluatePrecipitation(settings, *snapshot);
    ASSERT_TRUE(std::holds_alternative<PrecipitationFrame>(mapped));
    EXPECT_FLOAT_EQ(std::get<PrecipitationFrame>(mapped).advectionVelocity.x, 12000.f);
    const ParticleInputRequest         requests[] = {{first->GetUuid(), Uuid::Create(), {}}, {second->GetUuid(), Uuid::Create(), {}}};
    std::vector<ParticleInstanceInput> output(1);
    output.front().rateScale         = 7.f;
    output.front().advectionVelocity = {3.f, 2.f, 1.f};
    std::string error;
    EXPECT_FALSE(inputs.Evaluate(world->GetRuntimeId(), requests, output, error));
    EXPECT_FALSE(error.empty());
    ASSERT_EQ(output.size(), 1u);
    EXPECT_FLOAT_EQ(output.front().rateScale, 7.f);
    EXPECT_FLOAT_EQ(output.front().advectionVelocity.x, 3.f);
    world->Tick(0.5f);
    EXPECT_FALSE(sink.frame);
    EXPECT_FALSE(particles->GetLastError().empty());
    EXPECT_EQ(particles->GetActiveParticleCount(), count);
    EXPECT_FLOAT_EQ(retained->emitters.front().instances.front().position.x, initialX);
    auto restoredWind        = highWind;
    restoredWind.target.wind = {4.f, 0.f, 0.f};
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session->Enqueue(restoredWind)));
    settings.windInfluence = 1.f;
    ASSERT_TRUE(binding->SetSettings(settings));
    world->Tick(0.5f);
    ASSERT_TRUE(sink.frame);
    EXPECT_TRUE(particles->GetLastError().empty());
    EXPECT_FLOAT_EQ(X(), initialX + 2.f);
    EXPECT_FLOAT_EQ(retained->emitters.front().instances.front().position.x, initialX);
}

TEST_F(WeatherParticles, LocalAdvectionAndReflectedSettingsRoundtrip)
{
    auto *actor = Add(false, ParticleSimSpace::LOCAL);
    ASSERT_TRUE(actor);
    actor->GetComponent<TransformComponent>()->SetLocalScale({2, 2, 2});
    auto *component        = actor->GetComponent<PrecipitationComponent>();
    auto  settings         = component->GetSettings();
    settings.referenceRate = 5;
    settings.exposure      = 0.5f;
    settings.windInfluence = 0.5f;
    settings.followPause   = false;
    component->SetSettings(settings);
    std::stringstream stream;
    OStreamArchive    output(stream);
    {
        JsonOutputArchive writer(output);
        component->SaveJson(writer);
    }
    PrecipitationComponent restored;
    IStreamArchive         input(stream);
    JsonInputArchive       reader(input);
    restored.LoadJson(reader);
    EXPECT_FLOAT_EQ(restored.GetSettings().referenceRate, 5.f);
    EXPECT_FLOAT_EQ(restored.GetSettings().exposure, 0.5f);
    EXPECT_FLOAT_EQ(restored.GetSettings().windInfluence, 0.5f);
    EXPECT_FALSE(restored.GetSettings().followPause);
    world->Tick(0.5f);
    ASSERT_TRUE(sink.frame);
    EXPECT_FLOAT_EQ(X(), 1.f);
    actor->GetComponent<TransformComponent>()->SetLocalScale({0, 0, 0});
    world->Tick(0.5f);
    EXPECT_FALSE(sink.frame);
    EXPECT_FALSE(particles->GetLastError().empty());
}

TEST_F(WeatherParticles, ReflectedInvalidEditsPreserveAttachedSettingsAndParticleOutput)
{
    auto *actor = Add();
    ASSERT_TRUE(actor);
    auto      *component = actor->GetComponent<PrecipitationComponent>();
    const auto saved     = component->GetSettings();
    for (uint32_t field = 0; field < 3; ++field) {
        SCOPED_TRACE(field);
        auto invalid = saved;
        invalid.snow = true;
        if (field == 0)
            invalid.referenceRate = 0;
        else if (field == 1)
            invalid.exposure = -1;
        else
            invalid.windInfluence = 11;
        EXPECT_FALSE(component->SetSettings(invalid));
        EXPECT_FALSE(SetValue(*component, "precipitation", invalid));
        const auto *bound = PrecipitationRegistry::Get()->Find(world->GetRuntimeId(), actor->GetUuid());
        ASSERT_NE(bound, nullptr);
        EXPECT_EQ(bound->snow, saved.snow);
        EXPECT_FLOAT_EQ(bound->referenceRate, saved.referenceRate);
        EXPECT_FLOAT_EQ(bound->exposure, saved.exposure);
        EXPECT_FLOAT_EQ(bound->windInfluence, saved.windInfluence);
    }
    world->Tick(0.5f);
    ASSERT_TRUE(sink.frame);
    EXPECT_TRUE(particles->GetLastError().empty());
    EXPECT_EQ(particles->GetActiveParticleCount(), 4u);
}

TEST_F(WeatherParticles, InvalidJsonAndCookPreservePreviousSettingsAndProduct)
{
    auto *actor = Add();
    ASSERT_TRUE(actor);
    auto             *component = actor->GetComponent<PrecipitationComponent>();
    const auto        saved     = component->GetSettings();
    std::stringstream source;
    OStreamArchive    output(source);
    {
        JsonOutputArchive writer(output);
        SaveWorldJson(*world, writer);
    }
    const auto original = source.str();
    const auto encode   = [](const rapidjson::Value &value) {
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        EXPECT_TRUE(value.Accept(writer));
        return std::string(buffer.GetString(), buffer.GetSize());
    };
    const auto cook = [](const std::string &text, WorldAssetData &product, std::string &error) {
        std::stringstream stream(text);
        IStreamArchive    input(stream);
        return CookWorldJson(input, product, error);
    };
    const auto encodeProduct = [](const WorldAssetData &product) {
        std::stringstream   bytes;
        OStreamArchive      output(bytes);
        BinaryOutputArchive writer(output);
        product.Save(writer);
        EXPECT_TRUE(writer.IsValid());
        return bytes.str();
    };
    WorldAssetData product;
    std::string    error;
    ASSERT_TRUE(cook(original, product, error)) << error;
    const auto previousProduct = encodeProduct(product);
    for (uint32_t field = 0; field < 4; ++field) {
        SCOPED_TRACE(field);
        rapidjson::Document json;
        json.Parse(original.c_str());
        ASSERT_FALSE(json.HasParseError());
        rapidjson::Value *data = nullptr;
        for (auto &entry : json["actors"][0]["components"].GetArray()) {
            if (component->GetTypeId().ToString() == entry["type"].GetString())
                data = &entry["data"];
        }
        ASSERT_NE(data, nullptr);
        auto &fields = (*data)["elements"];
        fields["snow"].SetBool(true);
        if (field == 0)
            fields["referenceRate"].SetFloat(0.f);
        else if (field == 1)
            fields["exposure"].SetFloat(-1.f);
        else if (field == 2)
            fields["windInfluence"].SetFloat(11.f);
        else
            fields["referenceRate"].SetString("invalid", json.GetAllocator());
        std::stringstream text(encode(*data));
        IStreamArchive    input(text);
        JsonInputArchive  reader(input);
        component->LoadJson(reader);
        EXPECT_FALSE(reader.GetError().empty());
        EXPECT_EQ(component->GetSettings().snow, saved.snow);
        EXPECT_FLOAT_EQ(component->GetSettings().referenceRate, saved.referenceRate);
        EXPECT_FLOAT_EQ(component->GetSettings().exposure, saved.exposure);
        EXPECT_FLOAT_EQ(component->GetSettings().windInfluence, saved.windInfluence);
        EXPECT_FALSE(cook(encode(json), product, error));
        EXPECT_FALSE(error.empty());
        EXPECT_EQ(encodeProduct(product), previousProduct);
    }
    world->Tick(0.5f);
    ASSERT_TRUE(sink.frame);
    EXPECT_TRUE(particles->GetLastError().empty());
}

TEST_F(WeatherParticles, ProviderFailurePreservesOutputAndUncontrolledActorsDoNotQueryWeather)
{
    auto *actor = Add();
    ASSERT_TRUE(actor);
    const ParticleInputRequest         request{actor->GetUuid(), actor->GetComponent<ParticleComponent>()->GetAttachment(), {}};
    std::vector<ParticleInstanceInput> output;
    std::string                        error;
    ASSERT_TRUE(inputs.Evaluate(world->GetRuntimeId(), std::span{&request, 1}, output, error));
    ASSERT_EQ(output.size(), 1u);
    const auto originalRevision = output.front().source->revision;
    counted.session->wrongWorld = true;
    EXPECT_FALSE(inputs.Evaluate(world->GetRuntimeId(), std::span{&request, 1}, output, error));
    EXPECT_EQ(output.front().source->revision, originalRevision);
    actor->GetComponent<ParticleComponent>()->SetExternalInputs(false);
    const auto before = counted.resolved;
    world->Tick(0.5f);
    EXPECT_EQ(counted.resolved, before);
    EXPECT_TRUE(particles->GetLastError().empty());
    EXPECT_GT(particles->GetActiveParticleCount(), 0u);
}

TEST_F(WeatherParticles, ConsumerRejectsIncompleteInvalidAndRegressingBatchesBeforeApplyingControls)
{
    class ScriptedInputs final : public IParticleInputProvider {
    public:
        ParticleInstanceInput value;
        bool                  incomplete = false;
        bool                  invalid    = false;
        bool
        Evaluate(const Uuid &, std::span<const ParticleInputRequest> requests, std::vector<ParticleInstanceInput> &output, std::string &) override
        {
            output.assign(requests.size(), value);
            if (incomplete)
                output.pop_back();
            if (invalid)
                output.back().exposure = -1;
            return true;
        }
    } scripted;
    ASSERT_TRUE(Add());
    ASSERT_TRUE(Add(true));
    scripted.value.source            = {world->GetRuntimeId(), 1, 10, 0};
    scripted.value.advectionVelocity = {4, 0, 0};
    Interface<IParticleInputProvider>::Get()->UnRegister();
    Interface<IParticleInputProvider>::Get()->Register(scripted);
    world->Tick(0.5f);
    ASSERT_TRUE(sink.frame);
    ASSERT_EQ(particles->GetActiveParticleCount(), 4u);
    EXPECT_FLOAT_EQ(X(), 2.f);
    scripted.incomplete = true;
    world->Tick(0.5f);
    EXPECT_FALSE(sink.frame);
    EXPECT_EQ(particles->GetActiveParticleCount(), 4u);
    scripted.incomplete = false;
    scripted.invalid    = true;
    world->Tick(0.5f);
    EXPECT_FALSE(sink.frame);
    EXPECT_EQ(particles->GetActiveParticleCount(), 4u);
    scripted.invalid                = false;
    scripted.value.source->revision = 9;
    world->Tick(0.5f);
    EXPECT_FALSE(sink.frame);
    EXPECT_EQ(particles->GetActiveParticleCount(), 4u);
    scripted.value.source->generation = 2;
    scripted.value.source->revision   = 1;
    world->Tick(0.5f);
    ASSERT_TRUE(sink.frame);
    EXPECT_EQ(particles->GetActiveParticleCount(), 4u);
    EXPECT_FLOAT_EQ(X(), 2.f);
    EXPECT_TRUE(particles->GetLastError().empty());
    Interface<IParticleInputProvider>::Get()->UnRegister();
}

TEST_F(WeatherParticles, CameraRelativeViewsOwnSeparateStorageAndPruneIndependently)
{
    class ViewProvider final : public IParticleViewProvider {
    public:
        std::vector<ParticleViewInfo> values;
        bool                          GetView(const Uuid &, ParticleViewInfo &out) const override
        {
            if (values.empty())
                return false;
            out = values.front();
            return true;
        }
        std::vector<ParticleViewInfo> GetViews(const Uuid &) const override
        {
            return values;
        }
    } views;
    struct ViewCleanup {
        ~ViewCleanup()
        {
            Interface<IParticleViewProvider>::Get()->UnRegister();
        }
    } cleanup;
    const auto a = Uuid::Create(), b = Uuid::Create();
    views.values = {{{0, 0, 0}, true, a}, {{100, 0, 0}, true, b}};
    Interface<IParticleViewProvider>::Get()->Register(views);
    auto *actor = Add();
    ASSERT_TRUE(actor);
    auto *component = actor->GetComponent<ParticleComponent>();
    component->SetCameraRelative(true);
    component->SetCameraOffset({});
    component->SetSpawnHalfExtent({});
    world->Tick(0.5f);
    ASSERT_TRUE(sink.frame);
    ASSERT_EQ(sink.frame->emitters.size(), 2u);
    EXPECT_EQ(counted.session->acquired, 1u);
    const auto retained = sink.frame;
    for (const auto &emitter : retained->emitters) {
        ASSERT_EQ(emitter.instances.size(), 4u);
        EXPECT_FLOAT_EQ(emitter.instances.front().position.x, emitter.view == a ? 2.f : 102.f);
    }
    views.values.front().position.x = 10;
    world->Tick(0.5f);
    for (const auto &emitter : sink.frame->emitters) {
        EXPECT_FLOAT_EQ(emitter.instances.front().position.x, emitter.view == a ? 4.f : 104.f);
        EXPECT_FLOAT_EQ(emitter.instances.back().position.x, emitter.view == a ? 12.f : 102.f);
    }
    views.values.erase(views.values.begin());
    world->Tick(0.5f);
    ASSERT_EQ(sink.frame->emitters.size(), 1u);
    EXPECT_EQ(sink.frame->emitters.front().view, b);
    EXPECT_EQ(particles->GetActiveParticleCount(), 12u);
    EXPECT_EQ(retained->emitters.size(), 2u);
    ParticleWorldConfig config;
    config.maxParticles = 3;
    ASSERT_TRUE(particles->SetConfig(config));
    world->Tick(0.5f);
    EXPECT_LE(particles->GetActiveParticleCount(), 3u);
    views.values.clear();
    world->Tick(0.5f);
    EXPECT_EQ(particles->GetActiveParticleCount(), 0u);
}

TEST(WeatherParticle, SpatialVolumesDrivePerPositionPrecipitation)
{
    WorldPtr   world(World::CreateWorld());
    const auto worldId = world->GetRuntimeId();

    WeatherSnapshot snapshot;
    snapshot.stamp               = {worldId, 1, 1, 1, 0};
    snapshot.state.rainRate      = 0.f;
    snapshot.state.wind          = {0.f, 0.f, 0.f};

    WeatherVolume rainZone;
    rainZone.id               = Uuid::Create();
    rainZone.shape            = WeatherVolumeShape::BOX;
    rainZone.worldToLocal     = Matrix4::Identity();
    rainZone.worldToLocal[3]  = {-50.f, 0.f, 0.f, 1.f};
    rainZone.halfExtents      = {10.f, 10.f, 10.f};
    rainZone.blendDistance    = 0.f;
    rainZone.priority         = 1;
    rainZone.weight           = 1.f;
    rainZone.state.rainRate   = 0.006f;
    rainZone.state.wind       = {4.f, 0.f, -2.f};
    snapshot.volumes          = {rainZone};

    const auto actorA = Uuid::Create();
    const auto actorB = Uuid::Create();
    PrecipitationComponent compA, compB;
    PrecipitationSettings  settings;
    settings.referenceRate = 0.003f;
    ASSERT_TRUE(compA.SetSettings(settings));
    ASSERT_TRUE(compB.SetSettings(settings));
    ASSERT_TRUE(PrecipitationRegistry::Get()->Attach(worldId, actorA, compA));
    ASSERT_TRUE(PrecipitationRegistry::Get()->Attach(worldId, actorB, compB));

    struct StaticSession final : IWeatherSession {
        std::shared_ptr<const WeatherSnapshot> snapshot;
        WeatherResult<uint64_t>                Enqueue(const WeatherCommand &) override
        {
            return uint64_t{1};
        }
        std::shared_ptr<const WeatherSnapshot> AcquireSnapshot() const override
        {
            return snapshot;
        }
        std::vector<WeatherCommandCompletion> DrainCompletions() override
        {
            return {};
        }
        WeatherDiagnostics GetDiagnostics() const override
        {
            return {};
        }
        WeatherStatus Save(WeatherCheckpoint &) const override
        {
            return {};
        }
        WeatherStatus Restore(const WeatherCheckpoint &) override
        {
            return {};
        }
    };
    auto session      = std::make_shared<StaticSession>();
    session->snapshot = std::make_shared<WeatherSnapshot>(snapshot);
    struct LocalProvider final : IWeatherWorldProvider {
        LocalProvider(Uuid inId, std::shared_ptr<IWeatherSession> inSession) : id(inId), session(std::move(inSession))
        {
        }
        Uuid                             id;
        std::shared_ptr<IWeatherSession> session;
        WeatherResult<std::shared_ptr<IWeatherSession>> Resolve(const Uuid &query) override
        {
            if (query != id)
                return WeatherError{WeatherErrorCode::NOT_READY, "Missing"};
            return session;
        }
    } provider(worldId, session);
    auto *service = Interface<IWeatherWorldProvider>::Get();
    service->Register(provider);

    WeatherParticleInputs                          inputs;
    std::array<particle::ParticleInputRequest, 2>  requests{
        particle::ParticleInputRequest{actorA, Uuid::Create(), {0.f, 0.f, 0.f}},
        particle::ParticleInputRequest{actorB, Uuid::Create(), {50.f, 0.f, 0.f}},
    };
    std::vector<particle::ParticleInstanceInput> output;
    std::string                                  error;
    ASSERT_TRUE(inputs.Evaluate(worldId, requests, output, error)) << error;
    ASSERT_EQ(output.size(), 2u);
    EXPECT_FLOAT_EQ(output[0].rateScale, 0.f);
    EXPECT_FLOAT_EQ(output[1].rateScale, 2.f);
    EXPECT_FLOAT_EQ(output[1].advectionVelocity.x, 4.f);
    EXPECT_FLOAT_EQ(output[1].advectionVelocity.z, -2.f);

    service->UnRegister();
    PrecipitationRegistry::Get()->Detach(worldId, actorA, compA);
    PrecipitationRegistry::Get()->Detach(worldId, actorB, compB);
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    sky::content::RegisterContentAssets(sky::SerializationContext::Get());
    auto *context = SerializationContext::Get();
    RegisterWeatherMetadata(context);
    RegisterParticleAssets(context);
    ParticleComponent::Reflect(context);
    PrecipitationComponent::Reflect(context);
    return RUN_ALL_TESTS();
}
