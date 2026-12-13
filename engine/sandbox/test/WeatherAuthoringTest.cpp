//
// Created on 2026/11/13.
//
#include "ReflectionTestEnvironment.h"

#include <aurora/adaptor/components/DirectLightComponent.h>
#include <content/editor/WorldDocument.h>
#include <editor/core/extension/ComponentEditorRegistry.h>
#include <editor/widgets/ReflectedFormView.h>
#include <filesystem>
#include <weather/adaptor/CelestialLightComponent.h>
#include <weather/adaptor/EnvironmentComponent.h>
#include <weather/adaptor/EnvironmentFrameEvaluator.h>
#include <weather/assets/WeatherArchive.h>
#include <weather/world/WeatherSystem.h>

using namespace sky;
using namespace sky::editor;
using namespace sky::weather;

namespace {
    const auto *metadata = test::AddReflectionEnvironment([] {
        auto *context = SerializationContext::Get();
        RegisterWeatherMetadata(context);
        EnvironmentComponent::Reflect(context);
        CelestialLightComponent::Reflect(context);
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

    void BindComponent(ReflectedFormView &view, ComponentBase &component)
    {
        view.Bind({component.GetPersistentData(), GetTypeNode(component.GetPersistentDataType()->registeredId)});
        view.Form().SetEditCommandFactory(
            [&component](const PropertyDescriptor &property, Any value) { return MakePersistentDataEditCommand(component, property, value); });
    }

    void Edit(ReflectedFormView &view, const std::string &path, Any value)
    {
        view.Refresh();
        ASSERT_EQ(view.Form().GetSections().size(), 1u);
        auto *field = FindField(view.Form().GetSections().front().fields, path);
        ASSERT_NE(field, nullptr) << path;
        EXPECT_TRUE(view.Form().Edit(*field, std::move(value), view.Commands())) << path;
    }

    class WeatherAuthoring : public testing::Test {
        void SetUp() override
        {
            std::string error;
            ASSERT_TRUE(RegisterWeatherWorld(error)) << error;
        }
        void TearDown() override
        {
            UnregisterWeatherWorld();
        }
    };
} // namespace

TEST_F(WeatherAuthoring, ReflectedEnvironmentEditsUndoSaveReloadAndPreviewRestart)
{
    const auto    path = std::filesystem::temp_directory_path() / ("weather-authoring-" + Uuid::Create().ToString() + ".world");
    WorldDocument document(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
    auto         *actor = document.GetWorld()->CreateActor("Environment");
    ASSERT_TRUE(actor);
    auto *environment = actor->AddComponent<EnvironmentComponent>();
    ASSERT_TRUE(environment);
    const auto        id = actor->GetUuid();
    ReflectedFormView view(nullptr, "Environment");
    view.Commands().Clear();
    BindComponent(view, *environment);
    view.SetOnEdited([&] { document.MarkDirty(); });
    ASSERT_NO_FATAL_FAILURE(Edit(view, "values.physical.steps", Any(uint32_t{32})));
    ASSERT_NO_FATAL_FAILURE(Edit(view, "values.physical.ambient", Any(0.f)));
    ASSERT_NO_FATAL_FAILURE(Edit(view, "celestial.enabled", Any(true)));
    ASSERT_NO_FATAL_FAILURE(Edit(view, "values.clouds.coverage", Any(0.6f)));
    EXPECT_FLOAT_EQ(environment->GetSettings().values.clouds.coverage, 0.6f);
    ASSERT_TRUE(view.Commands().Undo());
    EXPECT_FLOAT_EQ(environment->GetSettings().values.clouds.coverage, 0.f);
    ASSERT_TRUE(view.Commands().Redo());
    EXPECT_FLOAT_EQ(environment->GetSettings().values.clouds.coverage, 0.6f);
    ASSERT_NO_FATAL_FAILURE(Edit(view, "values.fog.extinction", Any(0.0005f)));
    ASSERT_NO_FATAL_FAILURE(Edit(view, "celestial.hour", Any(17.5f)));
    EXPECT_TRUE(document.IsDirty());
    ASSERT_TRUE(document.Save());
    view.Unbind();
    view.Commands().Clear();
    ASSERT_TRUE(document.Load()) << document.GetLastError();
    auto *loadedActor = document.GetWorld()->GetActorByUuid(id);
    ASSERT_TRUE(loadedActor);
    auto *loaded = loadedActor->GetComponent<EnvironmentComponent>();
    ASSERT_TRUE(loaded);
    EXPECT_FLOAT_EQ(loaded->GetSettings().values.fog.extinction, 0.0005f);
    EXPECT_FLOAT_EQ(loaded->GetSettings().celestial.hour, 17.5f);
    for (uint32_t restart = 0; restart < 2; ++restart) {
        auto play = document.CreatePlayWorld();
        ASSERT_TRUE(play) << document.GetLastError();
        play->StartSimulation();
        const auto *settings = EnvironmentRegistry::Get()->Find(play->GetRuntimeId());
        ASSERT_TRUE(settings);
        EXPECT_FLOAT_EQ(settings->values.clouds.coverage, 0.6f);
        play->StopSimulation();
    }
    std::error_code error;
    EXPECT_TRUE(std::filesystem::remove(path, error));
}

TEST_F(WeatherAuthoring, ReflectedWeatherSubsystemRainSnowAndClockPersist)
{
    const auto        path = std::filesystem::temp_directory_path() / ("weather-config-" + Uuid::Create().ToString() + ".world");
    WorldDocument     document(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
    ReflectedFormView view(nullptr, "Weather");
    view.Commands().Clear();
    ASSERT_TRUE(view.Commands().Execute(document.MakeSubSystemEnabledCommand("Weather", true)));
    auto *config = document.EnsureSubSystemConfig("Weather");
    ASSERT_TRUE(config);
    view.Bind({config->Data(), GetTypeNode(*config)});
    view.Form().SetEditCommandFactory(
        [&](const PropertyDescriptor &property, Any value) { return document.MakeConfigEditCommand("Weather", property, std::move(value)); });
    ASSERT_NO_FATAL_FAILURE(Edit(view, "initial.rainRate", Any(0.001f)));
    ASSERT_NO_FATAL_FAILURE(Edit(view, "initial.snowRate", Any(0.0005f)));
    ASSERT_TRUE(view.Commands().Undo());
    EXPECT_FLOAT_EQ(config->GetAs<WeatherConfig>()->initial.snowRate, 0.f);
    ASSERT_TRUE(view.Commands().Redo());
    ASSERT_NO_FATAL_FAILURE(Edit(view, "paused", Any(true)));
    ASSERT_NO_FATAL_FAILURE(Edit(view, "timeScale", Any(2.0)));
    ASSERT_TRUE(document.Save());
    view.Unbind();
    view.Commands().Clear();
    ASSERT_TRUE(document.Load());
    const auto *loaded = document.EnsureSubSystemConfig("Weather")->GetAs<WeatherConfig>();
    EXPECT_FLOAT_EQ(loaded->initial.rainRate, 0.001f);
    EXPECT_FLOAT_EQ(loaded->initial.snowRate, 0.0005f);
    EXPECT_TRUE(loaded->paused);
    EXPECT_DOUBLE_EQ(loaded->timeScale, 2.0);
    auto play = document.CreatePlayWorld();
    ASSERT_TRUE(play) << document.GetLastError();
    std::error_code error;
    EXPECT_TRUE(std::filesystem::remove(path, error));
}

TEST_F(WeatherAuthoring, InvalidEnvironmentEditsPreserveLiveFrameAndHistory)
{
    WorldDocument document("");
    auto         *actor = document.GetWorld()->CreateActor("Environment");
    ASSERT_NE(actor, nullptr);
    auto *environment = actor->AddComponent<EnvironmentComponent>();
    ASSERT_NE(environment, nullptr);
    auto initial                  = environment->GetSettings();
    initial.values.physical.steps = 32;
    ASSERT_TRUE(environment->SetSettings(initial));

    ReflectedFormView view(nullptr, "Environment");
    view.Commands().Clear();
    BindComponent(view, *environment);
    uint32_t edits = 0;
    view.SetOnEdited([&] {
        ++edits;
        document.MarkDirty();
    });
    const bool                wasDirty = document.IsDirty();
    EnvironmentFrameEvaluator evaluator;
    const auto                reject = [&](uint32_t steps) {
        auto *field = FindField(view.Form().GetSections().front().fields, "values.physical.steps");
        ASSERT_NE(field, nullptr);
        EXPECT_FALSE(view.Form().Edit(*field, Any(steps), view.Commands()));
        const auto evaluated = evaluator.Evaluate(document.GetWorld()->GetRuntimeId(), 0);
        ASSERT_FALSE(evaluated.error);
        ASSERT_TRUE(evaluated.frame);
        EXPECT_EQ(evaluated.frame->values.physical.steps, environment->GetSettings().values.physical.steps);
    };
    for (uint32_t steps = 1; steps < 8; ++steps) {
        ASSERT_NO_FATAL_FAILURE(reject(steps));
        EXPECT_EQ(environment->GetSettings().values.physical.steps, 32u);
    }
    ASSERT_NO_FATAL_FAILURE(reject(97));
    ASSERT_NO_FATAL_FAILURE(reject(UINT32_MAX));
    EXPECT_EQ(environment->GetSettings().values.physical.steps, 32u);
    EXPECT_EQ(view.Commands().GetUndoCount(), 0u);
    EXPECT_EQ(view.Commands().GetRedoCount(), 0u);
    EXPECT_EQ(edits, 0u);
    EXPECT_EQ(document.IsDirty(), wasDirty);
    EXPECT_FALSE(view.Commands().CanUndo());

    auto *lightSteps = FindField(view.Form().GetSections().front().fields, "values.physical.lightSteps");
    ASSERT_NE(lightSteps, nullptr);
    ASSERT_TRUE(view.Form().Edit(*lightSteps, Any(uint32_t{8}), view.Commands()));
    EXPECT_EQ(environment->GetSettings().values.physical.steps, 32u);
    EXPECT_EQ(environment->GetSettings().values.physical.lightSteps, 8u);

    for (const uint32_t steps : {0u, 8u, 96u}) {
        ASSERT_NO_FATAL_FAILURE(Edit(view, "values.physical.steps", Any(steps)));
        EXPECT_EQ(environment->GetSettings().values.physical.steps, steps);
    }
    ASSERT_TRUE(view.Commands().Undo());
    EXPECT_EQ(environment->GetSettings().values.physical.steps, 8u);
    const auto undoCount = view.Commands().GetUndoCount();
    view.Refresh();
    ASSERT_NO_FATAL_FAILURE(reject(1));
    EXPECT_EQ(view.Commands().GetUndoCount(), undoCount);
    EXPECT_EQ(view.Commands().GetRedoCount(), 1u);
    ASSERT_TRUE(view.Commands().Redo());
    EXPECT_EQ(environment->GetSettings().values.physical.steps, 96u);
    EXPECT_EQ(edits, 4u);
}

TEST_F(WeatherAuthoring, ConflictingCelestialRoleEditPreservesValueDirtyStateAndHistory)
{
    WorldDocument document("");
    auto         *world    = document.GetWorld();
    auto         *sunActor = world->CreateActor("Sun");
    ASSERT_TRUE(sunActor);
    ASSERT_TRUE(sunActor->AddComponent<aurora::DirectLightComponent>());
    auto *sun = sunActor->AddComponent<CelestialLightComponent>();
    ASSERT_TRUE(sun);
    auto moonActor = std::make_unique<Actor>(Uuid::Create());
    ASSERT_TRUE(moonActor->AddComponent<aurora::DirectLightComponent>());
    auto *moon = moonActor->AddComponent<CelestialLightComponent>();
    ASSERT_TRUE(moon);
    ASSERT_TRUE(moon->SetMoon(true));
    ASSERT_TRUE(world->TryAttachToWorld(moonActor));

    ReflectedFormView view(nullptr, "Moon");
    view.Commands().Clear();
    BindComponent(view, *moon);
    uint32_t edits = 0;
    view.SetOnEdited([&] {
        ++edits;
        document.MarkDirty();
    });
    const bool wasDirty = document.IsDirty();
    ASSERT_EQ(view.Form().GetSections().size(), 1u);
    auto *field = FindField(view.Form().GetSections().front().fields, "moon");
    ASSERT_NE(field, nullptr);
    EXPECT_FALSE(view.Form().Edit(*field, Any(false), view.Commands()));
    EXPECT_TRUE(moon->IsMoon());
    EXPECT_FALSE(sun->IsMoon());
    EXPECT_EQ(edits, 0u);
    EXPECT_EQ(document.IsDirty(), wasDirty);
    EXPECT_EQ(view.Commands().GetUndoCount(), 0u);
    EXPECT_EQ(view.Commands().GetRedoCount(), 0u);
}

TEST_F(WeatherAuthoring, UnoccupiedCelestialRoleEditSupportsUndoAndRedo)
{
    WorldDocument document("");
    auto         *actor = document.GetWorld()->CreateActor("Celestial Light");
    ASSERT_TRUE(actor);
    ASSERT_TRUE(actor->AddComponent<aurora::DirectLightComponent>());
    auto *role = actor->AddComponent<CelestialLightComponent>();
    ASSERT_TRUE(role);

    ReflectedFormView view(nullptr, "Celestial Light");
    view.Commands().Clear();
    BindComponent(view, *role);
    uint32_t edits = 0;
    view.SetOnEdited([&] {
        ++edits;
        document.MarkDirty();
    });
    ASSERT_NO_FATAL_FAILURE(Edit(view, "moon", Any(true)));
    EXPECT_TRUE(role->IsMoon());
    EXPECT_EQ(edits, 1u);
    EXPECT_TRUE(document.IsDirty());
    ASSERT_TRUE(view.Commands().Undo());
    EXPECT_FALSE(role->IsMoon());
    EXPECT_EQ(view.Commands().GetUndoCount(), 0u);
    EXPECT_EQ(view.Commands().GetRedoCount(), 1u);
    ASSERT_TRUE(view.Commands().Redo());
    EXPECT_TRUE(role->IsMoon());
    EXPECT_EQ(view.Commands().GetUndoCount(), 1u);
    EXPECT_EQ(view.Commands().GetRedoCount(), 0u);
    view.Unbind();
    view.Commands().Clear();
}
