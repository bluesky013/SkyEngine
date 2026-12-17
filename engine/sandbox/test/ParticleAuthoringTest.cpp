#include "ReflectionTestEnvironment.h"

#include <content/editor/WorldDocument.h>
#include <core/file/FileSystem.h>
#include <editor/core/asset/AssetCookService.h>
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

#include <cmath>
#include <filesystem>
#include <string>

using namespace sky;
using namespace sky::editor;
using namespace sky::particle;

namespace {
    const auto *metadata = test::AddReflectionEnvironment([] {
        auto *context = SerializationContext::Get();
        RegisterParticleAssets(context);
        ParticleComponent::Reflect(context);
        RegisterParticleWorldConfig(context);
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

    class ParticleAuthoring : public testing::Test {
    protected:
        void SetUp() override
        {
            savedConfig = AssetBuilderManager::Get()->GetCookConfig();
            std::error_code error;
            temp = std::filesystem::temp_directory_path(error);
            ASSERT_FALSE(error);
            root = temp / ("particle-authoring-" + Uuid::Create().ToString());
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
            ASSERT_NO_FATAL_FAILURE(WriteParticleSource());
            ASSERT_NO_FATAL_FAILURE(ReopenProducts());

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
            ASSERT_EQ(Interface<IParticleViewProvider>::Get()->GetApi(), nullptr);
            ASSERT_EQ(Interface<IParticleRenderSink>::Get()->GetApi(), nullptr);
            Interface<IParticleViewProvider>::Get()->Register(views);
            Interface<IParticleRenderSink>::Get()->Register(sink);
            interfacesRegistered = true;
        }

        void TearDown() override
        {
            AssetCookService::Get()->Drain();
            AssetExecutor::Get()->WaitForAll();
            if (interfacesRegistered) {
                Interface<IParticleViewProvider>::Get()->UnRegister();
                Interface<IParticleRenderSink>::Get()->UnRegister();
            }
            if (particleRegistered)
                WorldSubSystemRegistry::Get().Unregister(Name("Particle"));
            EXPECT_TRUE(AssetManager::Get()->ResetRuntimeState());
            AssetDataBase::Get()->Reset();
            AssetDataBase::Get()->SetWorkSpaceFs({});
            AssetBuilderManager::Get()->SetCookConfig(savedConfig);
            source.Reset(nullptr);
            products.Reset(nullptr);
            if (!root.empty() && root.parent_path() == temp && root.filename().string().starts_with("particle-authoring-")) {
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

        void WriteParticleSource()
        {
            ParticleSystemDesc effect;
            auto              &emitter = effect.emitters.emplace_back();
            emitter.name               = Name("ambient_rain");
            emitter.capacity           = 1024u;
            emitter.simSpace           = ParticleSimSpace::WORLD;
            emitter.emitterUpdate      = {ParticleStageOpNode{Name("rate"), true, SpawnRateOp{MakeFloatConst(32.f)}}};
            InitAttributesOp init;
            init.lifetime = MakeFloatConst(2.f);
            init.size     = MakeFloatConst(0.1f);
            SpawnShapeBoxOp box;
            box.halfExtent = {8.f, 5.f, 8.f};
            InitVelocityLinearOp vel;
            vel.velocity          = MakeVec3Const(Vector3{0.f, -12.f, 0.f});
            emitter.particleSpawn = {
                ParticleStageOpNode{Name("init"), true, init},
                ParticleStageOpNode{Name("box"), true, box},
                ParticleStageOpNode{Name("vel"), true, vel},
            };
            emitter.solverUpdate = {ParticleStageOpNode{Name("solve"), true, SolveForcesOp{}}};
            emitter.renderers    = {ParticleRendererNode{Name("sprite"), true, SpriteRendererConfig{}}};
            std::string text, serErr;
            ASSERT_TRUE(WriteParticleSystemJson(effect, text, serErr)) << serErr;
            const std::string path = "ambient_rain.particle";
            const auto        file = source->CreateOrOpenFile(path);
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
        Views                 views;
        Sink                  sink;
        bool                  particleRegistered   = false;
        bool                  interfacesRegistered = false;
    };
} // namespace

TEST_F(ParticleAuthoring, SaveCookReloadAndCameraRelativePlayWorldFromDisk)
{
    const auto sourceInfo = AssetDataBase::Get()->RegisterAsset("ambient_rain.particle", false);
    ASSERT_TRUE(sourceInfo);
    const auto id = sourceInfo->uuid;
    EXPECT_EQ(id, effectId);
    {
        sky::particle::editor::ParticleDocument effect(id);
        ASSERT_TRUE(effect.Load()) << effect.LastError();
        ASSERT_EQ(effect.Effect().emitters.size(), 1u);
        auto edited                      = effect.Effect();
        edited.emitters.front().capacity = 512u;
        ASSERT_TRUE(effect.Apply("Adjust particle capacity", edited));
        ASSERT_TRUE(effect.Commands().Undo());
        EXPECT_EQ(effect.Effect().emitters.front().capacity, 1024u);
        ASSERT_TRUE(effect.Commands().Redo());
        ASSERT_TRUE(effect.Save()) << effect.LastError();
        ASSERT_NO_FATAL_FAILURE(CookAndInspect(id, 512u, "ambient_rain"));
        ASSERT_TRUE(effect.Commands().Undo());
        ASSERT_TRUE(effect.Save()) << effect.LastError();
        ASSERT_NO_FATAL_FAILURE(CookAndInspect(id, 1024u, "ambient_rain"));
    }

    const auto    worldPath = root / "assets" / "ambient_rain.world";
    WorldDocument document(worldPath.string(), WorldDocument::Access::LEGACY_EDITABLE);
    ASSERT_TRUE(document.Save()) << document.GetLastError();
    ASSERT_TRUE(document.Load()) << document.GetLastError();
    ASSERT_TRUE(document.SetSubSystemEnabled("Particle", true));
    auto *actor = document.GetWorld()->CreateActor("AmbientRain");
    ASSERT_TRUE(actor);
    auto *particle = actor->AddComponent<ParticleComponent>();
    ASSERT_TRUE(particle);

    ReflectedFormView form(nullptr, "Particle");
    form.Commands().Clear();
    form.Bind({particle->GetPersistentData(), GetTypeNode(particle->GetPersistentDataType()->registeredId)});
    form.Form().SetEditCommandFactory(
        [particle](const PropertyDescriptor &property, Any value) { return MakePersistentDataEditCommand(*particle, property, value); });
    form.SetOnEdited([&] { document.MarkDirty(); });
    ASSERT_NO_FATAL_FAILURE(Edit(form, "effect", Any(id)));
    ASSERT_NO_FATAL_FAILURE(Edit(form, "cameraRelative", Any(true)));
    ASSERT_NO_FATAL_FAILURE(Edit(form, "cameraOffset", Any(Vector3{0.f, 5.f, 0.f})));
    ASSERT_TRUE(document.Save());
    form.Unbind();
    form.Commands().Clear();
    ASSERT_TRUE(document.Load()) << document.GetLastError();

    for (uint32_t restart = 0u; restart < 2u; ++restart) {
        ASSERT_NO_FATAL_FAILURE(ReopenProducts());
        auto play = document.CreatePlayWorld();
        ASSERT_TRUE(play) << document.GetLastError();
        play->StartSimulation();
        for (uint32_t frame = 0u; frame < 8u; ++frame) {
            play->Tick(0.125f);
            AssetExecutor::Get()->WaitForAll();
        }
        ASSERT_TRUE(sink.frame);
        EXPECT_EQ(sink.frame->world, play->GetRuntimeId());
        ASSERT_EQ(sink.frame->cpuFrames.size(), 1u);
        const auto &emitter = sink.frame->cpuFrames.front();
        EXPECT_EQ(emitter.view, views.view.id);
        ASSERT_FALSE(emitter.states.empty());
        for (const auto &instance : emitter.states) {
            EXPECT_TRUE(std::isfinite(instance.position.y));
            EXPECT_GT(instance.position.x, 90.f);
            EXPECT_LT(instance.position.x, 110.f);
            EXPECT_GT(instance.position.z, 190.f);
            EXPECT_LT(instance.position.z, 210.f);
        }
        play->StopSimulation();
        play.Reset(nullptr);
        EXPECT_FALSE(sink.frame);
    }
}

TEST(ParticleAuthoringEditing, ParticleRateScaleTextPreservesValuesAboveOneAndHistory)
{
    ParticleComponent component;
    component.SetRateScale(2.5f);
    ReflectedFormView view(nullptr, "Particle");
    view.Commands().Clear();
    PropertyUiMetaRegistry::Get()->ForType<ParticleComponentData>().Member("rateScale", PropertyUiMeta{.rangeMin = 0.0});
    struct UiMetaScope {
        ~UiMetaScope()
        {
            PropertyUiMetaRegistry::Get()->UnregisterType(TypeInfo<ParticleComponentData>::RegisteredId());
        }
    } uiMetaScope;
    view.Bind({component.GetPersistentData(), GetTypeNode(component.GetPersistentDataType()->registeredId)});
    view.Form().SetEditCommandFactory(
        [&component](const PropertyDescriptor &property, Any value) { return MakePersistentDataEditCommand(component, property, value); });
    uint32_t edits = 0u;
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
            for (uint32_t index = 0u; index < 64u; ++index)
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
