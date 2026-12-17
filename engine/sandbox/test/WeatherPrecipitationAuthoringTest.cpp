//
// Created on 2026/11/13.
//
#include "ReflectionTestEnvironment.h"

#include <core/file/FileSystem.h>
#include <editor/core/asset/AssetCookService.h>
#include <content/editor/WorldDocument.h>
#include <editor/core/extension/ComponentEditorRegistry.h>
#include <editor/core/property/PropertyUiMetaRegistry.h>
#include <editor/widgets/ReflectedFormView.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/interface/Interface.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/assets/ParticleReflectJson.h>
#include <particle/builder/ParticleEffectBuilder.h>
#include <particle/editor/ParticleEditor.h>
#include <particle/world/ParticleComponent.h>
#include <particle/world/ParticleSystem.h>
#include <weather/particle/PrecipitationComponent.h>
#include <weather/particle/WeatherParticleInputs.h>
#include <weather/world/WeatherSystem.h>

#include <cmath>
#include <filesystem>
#include <string>

using namespace sky;
using namespace sky::editor;
using namespace sky::particle;
using namespace sky::weather;

namespace {
    const auto *metadata = test::AddReflectionEnvironment([] {
        auto *context = SerializationContext::Get();
        RegisterParticleAssets(context);
        ParticleComponent::Reflect(context);
        RegisterParticleWorldConfig(context);
        PrecipitationComponent::Reflect(context);
        RegisterParticleBuilder();
    });

    PropertyField *FindField(std::vector<PropertyField> &fields, const std::string &path)
    {
        for (auto &field : fields) {
            if (field.path == path)
                return &field;
            if (auto *found = FindField(field.children, path))
                return found;
        }
        return nullptr;
    }

    void Edit(ReflectedFormView &view, const std::string &path, Any value)
    {
        view.Refresh();
        ASSERT_EQ(view.Form().GetSections().size(), 1u);
        auto *field = FindField(view.Form().GetSections().front().fields, path);
        ASSERT_NE(field, nullptr) << path;
        ASSERT_TRUE(view.Form().Edit(*field, std::move(value), view.Commands())) << path;
    }

    class Views final : public IParticleViewProvider {
    public:
        ParticleViewInfo view{{100, 2, 200}, true, Uuid::Create()};
        bool             GetView(const Uuid &, ParticleViewInfo &out) const override
        {
            out = view;
            return true;
        }
    };

    class Sink final : public IParticleRenderSink {
    public:
        std::shared_ptr<const ParticleRenderFrame> frame;
        void                                       Submit(std::shared_ptr<const ParticleRenderFrame> value) override
        {
            frame = std::move(value);
        }
        void RemoveWorld(const Uuid &world) override
        {
            if (frame && frame->world == world)
                frame.reset();
        }
    };

    class WeatherPrecipitationAuthoring : public testing::TestWithParam<bool> {
    protected:
        void SetUp() override
        {
            savedConfig = AssetBuilderManager::Get()->GetCookConfig();
            std::error_code error;
            temp = std::filesystem::temp_directory_path(error);
            ASSERT_FALSE(error);
            root = temp / ("weather-precipitation-" + Uuid::Create().ToString());
            std::filesystem::create_directories(root / "assets", error);
            ASSERT_FALSE(error);
            CookConfig config;
            ASSERT_TRUE(config.Parse(R"({"bundles":["common"],"platforms":{"windows":"common"},
                                        "targets":{"common":{"bundle":"common"}},"presets":{"windows":["common"]}})"));
            config.SetActivePlatform("windows");
            AssetBuilderManager::Get()->SetCookConfig(config);
            source   = new NativeFileSystem(FilePath(root / "assets"));
            products = new NativeFileSystem(FilePath(root / "products"));
            AssetDataBase::Get()->SetWorkSpaceFs(source);
            ASSERT_NO_FATAL_FAILURE(WritePrecipitationSource());
            ASSERT_NO_FATAL_FAILURE(ReopenProducts());

            std::string reason;
            weatherRegistered = RegisterWeatherWorld(reason);
            ASSERT_TRUE(weatherRegistered) << reason;
            WorldSubSystemRegistration registration;
            registration.factory = [](World &, const Any &config) -> std::unique_ptr<IWorldSubSystem> {
                auto system = std::make_unique<ParticleSystem>();
                if (const auto *value = config.GetAsConst<ParticleWorldConfig>(); value && !system->SetConfig(*value))
                    return {};
                return system;
            };
            registration.configType        = TypeInfoObj<ParticleWorldConfig>::Get()->RtInfo();
            registration.makeDefaultConfig = [] { return Any(std::in_place_type<ParticleWorldConfig>); };
            particleRegistered             = WorldSubSystemRegistry::Get().Register(Name("Particle"), std::move(registration));
            ASSERT_TRUE(particleRegistered);
            ASSERT_EQ(Interface<IParticleInputProvider>::Get()->GetApi(), nullptr);
            ASSERT_EQ(Interface<IParticleViewProvider>::Get()->GetApi(), nullptr);
            ASSERT_EQ(Interface<IParticleRenderSink>::Get()->GetApi(), nullptr);
            Interface<IParticleInputProvider>::Get()->Register(inputs);
            Interface<IParticleViewProvider>::Get()->Register(views);
            Interface<IParticleRenderSink>::Get()->Register(sink);
            interfacesRegistered = true;
        }

        void TearDown() override
        {
            AssetCookService::Get()->Drain();
            AssetExecutor::Get()->WaitForAll();
            if (interfacesRegistered) {
                Interface<IParticleInputProvider>::Get()->UnRegister();
                Interface<IParticleViewProvider>::Get()->UnRegister();
                Interface<IParticleRenderSink>::Get()->UnRegister();
            }
            if (particleRegistered)
                WorldSubSystemRegistry::Get().Unregister(Name("Particle"));
            if (weatherRegistered)
                UnregisterWeatherWorld();
            EXPECT_TRUE(AssetManager::Get()->ResetRuntimeState());
            AssetDataBase::Get()->Reset();
            AssetDataBase::Get()->SetWorkSpaceFs({});
            AssetBuilderManager::Get()->SetCookConfig(savedConfig);
            source.Reset(nullptr);
            products.Reset(nullptr);
            if (!root.empty() && root.parent_path() == temp && root.filename().string().starts_with("weather-precipitation-")) {
                std::error_code error;
                std::filesystem::remove_all(root, error);
                EXPECT_FALSE(error);
            }
        }

        void ReopenProducts()
        {
            AssetExecutor::Get()->WaitForAll();
            ASSERT_TRUE(AssetManager::Get()->ResetRuntimeState());
            AssetManager::Get()->SetSourceCatalog(AssetDataBase::Get());
            AssetManager::Get()->AddAssetProductBundle(new HashedAssetBundle(products, "common"));
        }

        void WritePrecipitationSource()
        {
            const bool         snow = GetParam();
            const std::string  name = snow ? "snow" : "rain";
            ParticleSystemDesc effect;
            auto              &emitter = effect.emitters.emplace_back();
            emitter.name               = Name(name.c_str());
            emitter.capacity           = 1024u;
            emitter.simSpace           = ParticleSimSpace::WORLD;
            emitter.emitterUpdate      = {
                ParticleStageOpNode{Name("rate"), true, SpawnRateOp{MakeFloatConst(32.f)}},
                ParticleStageOpNode{Name("ext"), true, ExternalInputOp{ParticleExternalInputMode::WORLD_PROVIDER}},
            };
            InitAttributesOp init;
            init.lifetime = MakeFloatConst(2.f);
            init.size     = MakeFloatConst(0.1f);
            InitVelocityLinearOp vel;
            vel.velocity          = MakeVec3Const(Vector3{0.f, snow ? -1.2f : -12.f, 0.f});
            emitter.particleSpawn = {
                ParticleStageOpNode{Name("init"), true, init},
                ParticleStageOpNode{Name("vel"), true, vel},
            };
            emitter.solverUpdate = {ParticleStageOpNode{Name("solve"), true, SolveForcesOp{}}};
            emitter.renderers    = {ParticleRendererNode{Name("sprite"), true, SpriteRendererConfig{}}};
            std::string text, serErr;
            ASSERT_TRUE(WriteParticleSystemJson(effect, text, serErr)) << serErr;
            const auto path = name + ".particle";
            const auto file = source->CreateOrOpenFile(path);
            ASSERT_TRUE(file);
            {
                const auto output = file->WriteAsArchive();
                ASSERT_TRUE(output && output->IsOpen());
                ASSERT_TRUE(output->SaveRaw(text.data(), text.size()));
                output->Flush();
            }
            const auto info = AssetDataBase::Get()->RegisterAsset(path, false);
            ASSERT_TRUE(info);
            effectId = info->uuid;
            AssetDataBase::Get()->Reset();
        }

        void CookAndInspect(const Uuid &id, uint32_t capacity, const std::string &name)
        {
            AssetCookService::Get()->Drain();
            AssetExecutor::Get()->WaitForAll();
            ASSERT_NO_FATAL_FAILURE(ReopenProducts());
            auto asset = AssetManager::Get()->LoadAsset<ParticleEffectAsset>(id, AssetLoadPolicy::ProductsOnly);
            ASSERT_TRUE(asset);
            AssetExecutor::Get()->WaitForAll();
            ASSERT_TRUE(asset->IsLoaded());
            ASSERT_TRUE(asset->Data().valid);
            ASSERT_EQ(asset->Data().system.emitters.size(), 1u);
            EXPECT_EQ(asset->Data().system.emitters.front().capacity, capacity);
            EXPECT_EQ(asset->Data().system.emitters.front().name, Name(name.c_str()));
        }

        std::filesystem::path root;
        std::filesystem::path temp;
        NativeFileSystemPtr   source;
        NativeFileSystemPtr   products;
        CookConfig            savedConfig;
        Uuid                  effectId;
        WeatherParticleInputs inputs;
        Views                 views;
        Sink                  sink;
        bool                  weatherRegistered    = false;
        bool                  particleRegistered   = false;
        bool                  interfacesRegistered = false;
    };
} // namespace

TEST_P(WeatherPrecipitationAuthoring, SaveCookReloadAndRestartFromDisk)
{
    const bool        snow       = GetParam();
    const std::string name       = snow ? "snow" : "rain";
    const auto        sourceInfo = AssetDataBase::Get()->RegisterAsset(name + ".particle", false);
    ASSERT_TRUE(sourceInfo);
    const auto id = sourceInfo->uuid;
    EXPECT_EQ(id, effectId);
    {
        sky::particle::editor::ParticleDocument effect(id);
        ASSERT_TRUE(effect.Load()) << effect.LastError();
        ASSERT_EQ(effect.Effect().emitters.size(), 1u);
        auto edited                      = effect.Effect();
        edited.emitters.front().capacity = 512;
        ASSERT_TRUE(effect.Apply("Adjust precipitation capacity", edited));
        ASSERT_TRUE(effect.Commands().Undo());
        EXPECT_EQ(effect.Effect().emitters.front().capacity, 1024u);
        ASSERT_TRUE(effect.Commands().Redo());
        ASSERT_TRUE(effect.Save()) << effect.LastError();
        ASSERT_NO_FATAL_FAILURE(CookAndInspect(id, 512, name));
        ASSERT_TRUE(effect.Commands().Undo());
        ASSERT_TRUE(effect.Save()) << effect.LastError();
        ASSERT_NO_FATAL_FAILURE(CookAndInspect(id, 1024, name));
    }
    sky::particle::editor::ParticleDocument reopened(id);
    ASSERT_TRUE(reopened.Load()) << reopened.LastError();
    EXPECT_EQ(reopened.Effect().emitters.front().capacity, 1024u);

    const auto    worldPath = root / "assets" / (name + ".world");
    WorldDocument document(worldPath.string(), WorldDocument::Access::LEGACY_EDITABLE);
    ASSERT_TRUE(document.Save()) << document.GetLastError();
    ASSERT_TRUE(document.Load()) << document.GetLastError();
    ASSERT_TRUE(document.SetSubSystemEnabled("Weather", true));
    ASSERT_TRUE(document.SetSubSystemEnabled("Particle", true));
    auto *config = document.EnsureSubSystemConfig("Weather");
    ASSERT_TRUE(config);
    ReflectedFormView form(nullptr, "Precipitation");
    form.Commands().Clear();
    form.Bind({config->Data(), GetTypeNode(*config)});
    form.Form().SetEditCommandFactory(
        [&](const PropertyDescriptor &property, Any value) { return document.MakeConfigEditCommand("Weather", property, std::move(value)); });
    ASSERT_NO_FATAL_FAILURE(Edit(form, snow ? "initial.snowRate" : "initial.rainRate", Any(0.003f)));
    ASSERT_NO_FATAL_FAILURE(Edit(form, "initial.wind", Any(Vector3{1.5f, 0, 0})));
    form.Unbind();
    form.Commands().Clear();
    form.Form().SetEditCommandFactory({});
    auto *actor = document.GetWorld()->CreateActor(snow ? "Snow" : "Rain");
    ASSERT_TRUE(actor);
    auto *particle = actor->AddComponent<ParticleComponent>();
    ASSERT_TRUE(particle);
    form.Bind({particle->GetPersistentData(), GetTypeNode(particle->GetPersistentDataType()->registeredId)});
    form.Form().SetEditCommandFactory(
        [particle](const PropertyDescriptor &property, Any value) { return MakePersistentDataEditCommand(*particle, property, value); });
    form.SetOnEdited([&] { document.MarkDirty(); });
    ASSERT_NO_FATAL_FAILURE(Edit(form, "effect", Any(id)));
    ASSERT_NO_FATAL_FAILURE(Edit(form, "externalInputs", Any(true)));
    ASSERT_NO_FATAL_FAILURE(Edit(form, "cameraRelative", Any(true)));
    ASSERT_NO_FATAL_FAILURE(Edit(form, "cameraOffset", Any(Vector3{0, 5, 0})));
    ASSERT_NO_FATAL_FAILURE(Edit(form, "spawnHalfExtent", Any(Vector3{8, 5, 8})));
    form.Unbind();
    form.Commands().Clear();
    auto *precipitation = actor->AddComponent<PrecipitationComponent>();
    ASSERT_TRUE(precipitation);
    form.Bind({precipitation->GetPersistentData(), GetTypeNode(precipitation->GetPersistentDataType()->registeredId)});
    form.Form().SetEditCommandFactory(
        [precipitation](const PropertyDescriptor &property, Any value) { return MakePersistentDataEditCommand(*precipitation, property, value); });
    ASSERT_NO_FATAL_FAILURE(Edit(form, "snow", Any(snow)));
    ASSERT_NO_FATAL_FAILURE(Edit(form, "referenceRate", Any(0.003f)));
    ASSERT_TRUE(document.Save());
    form.Unbind();
    form.Commands().Clear();
    ASSERT_TRUE(document.Load()) << document.GetLastError();
    for (uint32_t restart = 0; restart < 2; ++restart) {
        ASSERT_NO_FATAL_FAILURE(ReopenProducts());
        auto play = document.CreatePlayWorld();
        ASSERT_TRUE(play) << document.GetLastError();
        play->StartSimulation();
        for (uint32_t frame = 0; frame < 8; ++frame) {
            play->Tick(0.125f);
            AssetExecutor::Get()->WaitForAll();
        }
        ASSERT_TRUE(sink.frame);
        EXPECT_EQ(sink.frame->world, play->GetRuntimeId());
        ASSERT_EQ(sink.frame->cpuFrames.size(), 1u);
        const auto &emitter = sink.frame->cpuFrames.front();
        EXPECT_EQ(emitter.view, views.view.id);
        ASSERT_TRUE(emitter.inputSource.has_value());
        ASSERT_FALSE(emitter.states.empty());
        for (const auto &instance : emitter.states) {
            EXPECT_TRUE(std::isfinite(instance.position.y));
            EXPECT_GT(instance.position.x, 85.f);
            EXPECT_LT(instance.position.x, 120.f);
            EXPECT_GT(instance.position.z, 190.f);
            EXPECT_LT(instance.position.z, 210.f);
        }
        play->StopSimulation();
        play.Reset(nullptr);
        EXPECT_FALSE(sink.frame);
    }
}

TEST(WeatherPrecipitationEditing, InvalidParametersPreserveInspectorValuesAndHistory)
{
    PrecipitationComponent component;
    ReflectedFormView      view(nullptr, "Precipitation");
    view.Commands().Clear();
    view.Bind({component.GetPersistentData(), GetTypeNode(component.GetPersistentDataType()->registeredId)});
    view.Form().SetEditCommandFactory(
        [&component](const PropertyDescriptor &property, Any value) { return MakePersistentDataEditCommand(component, property, value); });
    uint32_t edits = 0;
    view.SetOnEdited([&] { ++edits; });
    const auto reject = [&](const char *path, float value) {
        view.Refresh();
        auto *field = FindField(view.Form().GetSections().front().fields, path);
        ASSERT_NE(field, nullptr);
        EXPECT_FALSE(view.Form().Edit(*field, Any(value), view.Commands()));
    };
    const auto initial = component.GetSettings();
    ASSERT_NO_FATAL_FAILURE(reject("exposure", -1.f));
    ASSERT_NO_FATAL_FAILURE(reject("referenceRate", 0.f));
    ASSERT_NO_FATAL_FAILURE(reject("windInfluence", -1.f));
    EXPECT_FLOAT_EQ(component.GetSettings().exposure, initial.exposure);
    EXPECT_FLOAT_EQ(component.GetSettings().referenceRate, initial.referenceRate);
    EXPECT_FLOAT_EQ(component.GetSettings().windInfluence, initial.windInfluence);
    EXPECT_EQ(edits, 0u);
    EXPECT_EQ(view.Commands().GetUndoCount(), 0u);
    EXPECT_EQ(view.Commands().GetRedoCount(), 0u);

    ASSERT_NO_FATAL_FAILURE(Edit(view, "exposure", Any(0.5f)));
    EXPECT_FLOAT_EQ(component.GetSettings().exposure, 0.5f);
    ASSERT_TRUE(view.Commands().Undo());
    EXPECT_FLOAT_EQ(component.GetSettings().exposure, initial.exposure);
    const auto undoCount = view.Commands().GetUndoCount();
    ASSERT_NO_FATAL_FAILURE(reject("referenceRate", 0.f));
    EXPECT_EQ(view.Commands().GetUndoCount(), undoCount);
    EXPECT_EQ(view.Commands().GetRedoCount(), 1u);
    EXPECT_EQ(edits, 1u);
    ASSERT_TRUE(view.Commands().Redo());
    EXPECT_FLOAT_EQ(component.GetSettings().exposure, 0.5f);
}

TEST(WeatherPrecipitationEditing, ParticleRateScaleTextPreservesValuesAboveOneAndHistory)
{
    ParticleComponent component;
    component.SetRateScale(2.5f);
    ReflectedFormView view(nullptr, "Particle");
    view.Commands().Clear();
    PropertyUiMetaRegistry::Get()
        ->ForType<ParticleComponentData>()
        .Member("rateScale", PropertyUiMeta{.rangeMin = 0.0});
    struct UiMetaScope {
        ~UiMetaScope()
        {
            PropertyUiMetaRegistry::Get()->UnregisterType(TypeInfo<ParticleComponentData>::RegisteredId());
        }
    } uiMetaScope;
    view.Bind({component.GetPersistentData(), GetTypeNode(component.GetPersistentDataType()->registeredId)});
    view.Form().SetEditCommandFactory(
        [&component](const PropertyDescriptor &property, Any value) { return MakePersistentDataEditCommand(component, property, value); });
    uint32_t edits = 0;
    view.SetOnEdited([&] { ++edits; });

    const auto commit = [&](const char *replacement) {
        view.Refresh();
        ASSERT_EQ(view.Form().GetSections().size(), 1u);
        auto *field = FindField(view.Form().GetSections().front().fields, "rateScale");
        ASSERT_NE(field, nullptr);
        ASSERT_TRUE(field->control.hasRangeMin);
        EXPECT_DOUBLE_EQ(field->control.rangeMin, 0.0);
        EXPECT_FALSE(field->control.hasRangeMax);
        EXPECT_FALSE(field->control.HasSliderRange());
        const auto widget = view.Widgets().FindShared(field->kind);
        ASSERT_TRUE(widget);
        const ui::UIRect   rect{0.f, 0.f, 200.f, 24.f};
        ui::UIPointerEvent pointer;
        pointer.action = ui::UIPointerAction::DOWN;
        pointer.x      = rect.right - 1.f;
        pointer.y      = (rect.top + rect.bottom) * 0.5f;
        ASSERT_TRUE(widget->OnDown(view, *field, pointer, rect));
        ASSERT_TRUE(view.HasActiveInteraction());
        ui::UIKeyEvent key;
        if (replacement != nullptr) {
            key.keyCode = 0x24;
            view.OnKeyEvent(key);
            key.keyCode = 0x2E;
            for (uint32_t index = 0; index < 64; ++index)
                view.OnKeyEvent(key);
            ui::UITextInputEvent text;
            text.text = replacement;
            EXPECT_EQ(view.OnTextInput(text), ui::UIEventResult::HANDLED);
        }
        key.keyCode = 0x0D;
        EXPECT_EQ(view.OnKeyEvent(key), ui::UIEventResult::HANDLED);
        EXPECT_FALSE(view.HasActiveInteraction());
    };

    ASSERT_NO_FATAL_FAILURE(commit(nullptr));
    EXPECT_FLOAT_EQ(component.GetRateScale(), 2.5f);
    EXPECT_EQ(edits, 0u);
    EXPECT_EQ(view.Commands().GetUndoCount(), 0u);
    EXPECT_EQ(view.Commands().GetRedoCount(), 0u);

    ASSERT_NO_FATAL_FAILURE(commit("4.25"));
    EXPECT_FLOAT_EQ(component.GetRateScale(), 4.25f);
    EXPECT_EQ(edits, 1u);
    EXPECT_EQ(view.Commands().GetUndoCount(), 1u);
    ASSERT_TRUE(view.Commands().Undo());
    EXPECT_FLOAT_EQ(component.GetRateScale(), 2.5f);
    ASSERT_NO_FATAL_FAILURE(commit(nullptr));
    EXPECT_FLOAT_EQ(component.GetRateScale(), 2.5f);
    EXPECT_EQ(edits, 1u);
    EXPECT_EQ(view.Commands().GetUndoCount(), 0u);
    EXPECT_EQ(view.Commands().GetRedoCount(), 1u);
    ASSERT_TRUE(view.Commands().Redo());
    EXPECT_FLOAT_EQ(component.GetRateScale(), 4.25f);

    ASSERT_NO_FATAL_FAILURE(commit("-0.5"));
    EXPECT_FLOAT_EQ(component.GetRateScale(), 0.f);
    EXPECT_EQ(edits, 2u);
    ASSERT_TRUE(view.Commands().Undo());
    EXPECT_FLOAT_EQ(component.GetRateScale(), 4.25f);
    ASSERT_TRUE(view.Commands().Redo());
    EXPECT_FLOAT_EQ(component.GetRateScale(), 0.f);
    view.Commands().Clear();
}

INSTANTIATE_TEST_SUITE_P(PrecipitationKinds, WeatherPrecipitationAuthoring, testing::Bool());
