#include <content/editor/WorldDocument.h>
#include <content/editor/WorldEditorState.h>
#include <editor/core/EditorCore.h>
#include <editor/core/extension/ComponentEditorRegistry.h>
#include <editor/core/property/PropertyEditor.h>
#include <editor/core/property/PropertyModel.h>
#include <editor/core/property/PropertyUiMetaRegistry.h>
#include <editor/core/property/ReflectedForm.h>
#include <editor/core/selection/SelectionService.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Component.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

using namespace sky;
using namespace sky::editor;

namespace {

    struct SingleSourceEditorData {
        Uuid  asset;
        float intensity = 1.f;
        bool  internal  = false;
    };

    inline constexpr std::string_view kSingleSourceEditorComponentName = "SingleSourceEditorComponent";

    class SingleSourceEditorComponent final : public ComponentAdaptor<SingleSourceEditorData> {
    public:
        COMPONENT_RUNTIME_INFO(SingleSourceEditorComponent)

        void OnDataChanged(std::string_view fieldName) override
        {
            ++changeCount;
            lastField = std::string(fieldName);
        }

        uint32_t    changeCount = 0;
        std::string lastField;
    };

    struct ProjectedViewData {
        float scaledIntensity = 100.f;
    };

    bool ValidateSingleSourceEditorData(const void *candidate, std::string &error)
    {
        const auto *data = static_cast<const SingleSourceEditorData *>(candidate);
        if (!data || data->intensity < 0.f) {
            error = "intensity must be non-negative";
            return false;
        }
        return true;
    }

    class ScaledIntensityProjection final : public IComponentPropertyProjection {
    public:
        bool Resolve(const Actor &, ComponentBase &component, PropertyObject &out) const override
        {
            auto *comp = static_cast<SingleSourceEditorComponent *>(&component);
            auto  view = std::make_shared<ProjectedViewData>();
            view->scaledIntensity = comp->GetData().intensity * 100.f;
            out.object      = view.get();
            out.type        = GetTypeNode(TypeInfo<ProjectedViewData>::RegisteredId());
            out.viewStorage = std::move(view);
            return out.type != nullptr;
        }

        EditorEditResult MakePropertyEdit(Actor &, ComponentBase &component, const PropertyDescriptor &property, const Any &value) const override
        {
            if (property.GetName() != "scaledIntensity") {
                return {};
            }
            const float *scaled = value.GetAsConst<float>();
            if (!scaled) {
                return {EditorEditState::Error, {}, "expected float"};
            }
            auto       *comp   = static_cast<SingleSourceEditorComponent *>(&component);
            const float before = comp->GetData().intensity;
            const float after  = *scaled * 0.01f;
            class ScaledCommand final : public UndoCommand {
            public:
                ScaledCommand(SingleSourceEditorComponent *c, float b, float a) : UndoCommand("Edit scaledIntensity"), comp(c), before(b), after(a)
                {
                }
                void Do() override { TryDo(); }
                void Undo() override { TryUndo(); }
                bool TryDo() override
                {
                    auto        next = comp->GetData();
                    next.intensity   = after;
                    std::string err;
                    return comp->ApplyPersistentData(&next, err, "intensity");
                }
                bool TryUndo() override
                {
                    auto        prev = comp->GetData();
                    prev.intensity   = before;
                    std::string err;
                    return comp->ApplyPersistentData(&prev, err, "intensity");
                }

            private:
                SingleSourceEditorComponent *comp;
                float                        before;
                float                        after;
            };
            return {EditorEditState::Ready, std::make_unique<ScaledCommand>(comp, before, after), {}};
        }
    };

    class ComponentEditorRegistryTestEnv final : public testing::Environment {
    public:
        void SetUp() override
        {
            auto *context = SerializationContext::Get();
            context->Register<SingleSourceEditorData>("SingleSourceEditorData")
                .Member<&SingleSourceEditorData::asset>("asset")
                .Property(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE), Any(std::string("TestAsset")))
                .Member<&SingleSourceEditorData::intensity>("intensity")
                .Member<&SingleSourceEditorData::internal>("internal");
            // Component type itself intentionally registers zero members (single-source Data reflection).
            context->Register<SingleSourceEditorComponent>(kSingleSourceEditorComponentName);
            context->Register<ProjectedViewData>("ProjectedViewData")
                .Member<&ProjectedViewData::scaledIntensity>("scaledIntensity");

            ComponentFactory::Get()->RegisterPersistentDataType<SingleSourceEditorData>(kSingleSourceEditorComponentName,
                                                                                        ValidateSingleSourceEditorData);
            ComponentFactory::Get()->RegisterComponent<SingleSourceEditorComponent>(ComponentFactory::ComponentRegistration{});
        }
    };

    const auto *gComponentEditorRegistryEnv = testing::AddGlobalTestEnvironment(new ComponentEditorRegistryTestEnv());

} // namespace

TEST(ComponentEditorRegistryTest, PropertyUiMetaOverlayControlsVisibilityOrderAndWidgetAttrs)
{
    const Uuid dataTypeId = TypeInfo<SingleSourceEditorData>::RegisteredId();
    auto      *uiMeta     = PropertyUiMetaRegistry::Get();

    SingleSourceEditorData data;
    PropertyEditorRegistry editors;
    EditorCore::RegisterDefaultPropertyEditors(editors);

    // Without UI overlay, all 3 fields are visible with default labels and ASSET_TYPE intact.
    ReflectedForm baseForm;
    baseForm.Build(PropertyObject{&data, GetTypeNode(dataTypeId)}, editors);
    ASSERT_EQ(baseForm.GetSections().size(), 1u);
    ASSERT_EQ(baseForm.GetSections()[0].fields.size(), 3u);

    // Register editor-only UI metadata overlay without touching runtime reflection.
    uiMeta->ForType<SingleSourceEditorData>()
        .Member("intensity",
                PropertyUiMeta{.label = "Light Intensity", .tooltip = "Radiant scale", .order = -10, .rangeMin = 0.0, .rangeMax = 10.0, .rangeStep = 0.25})
        .Member("asset", PropertyUiMeta{.label = "Source Asset", .order = 5})
        .Member("internal", PropertyUiMeta{.visible = false});

    ReflectedForm overlaidForm;
    overlaidForm.Build(PropertyObject{&data, GetTypeNode(dataTypeId)}, editors);
    ASSERT_EQ(overlaidForm.GetSections().size(), 1u);
    const auto &fields = overlaidForm.GetSections()[0].fields;
    ASSERT_EQ(fields.size(), 2u);
    EXPECT_EQ(fields[0].descriptor.GetName(), "intensity");
    EXPECT_EQ(fields[0].label, "Light Intensity");
    EXPECT_EQ(fields[0].control.tooltip, "Radiant scale");
    EXPECT_TRUE(fields[0].control.HasSliderRange());
    EXPECT_DOUBLE_EQ(fields[0].control.rangeMin, 0.0);
    EXPECT_DOUBLE_EQ(fields[0].control.rangeMax, 10.0);
    EXPECT_DOUBLE_EQ(fields[0].control.rangeStep, 0.25);

    EXPECT_EQ(fields[1].descriptor.GetName(), "asset");
    EXPECT_EQ(fields[1].label, "Source Asset");
    EXPECT_EQ(fields[1].control.kind, PropertyEditorKind::Asset);
    EXPECT_EQ(fields[1].control.assetType, "TestAsset");

    uiMeta->UnregisterType(dataTypeId);
    EXPECT_EQ(uiMeta->Find(dataTypeId, "intensity"), nullptr);
}

TEST(ComponentEditorRegistryTest, SingleSourceWorldEditorEditingValidatesNotifiesAndUndoes)
{
    struct ChangeObserver final : IComponentChangeEvent {
        uint32_t    count = 0;
        std::string lastField;
        void        OnComponentDataChanged(ComponentBase &, std::string_view fieldName) override
        {
            ++count;
            lastField = std::string(fieldName);
        }
    };

    const Uuid compTypeId = MakeComponentTypeId(kSingleSourceEditorComponentName);
    auto      *registry   = ComponentEditorRegistry::Get();

    bool prepareCalled = false;
    ASSERT_TRUE(registry->Register({
        .componentTypeId   = compTypeId,
        .displayName       = "Single Source Fixture",
        .menuCategory      = "Testing",
        .allowEditorAdd    = true,
        .allowEditorRemove = false,
        .prepareAdd        = [&](Actor &, ComponentBase &comp) -> EditorEditResult {
            prepareCalled = true;
            auto *typed   = static_cast<SingleSourceEditorComponent *>(&comp);
            auto  init    = typed->GetData();
            init.intensity = 2.5f;
            std::string err;
            typed->ApplyPersistentData(&init, err);
            return {};
        },
    }));

    WorldDocument document("single_source_test.world", WorldDocument::Access::LEGACY_EDITABLE);
    auto         *world = document.GetWorld();
    ASSERT_NE(world, nullptr);
    ChangeObserver observer;
    ComponentChangeEvent::Connect(world, &observer);

    auto            *actor = world->CreateActor("TestActor");
    SelectionService selection;
    WorldEditorState editorState(selection);
    editorState.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});

    EXPECT_TRUE(editorState.CanAddComponent(compTypeId));
    EXPECT_FALSE(editorState.CanRemoveComponent(compTypeId));
    ASSERT_TRUE(editorState.RequestAddComponent(compTypeId));
    editorState.Tick();

    EXPECT_TRUE(prepareCalled);
    auto *comp = actor->GetComponent<SingleSourceEditorComponent>();
    ASSERT_NE(comp, nullptr);
    EXPECT_FLOAT_EQ(comp->GetData().intensity, 2.5f);

    const auto objects = editorState.Resolve(actor->GetUuid());
    const auto found   = std::find_if(objects.begin(), objects.end(), [&](const PropertyObject &o) { return o.ownerTypeId == compTypeId; });
    ASSERT_NE(found, objects.end());
    EXPECT_EQ(found->category, kSingleSourceEditorComponentName);
    EXPECT_EQ(found->displayName, "Single Source Fixture");

    PropertyModel model(*found);
    const auto    intensityIt = std::find_if(model.GetDescriptors().begin(), model.GetDescriptors().end(),
                                             [](const PropertyDescriptor &d) { return d.GetName() == "intensity"; });
    ASSERT_NE(intensityIt, model.GetDescriptors().end());

    // Invalid value rejected before mutating component or pushing undo.
    EXPECT_EQ(editorState.MakeEditCommand(actor->GetUuid(), *intensityIt, Any(-3.f)), nullptr);
    EXPECT_FLOAT_EQ(comp->GetData().intensity, 2.5f);

    const uint32_t changesBefore = comp->changeCount;
    const uint32_t eventsBefore  = observer.count;
    auto           cmd           = editorState.MakeEditCommand(actor->GetUuid(), *intensityIt, Any(6.f));
    ASSERT_NE(cmd, nullptr);
    ASSERT_TRUE(EditorCore::GetCommandService().Execute(std::move(cmd)));
    EXPECT_FLOAT_EQ(comp->GetData().intensity, 6.f);
    EXPECT_EQ(comp->changeCount, changesBefore + 1);
    EXPECT_EQ(comp->lastField, "intensity");
    EXPECT_EQ(observer.count, eventsBefore + 1);
    EXPECT_EQ(observer.lastField, "intensity");

    ASSERT_TRUE(EditorCore::GetCommandService().Undo());
    EXPECT_FLOAT_EQ(comp->GetData().intensity, 2.5f);
    EXPECT_EQ(comp->changeCount, changesBefore + 2);
    EXPECT_EQ(observer.count, eventsBefore + 2);

    editorState.Bind(nullptr);
    ComponentChangeEvent::DisConnect(world, &observer);
    EXPECT_TRUE(registry->Unregister(compTypeId));
}

TEST(ComponentEditorRegistryTest, ProjectionAndHiddenFlagsControlInspectorResolutionAndEdit)
{
    const Uuid compTypeId = MakeComponentTypeId(kSingleSourceEditorComponentName);
    auto      *registry   = ComponentEditorRegistry::Get();

    WorldDocument document("projection_test.world", WorldDocument::Access::LEGACY_EDITABLE);
    ASSERT_NE(document.GetWorld(), nullptr);
    auto            *actor = document.GetWorld()->CreateActor("ProjActor");
    auto            *comp  = actor->AddComponent<SingleSourceEditorComponent>();
    ASSERT_NE(comp, nullptr);

    SelectionService selection;
    WorldEditorState editorState(selection);
    editorState.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});

    // Hidden component disappears from Inspector resolution.
    ASSERT_TRUE(registry->Register({.componentTypeId = compTypeId, .allowEditorAdd = false, .hiddenInInspector = true}));
    EXPECT_FALSE(editorState.CanAddComponent(compTypeId));
    const auto hiddenObjects = editorState.Resolve(actor->GetUuid());
    EXPECT_EQ(std::find_if(hiddenObjects.begin(), hiddenObjects.end(), [&](const PropertyObject &o) { return o.ownerTypeId == compTypeId; }),
              hiddenObjects.end());
    EXPECT_TRUE(registry->Unregister(compTypeId));

    // Projection exposes scaledIntensity view without adding members to SingleSourceEditorComponent.
    ASSERT_TRUE(registry->Register({
        .componentTypeId    = compTypeId,
        .displayName        = "Projected Fixture",
        .propertyProjection = std::make_shared<ScaledIntensityProjection>(),
    }));
    const auto projObjects = editorState.Resolve(actor->GetUuid());
    const auto found       = std::find_if(projObjects.begin(), projObjects.end(), [&](const PropertyObject &o) { return o.ownerTypeId == compTypeId; });
    ASSERT_NE(found, projObjects.end());
    EXPECT_EQ(found->displayName, "Projected Fixture");

    PropertyModel model(*found);
    ASSERT_EQ(model.GetDescriptors().size(), 1u);
    EXPECT_EQ(model.GetDescriptors()[0].GetName(), "scaledIntensity");
    EXPECT_FLOAT_EQ(*model.GetDescriptors()[0].GetValue().GetAsConst<float>(), 100.f);

    auto cmd = editorState.MakeEditCommand(actor->GetUuid(), model.GetDescriptors()[0], Any(450.f));
    ASSERT_NE(cmd, nullptr);
    ASSERT_TRUE(EditorCore::GetCommandService().Execute(std::move(cmd)));
    EXPECT_FLOAT_EQ(comp->GetData().intensity, 4.5f);

    ASSERT_TRUE(EditorCore::GetCommandService().Undo());
    EXPECT_FLOAT_EQ(comp->GetData().intensity, 1.f);

    editorState.Bind(nullptr);
    EXPECT_TRUE(registry->Unregister(compTypeId));
}

TEST(ComponentEditorRegistryTest, TransformBuiltinDescriptorAndEulerProjectionWorkEndToEnd)
{
    EditorCore::Init();
    const Uuid transformId = TypeInfo<TransformComponent>::RegisteredId();
    auto      *registry    = ComponentEditorRegistry::Get();

    EXPECT_FALSE(registry->AllowsEditorAdd(transformId));
    EXPECT_FALSE(registry->AllowsEditorRemove(transformId));

    WorldDocument document("transform_projection_test.world", WorldDocument::Access::LEGACY_EDITABLE);
    auto         *actor     = document.GetWorld()->CreateActor("Moved");
    auto         *transform = actor->GetComponent<TransformComponent>();
    ASSERT_NE(transform, nullptr);
    transform->SetLocalTranslation(Vector3{1.f, 2.f, 3.f});

    SelectionService selection;
    WorldEditorState editorState(selection);
    editorState.Bind(&document);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});

    EXPECT_FALSE(editorState.CanAddComponent(transformId));
    EXPECT_FALSE(editorState.CanRemoveComponent(transformId));

    const auto objects = editorState.Resolve(actor->GetUuid());
    ASSERT_EQ(objects.size(), 1u);
    EXPECT_EQ(objects[0].ownerTypeId, transformId);
    EXPECT_EQ(objects[0].category, "TransformComponent");
    EXPECT_EQ(objects[0].displayName, "TransformComponent");

    PropertyModel model(objects[0]);
    const auto    pos = std::find_if(model.GetDescriptors().begin(), model.GetDescriptors().end(),
                                     [](const PropertyDescriptor &d) { return d.GetName() == "translation"; });
    ASSERT_NE(pos, model.GetDescriptors().end());
    EXPECT_FLOAT_EQ(pos->GetValue().GetAsConst<Vector3>()->x, 1.f);

    auto cmd = editorState.MakeEditCommand(actor->GetUuid(), *pos, Any(Vector3{7.f, 8.f, 9.f}));
    ASSERT_NE(cmd, nullptr);
    ASSERT_TRUE(EditorCore::GetCommandService().Execute(std::move(cmd)));
    EXPECT_FLOAT_EQ(transform->GetLocalTranslation().x, 7.f);
    EXPECT_FLOAT_EQ(transform->GetLocalTranslation().y, 8.f);
    EXPECT_FLOAT_EQ(transform->GetLocalTranslation().z, 9.f);

    ASSERT_TRUE(EditorCore::GetCommandService().Undo());
    EXPECT_FLOAT_EQ(transform->GetLocalTranslation().x, 1.f);
    EXPECT_FLOAT_EQ(transform->GetLocalTranslation().y, 2.f);
    EXPECT_FLOAT_EQ(transform->GetLocalTranslation().z, 3.f);

    editorState.Bind(nullptr);
}
