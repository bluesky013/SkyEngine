#include <content/editor/WorldDocument.h>
#include <content/editor/WorldEditorState.h>
#include "ReflectionTestEnvironment.h"
#include "SceneStructureTestDocument.h"
#include <animation/assets/SkeletonAssetReflection.h>

#include <algorithm>
#include <animation/IAnimationInstanceControl.h>
#include <array>
#include <aurora/adaptor/AuroraReflection.h>
#include <aurora/adaptor/assets/AuroraAssetReflection.h>
#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/assets/SceneAssets.h>
#include <aurora/adaptor/components/EnvironmentComponent.h>
#include <aurora/adaptor/components/SkeletalMeshComponent.h>
#include <aurora/adaptor/components/StaticMeshComponent.h>
#include <aurora/editor/AuroraEditorExtension.h>
#include <core/environment/Environment.h>
#include <core/util/DynamicModule.h>
#include <editor/core/EditorCore.h>
#include <editor/core/actor/EditorActorCreation.h>
#include <editor/core/extension/EditorExtensionHost.h>
#include <editor/core/preferences/ProjectEditorSettings.h>
#include <editor/core/property/PropertyModel.h>
#include <editor/shell/ReflectedInspectorPanel.h>
#include <filesystem>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/GeneratedAssetCatalog.h>
#include <framework/interface/IModule.h>
#include <framework/interface/Interface.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/SimpleRotateComponent.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>
#include <memory>
#include <string>

using namespace sky;
using namespace sky::editor;

namespace {
    struct AuthoringAnimationData {
        Uuid skeleton;
    };
    class AuthoringAnimationComponent final : public ComponentAdaptor<AuthoringAnimationData> {
    public:
        COMPONENT_RUNTIME_INFO(AuthoringAnimationComponent)
        void SetSkeleton(const Uuid &id)
        {
            data.skeleton = id;
        }
        const Uuid &GetSkeleton() const
        {
            return data.skeleton;
        }
    };
    class FailedAttachComponent final : public ComponentBase {
    public:
        COMPONENT_RUNTIME_INFO(FailedAttachComponent)
        bool TryAttachToWorld(std::string &error) override
        {
            error = "injected attachment failure";
            return false;
        }
    };
    class RemovalDependencyComponent final : public ComponentBase {
    public:
        COMPONENT_RUNTIME_INFO(RemovalDependencyComponent)
        Uuid requiredType;

        bool CanRemoveSibling(const Uuid &type, std::string &error) const override
        {
            if (type == requiredType) {
                error = "Component is required by a sibling";
                return false;
            }
            return true;
        }
    };
    class FailedEditCommand final : public UndoCommand {
    public:
        void Do() override
        {
        }
        void Undo() override
        {
        }
        bool TryDo() override
        {
            return false;
        }
    };
    class RejectingWorldExtension final : public EditorExtension {
    public:
        explicit RejectingWorldExtension(bool executionFailure = false) : executionFailure(executionFailure)
        {
        }
        const char *GetName() const override
        {
            return "RejectingWorldExtension";
        }
        void Register() override
        {
        }
        void Unregister() override
        {
        }
        EditorEditResult MakePropertyEdit(Actor &, const PropertyDescriptor &, const Any &) override
        {
            return executionFailure ? EditorEditResult{EditorEditState::Ready, std::make_unique<FailedEditCommand>(), {}}
                                    : EditorEditResult{EditorEditState::Error, {}, "injected preparation failure"};
        }
        EditorEditResult PrepareComponentAddition(Actor &, ComponentBase &) override
        {
            return executionFailure ? EditorEditResult{EditorEditState::Ready, std::make_unique<FailedEditCommand>(), {}}
                                    : EditorEditResult{EditorEditState::Error, {}, "injected preparation failure"};
        }

    private:
        bool executionFailure;
    };
    class MalformedAnimationComponent final : public ComponentBase {
    public:
        COMPONENT_RUNTIME_INFO(MalformedAnimationComponent)
        std::string skeleton = "unchanged";
    };
    struct AuthoringAnimationControl final : IAnimationInstanceControl {
        explicit AuthoringAnimationControl(Uuid componentType = TypeInfo<AuthoringAnimationComponent>::RegisteredId()) : componentType(componentType)
        {
            WorldSubSystemRegistration registration;
            registration.factory = [](World &, const Any &) { return std::make_unique<IWorldSubSystem>(); };
            EXPECT_TRUE(WorldSubSystemRegistry::Get().Register(Name("TestAnimation"), std::move(registration)));
            Interface<IAnimationInstanceControl>::Get()->Register(*this);
        }
        ~AuthoringAnimationControl() override
        {
            WorldSubSystemRegistry::Get().Unregister(Name("TestAnimation"));
            Interface<IAnimationInstanceControl>::Get()->UnRegister();
        }
        Uuid GetComponentType() const override
        {
            return componentType;
        }
        std::string_view GetWorldSystemName() const override
        {
            return "TestAnimation";
        }
        AnimationInstanceStatus Find(const World *, const Uuid &) const override
        {
            return {};
        }
        AnimationStatus Control(const AnimationInstanceHandle &, AnimationControlOp, float) override
        {
            return {};
        }
        AnimationStatus SetParameter(const AnimationInstanceHandle &, const Uuid &, const AnimationParam &) override
        {
            return {};
        }
        Uuid componentType;
    };
    const auto *worldMetadata = sky::editor::test::AddReflectionEnvironment([] {
        DynamicModule editorLibrary("Aurora.Render.Editor");
        ASSERT_TRUE(editorLibrary.Load());
        const auto start = editorLibrary.GetAddress<IModule *(*)(Environment *)>("StartModule");
        ASSERT_TRUE(start);
        // Directly linked editor extensions must use the executable's shared registries.
        const std::unique_ptr<IModule> editorModule(start(Environment::Get()));
        ASSERT_TRUE(editorModule);
        auto *context = SerializationContext::Get();
        animation::RegisterSkeletonAssetTypes(context);
        aurora::RegisterAuroraAssetTypes(context);
        aurora::RegisterAuroraRuntimeTypes(context);
        aurora::editor::ReflectMeshCreationSettings(context);
        context->Register<AuthoringAnimationData>("AuthoringAnimationData").Member<&AuthoringAnimationData::skeleton>("skeleton");
        context->Register<AuthoringAnimationComponent>("AuthoringAnimationComponent")
            .Member<&AuthoringAnimationComponent::SetSkeleton, &AuthoringAnimationComponent::GetSkeleton>("skeleton");
        ComponentFactory::Get()->RegisterComponent<AuthoringAnimationComponent>("Test", {Name("TestAnimation")});
        context->Register<MalformedAnimationComponent>("MalformedAnimationComponent").Member<&MalformedAnimationComponent::skeleton>("skeleton");
        ComponentFactory::Get()->RegisterComponent<MalformedAnimationComponent>("Test", {Name("TestAnimation")});
        context->Register<FailedAttachComponent>("FailedAttachComponent");
        ComponentFactory::Get()->RegisterComponent<FailedAttachComponent>("Test", {Name("TestAnimation")});
        context->Register<RemovalDependencyComponent>("RemovalDependencyComponent");
        RegisterBuiltinActorCreators();
    });

    class WorldSkinDefaultsTest : public testing::Test {
    protected:
        void SetUp() override
        {
            auto *context = SerializationContext::Get();
            EditorCore::Init();
            root       = std::filesystem::temp_directory_path() / ("sky-world-skin-defaults-" + Uuid::Create().ToString());
            filesystem = new NativeFileSystem(FilePath(root));
            AssetDataBase::Get()->Reset();
            AssetDataBase::Get()->SetWorkSpaceFs(filesystem);
            extensions.Add(std::make_unique<aurora::editor::AuroraEditorExtension>());
            extensions.RegisterAll();
        }
        void TearDown() override
        {
            extensions.UnregisterAll();
            EditorCore::Shutdown();
            AssetDataBase::Get()->Reset();
            AssetDataBase::Get()->SetWorkSpaceFs({});
            filesystem.Reset(nullptr);
            std::error_code error;
            std::filesystem::remove_all(root, error);
            EXPECT_FALSE(error);
        }
        std::filesystem::path root;
        NativeFileSystemPtr   filesystem;
        EditorExtensionHost   extensions;
    };
    class RepositoryCreationTest : public WorldSkinDefaultsTest {
    protected:
        void SetUp() override
        {
            WorldSkinDefaultsTest::SetUp();
            AssetDataBase::Get()->SetEngineFs(new NativeFileSystem(FilePath(SKY_TEST_ENGINE_ROOT)));
            cube  = AssetDataBase::Get()->RegisterAsset(FilePath(aurora::scene_assets::CUBE), false);
            plane = AssetDataBase::Get()->RegisterAsset(FilePath(aurora::scene_assets::PLANE), false);
            ASSERT_TRUE(cube);
            ASSERT_TRUE(plane);
            ASSERT_TRUE(filesystem->WriteFileExclusive("default.test", std::vector<uint8_t>{1}));
            const auto owner = AssetDataBase::Get()->RegisterAsset("default.test", false);
            ASSERT_TRUE(owner);
            GeneratedAssetManifest                      generated;
            const std::vector<GeneratedAssetDescriptor> descriptors{{"material", "AuroraMaterial"}};
            ASSERT_TRUE(AssetDataBase::Get()->UpdateGeneratedProducts(owner->uuid, descriptors, {}, generated));
            material = generated.records.front().uuid;
            ProjectEditorSettings::Get()->SetReady(true);
            for (const auto &page : ProjectEditorSettings::Get()->Pages().GetPages())
                if (page.id == "aurora.creation")
                    static_cast<aurora::editor::MeshCreationSettings *>(page.object)->material = material;
        }
        void TearDown() override
        {
            WorldSkinDefaultsTest::TearDown();
            AssetDataBase::Get()->SetEngineFs({});
        }
        AssetSourcePtr cube, plane;
        Uuid           material;
    };
} // namespace

TEST_F(WorldSkinDefaultsTest, DeferredComponentCreationRestoresObjectIdentityAndBindingAcrossUndoAndReopen)
{
    auto *context = SerializationContext::Get();

    AuthoringAnimationControl control;
    WorldDocument             document((root / "components.world").string(), WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService          selection;
    WorldEditorState          editor(selection, &extensions);
    editor.Bind(&document);
    editor.Create("empty");
    auto      *actor       = document.GetWorld()->GetActors().front().get();
    const auto actorId     = actor->GetUuid();
    const auto skeletalId  = TypeInfo<aurora::SkeletalMeshComponent>::RegisteredId();
    const auto animationId = control.GetComponentType();
    EXPECT_FALSE(editor.RequestAddComponent(Uuid::Create()));
    ASSERT_TRUE(editor.RequestAddComponent(skeletalId));
    EXPECT_FALSE(actor->GetComponent(skeletalId));
    {
        ReflectedInspectorPanel inspector(nullptr, &editor, &selection, "Inspector");
        EXPECT_EQ(inspector.Form().GetSections().size(), 1u);
        editor.Tick();
        EXPECT_EQ(inspector.Form().GetSections().size(), 2u);
        auto *skeletal = actor->GetComponent<aurora::SkeletalMeshComponent>();
        ASSERT_TRUE(skeletal);
        const auto rig = Uuid::Create();
        skeletal->SetSkeletonUuid(rig);
        EXPECT_FALSE(editor.RequestAddComponent(skeletalId));
        ASSERT_TRUE(editor.RequestAddComponent(animationId));
        selection.Clear();
        editor.Tick();
        auto *animation = actor->GetComponent<AuthoringAnimationComponent>();
        ASSERT_TRUE(animation);
        EXPECT_EQ(animation->GetSkeleton(), rig);
        EXPECT_EQ(skeletal->GetPoseMode(), aurora::SkeletalPoseMode::SameActorAnimation);
        bool enabled = false;
        ASSERT_TRUE(document.IsSubSystemEnabled("TestAnimation", enabled));
        EXPECT_TRUE(enabled);
        selection.SetSelection({{SelectionType::ENTITY, actorId}});
        ASSERT_EQ(inspector.Form().GetSections().size(), 3u);
        PropertyModel model(PropertyObject{animation->GetReflectedObject(), GetTypeNode(animationId)});
        const auto    changedRig = Uuid::Create();
        auto         &commands   = EditorCore::GetCommandService();
        commands.Execute(editor.MakeEditCommand(actorId, model.GetDescriptors().front(), Any(changedRig)));
        EXPECT_EQ(animation->GetSkeleton(), changedRig);
        ASSERT_TRUE(commands.Undo());
        ASSERT_TRUE(commands.Undo());
        editor.Tick();
        EXPECT_FALSE(actor->GetComponent(animationId));
        EXPECT_EQ(inspector.Form().GetSections().size(), 2u);
        EXPECT_EQ(skeletal->GetPoseMode(), aurora::SkeletalPoseMode::ReferencePose);
        EXPECT_FALSE(document.IsSubSystemEnabled("TestAnimation", enabled));
        ASSERT_TRUE(commands.Redo());
        editor.Tick();
        EXPECT_EQ(actor->GetComponent(animationId), animation);
        ASSERT_TRUE(document.IsSubSystemEnabled("TestAnimation", enabled));
        EXPECT_TRUE(enabled);
        EXPECT_EQ(inspector.Form().GetSections().size(), 3u);
        ASSERT_TRUE(commands.Redo());
        EXPECT_EQ(animation->GetSkeleton(), changedRig);
        editor.DeleteSelection();
        ASSERT_TRUE(commands.Undo());
        EXPECT_EQ(document.GetWorld()->GetActorByUuid(actorId), actor);
        ASSERT_TRUE(document.Save());
        WorldDocument reopened((root / "components.world").string(), WorldDocument::Access::LEGACY_EDITABLE);
        ASSERT_TRUE(reopened.Load());
        auto *restored = reopened.GetWorld()->GetActorByUuid(actorId);
        ASSERT_TRUE(restored);
        EXPECT_EQ(restored->GetComponent<AuthoringAnimationComponent>()->GetSkeleton(), changedRig);
        EXPECT_EQ(restored->GetComponent<aurora::SkeletalMeshComponent>()->GetPoseMode(), aurora::SkeletalPoseMode::SameActorAnimation);
        auto play = reopened.CreatePlayWorld();
        EXPECT_NE(play->GetSubSystem(Name("TestAnimation")), nullptr);
        editor.Bind(nullptr);
    }
}

TEST_F(WorldSkinDefaultsTest, MeshSelectionIsOneUndoableExplicitBindingAndAmbiguousImportsStayUnbound)
{
    ASSERT_TRUE(filesystem->WriteFileExclusive("character.model", std::array<uint8_t, 1>{1}));
    auto      *database = AssetDataBase::Get();
    const auto source   = database->RegisterAsset("character.model", false);
    ASSERT_TRUE(source);
    const std::array<GeneratedAssetDescriptor, 4> children{
        {{"skin:a", "AuroraSkin"}, {"rig:a", "AuroraSkeleton"}, {"skin:b", "AuroraSkin"}, {"rig:b", "AuroraSkeleton"}}};
    GeneratedAssetManifest             generated;
    std::map<std::string, std::string> defaults{{"binding:a:mesh", "$source"}, {"binding:a:skin", "skin:a"}, {"binding:a:skeleton", "rig:a"}};
    ASSERT_TRUE(database->UpdateGeneratedProducts(source->uuid, children, defaults, generated));
    std::map<std::string, Uuid> ids;
    ASSERT_TRUE(database->GetGeneratedDefaults(source->uuid, ids));
    WorldDocument    document((root / "character.world").string(), WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    auto         *actor     = document.GetWorld()->CreateActor("Character");
    auto         *component = actor->AddComponent<aurora::SkeletalMeshComponent>();
    const auto    id        = actor->GetUuid();
    PropertyModel model(PropertyObject{component->GetPersistentData(), GetTypeNode(component->GetPersistentDataType()->registeredId)});
    const auto   &fields = model.GetDescriptors();
    const auto    mesh   = std::find_if(fields.begin(), fields.end(), [](const auto &field) { return field.GetName() == "mesh"; });
    ASSERT_NE(mesh, fields.end());
    auto &commands = EditorCore::GetCommandService();
    commands.Execute(editor.MakeEditCommand(id, *mesh, Any(source->uuid)));
    EXPECT_EQ(component->GetSkinUuid(), ids.at("binding:a:skin"));
    EXPECT_EQ(component->GetSkeletonUuid(), ids.at("binding:a:skeleton"));
    EXPECT_EQ(component->GetPoseMode(), aurora::SkeletalPoseMode::ReferencePose);
    ASSERT_TRUE(commands.Undo());
    EXPECT_FALSE(component->GetMeshUuid());
    EXPECT_FALSE(component->GetSkinUuid());
    EXPECT_FALSE(component->GetSkeletonUuid());
    ASSERT_TRUE(commands.Redo());
    selection.SetSelection({{SelectionType::ENTITY, id}});
    editor.DeleteSelection();
    EXPECT_FALSE(document.GetWorld()->GetActorByUuid(id));
    ASSERT_TRUE(commands.Undo());
    EXPECT_EQ(document.GetWorld()->GetActorByUuid(id)->GetComponent<aurora::SkeletalMeshComponent>(), component);
    ASSERT_TRUE(document.Save());
    WorldDocument reopened((root / "character.world").string(), WorldDocument::Access::LEGACY_EDITABLE);
    std::string   saved;
    ASSERT_TRUE(filesystem->OpenFile("character.world")->ReadString(saved));
    rapidjson::Document savedDocument;
    savedDocument.Parse(saved.c_str());
    ASSERT_TRUE(savedDocument.HasMember("assetRoots"));
    ASSERT_EQ(savedDocument["assetRoots"].Size(), 3u);
    std::map<std::string, std::string> roots;
    for (const auto &reference : savedDocument["assetRoots"].GetArray())
        roots[reference["type"].GetString()] = reference["uuid"].GetString();
    EXPECT_EQ(roots.at("AuroraMesh"), source->uuid.ToString());
    EXPECT_EQ(roots.at("AuroraSkin"), component->GetSkinUuid().ToString());
    EXPECT_EQ(roots.at("AuroraSkeleton"), component->GetSkeletonUuid().ToString());
    ASSERT_TRUE(reopened.Load());
    const auto *restored = reopened.GetWorld()->GetActorByUuid(id)->GetComponent<aurora::SkeletalMeshComponent>();
    ASSERT_TRUE(restored);
    EXPECT_EQ(restored->GetData(), component->GetData());
    const auto explicitBinding = component->GetData();
    commands.Execute(editor.MakeEditCommand(id, *mesh, Any(Uuid::Create())));
    EXPECT_EQ(component->GetSkinUuid(), explicitBinding.skin);
    EXPECT_EQ(component->GetSkeletonUuid(), explicitBinding.skeleton);
    ASSERT_TRUE(commands.Undo());
    EXPECT_EQ(component->GetData(), explicitBinding);
    commands.Clear();
    component->SetConfig({});
    defaults.insert({{"binding:b:mesh", "$source"}, {"binding:b:skin", "skin:b"}, {"binding:b:skeleton", "rig:b"}});
    ASSERT_TRUE(database->UpdateGeneratedProducts(source->uuid, children, defaults, generated));
    commands.Execute(editor.MakeEditCommand(id, *mesh, Any(source->uuid)));
    EXPECT_EQ(component->GetMeshUuid(), source->uuid);
    EXPECT_FALSE(component->GetSkinUuid());
    EXPECT_FALSE(component->GetSkeletonUuid());
    ASSERT_TRUE(commands.Undo());
    EXPECT_FALSE(component->GetMeshUuid());
    editor.Bind(nullptr);
}
TEST_F(RepositoryCreationTest, CreateEditUndoDeleteAndReopenKeepLogicalSceneData)
{
    auto            *context = SerializationContext::Get();
    const auto       path    = std::filesystem::temp_directory_path() / "sky_world_editor_scene.world";
    WorldDocument    document(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    editor.Create("cube");
    ASSERT_EQ(document.GetWorld()->GetActors().size(), 1u);
    const auto id = document.GetWorld()->GetActors().front()->GetUuid();
    ASSERT_FALSE(editor.Resolve(id).empty());
    const auto    objects = editor.Resolve(id);
    PropertyModel model(objects.front());
    const auto   &descriptors = model.GetDescriptors();
    const auto translation = std::find_if(descriptors.begin(), descriptors.end(), [](const auto &value) { return value.GetName() == "translation"; });
    ASSERT_NE(translation, descriptors.end());
    EditorCore::GetCommandService().Execute(editor.MakeEditCommand(id, *translation, Any(Vector3{1, 2, 3})));
    ASSERT_TRUE(document.Save());
    EXPECT_FALSE(document.IsDirty());
    EXPECT_EQ(document.GetWorld()->GetActorByUuid(id)->GetComponent<TransformComponent>()->GetWorldMatrix().v[12], 1);
    EXPECT_TRUE(EditorCore::GetCommandService().Undo());
    EXPECT_TRUE(document.IsDirty());
    EXPECT_EQ(document.GetWorld()->GetActorByUuid(id)->GetComponent<TransformComponent>()->GetWorldMatrix().v[12], 0);
    EXPECT_TRUE(EditorCore::GetCommandService().Redo());
    editor.DeleteSelection();
    EXPECT_TRUE(document.GetWorld()->GetActors().empty());
    EXPECT_TRUE(EditorCore::GetCommandService().Undo());
    ASSERT_TRUE(document.GetWorld()->GetActorByUuid(id));
    EXPECT_EQ(editor.Outline().size(), 1u);
    ASSERT_TRUE(document.Save());
    WorldDocument reopened(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
    ASSERT_TRUE(reopened.Load());
    auto *restored = reopened.GetWorld()->GetActorByUuid(id);
    ASSERT_TRUE(restored);
    ASSERT_TRUE(restored->GetComponent<aurora::StaticMeshComponent>());
    EXPECT_EQ(restored->GetComponent<aurora::StaticMeshComponent>()->GetMeshUuid(), cube->uuid);
    EXPECT_EQ(restored->GetComponent<aurora::StaticMeshComponent>()->GetMaterialUuid(), material);
    EXPECT_EQ(restored->GetComponent<TransformComponent>()->GetWorldMatrix().v[12], 1);
    editor.Bind(&reopened);
    EXPECT_FALSE(EditorCore::GetCommandService().CanUndo());
    EXPECT_TRUE(selection.IsEmpty());
    editor.Bind(nullptr);
    std::error_code error;
    std::filesystem::remove(path, error);
}

TEST_F(RepositoryCreationTest, ActorHierarchyAndGroupedInspectorKeepSelectionAndUndo)
{
    auto            *context = SerializationContext::Get();
    WorldDocument    document("", WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    editor.Create("cube");
    auto      *child   = document.GetWorld()->GetActors().back().get();
    const auto childId = child->GetUuid();
    editor.Create("plane");
    auto      *parent   = document.GetWorld()->GetActors().back().get();
    const auto parentId = parent->GetUuid();
    child->SetParent(parent);
    auto      *other = document.GetWorld()->CreateActor("No transform", false);
    const auto rows  = editor.Outline();
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_EQ(rows[0].id, parentId);
    EXPECT_EQ(rows[0].depth, 0u);
    EXPECT_EQ(rows[1].id, childId);
    EXPECT_EQ(rows[1].depth, 1u);
    EXPECT_EQ(rows[2].id, other->GetUuid());
    EXPECT_EQ(rows[2].depth, 0u);
    ASSERT_EQ(editor.Resolve(parentId).size(), 2u);
    EXPECT_EQ(editor.Resolve(parentId).front().ownerTypeId, TypeInfo<TransformComponent>::RegisteredId());
    EXPECT_TRUE(editor.Resolve(plane->uuid).empty());
    {
        ReflectedInspectorPanel inspector(nullptr, &editor, &selection, "Inspector");
        auto                   &sections = inspector.Form().GetSections();
        ASSERT_EQ(sections.size(), 2u);
        EXPECT_EQ(sections[0].title, "TransformComponent");
        EXPECT_EQ(sections[1].title, "StaticMeshComponent");
        auto      &fields = sections[1].fields;
        const auto cast   = std::find_if(fields.begin(), fields.end(), [](const auto &field) { return field.descriptor.GetName() == "castShadow"; });
        ASSERT_NE(cast, fields.end());
        ASSERT_TRUE(inspector.Form().Edit(*cast, Any(false), EditorCore::GetCommandService()));
        EXPECT_FALSE(parent->GetComponent<aurora::StaticMeshComponent>()->GetCastShadow());
        EXPECT_TRUE(child->GetComponent<aurora::StaticMeshComponent>()->GetCastShadow());
        ASSERT_TRUE(EditorCore::GetCommandService().Undo());
        EXPECT_TRUE(parent->GetComponent<aurora::StaticMeshComponent>()->GetCastShadow());
        selection.SetSelection({{SelectionType::ASSET, parentId}});
        editor.DeleteSelection();
        EXPECT_EQ(editor.Outline().size(), 3u);
        selection.SetSelection({{SelectionType::ENTITY, childId}});
        editor.DeleteSelection();
        EXPECT_FALSE(inspector.Form().IsValid());
        EXPECT_EQ(editor.Outline().size(), 2u);
        ASSERT_TRUE(EditorCore::GetCommandService().Undo());
        EXPECT_EQ(editor.Outline().size(), 3u);
        selection.SetSelection({{SelectionType::ENTITY, childId}});
        EXPECT_EQ(inspector.Form().GetSections().size(), 2u);
        editor.Bind(nullptr);
        EXPECT_TRUE(inspector.Form().GetSections().empty());
    }
}

TEST(WorldEditorState, EnvironmentReflectedEditUndoAndReopenPreserveInputs)
{
    auto *context = SerializationContext::Get();
    EditorCore::Init();
    EditorExtensionHost extensions;
    extensions.Add(std::make_unique<aurora::editor::AuroraEditorExtension>());
    extensions.RegisterAll();
    const auto       path = std::filesystem::temp_directory_path() / "sky_world_editor_environment.world";
    WorldDocument    document(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    editor.Create("environment");
    ASSERT_EQ(document.GetWorld()->GetActors().size(), 1u);
    auto      *actor     = document.GetWorld()->GetActors().front().get();
    const auto id        = actor->GetUuid();
    auto      *component = actor->GetComponent<aurora::EnvironmentComponent>();
    ASSERT_TRUE(component);
    PropertyModel model(PropertyObject{component->GetPersistentData(), GetTypeNode(component->GetPersistentDataType()->registeredId)});
    const auto   &descriptors = model.GetDescriptors();
    const auto    edit        = [&](const char *name, Any value) {
        const auto found = std::find_if(descriptors.begin(), descriptors.end(), [&](const auto &field) { return field.GetName() == name; });
        ASSERT_NE(found, descriptors.end());
        EditorCore::GetCommandService().Execute(editor.MakeEditCommand(id, *found, std::move(value)));
    };
    edit("exposure", Any(2.f));
    EXPECT_EQ(component->GetExposure(), 2.f);
    ASSERT_TRUE(EditorCore::GetCommandService().Undo());
    EXPECT_EQ(component->GetExposure(), 0.f);
    ASSERT_TRUE(EditorCore::GetCommandService().Redo());
    aurora::SceneTsaaSettings tsaa;
    tsaa.mode = aurora::SceneTsaaMode::TSAA;
    edit("tsaa", Any(tsaa));
    EXPECT_EQ(component->GetTsaaSettings(), tsaa);
    ASSERT_TRUE(EditorCore::GetCommandService().Undo());
    EXPECT_EQ(component->GetTsaaSettings().mode, aurora::SceneTsaaMode::NONE);
    ASSERT_TRUE(EditorCore::GetCommandService().Redo());
    const auto diffuse = Uuid::CreateWithSeed(942);
    edit("diffuseIrradiance", Any(diffuse));
    edit("intensity", Any(3.f));
    ASSERT_TRUE(document.Save());
    WorldDocument reopened(path.string(), WorldDocument::Access::LEGACY_EDITABLE);
    ASSERT_TRUE(reopened.Load());
    const auto *restored = reopened.GetWorld()->GetActorByUuid(id)->GetComponent<aurora::EnvironmentComponent>();
    ASSERT_TRUE(restored);
    EXPECT_EQ(restored->GetDiffuseIrradiance(), diffuse);
    EXPECT_EQ(restored->GetExposure(), 2.f);
    EXPECT_EQ(restored->GetIntensity(), 3.f);
    EXPECT_EQ(restored->GetTsaaSettings(), tsaa);
    EXPECT_TRUE(restored->GetHdr());
    editor.Bind(nullptr);
    extensions.UnregisterAll();
    EditorCore::Shutdown();
    std::error_code error;
    std::filesystem::remove(path, error);
}

TEST_F(WorldSkinDefaultsTest, GenericComponentDependenciesAndRegisteredCreatorsUseOneUndoStep)
{
    WorldDocument    document((root / "generic.world").string(), WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    ASSERT_TRUE(editor.Create("empty"));
    auto      *actor = document.GetWorld()->GetActors().front().get();
    const auto type  = TypeInfo<AuthoringAnimationComponent>::RegisteredId();
    EXPECT_FALSE(editor.CanAddComponent(type));
    WorldSubSystemRegistration registration;
    registration.factory = [](World &, const Any &) { return std::make_unique<IWorldSubSystem>(); };
    ASSERT_TRUE(WorldSubSystemRegistry::Get().Register(Name("TestAnimation"), std::move(registration)));
    struct Cleanup {
        ~Cleanup()
        {
            WorldSubSystemRegistry::Get().Unregister(Name("TestAnimation"));
            EditorActorCreation::Get()->UnRegisterCreation("test.generic");
        }
    } cleanup;
    ASSERT_TRUE(editor.RequestAddComponent(type));
    editor.Tick();
    ASSERT_NE(actor->GetComponent(type), nullptr);
    bool enabled = false;
    ASSERT_TRUE(document.IsSubSystemEnabled("TestAnimation", enabled));
    EXPECT_TRUE(enabled);
    auto &commands = EditorCore::GetCommandService();
    ASSERT_TRUE(commands.Undo());
    EXPECT_EQ(actor->GetComponent(type), nullptr);
    EXPECT_FALSE(document.IsSubSystemEnabled("TestAnimation", enabled));
    ASSERT_TRUE(commands.Redo());
    EXPECT_NE(actor->GetComponent(type), nullptr);
    ASSERT_TRUE(commands.Undo());
    const auto count = commands.GetUndoCount();
    ASSERT_TRUE(EditorActorCreation::Get()->RegisterCreation({"test.generic", "Generic Actor", "Test", 0, [type](Actor &candidate) {
                                                                  candidate.SetName("Registered actor");
                                                                  return candidate.AddComponent(type) != nullptr;
                                                              }}));
    ASSERT_TRUE(editor.Create("test.generic"));
    EXPECT_EQ(commands.GetUndoCount(), count + 1);
    ASSERT_EQ(document.GetWorld()->GetActors().size(), 2u);
    ASSERT_TRUE(document.IsSubSystemEnabled("TestAnimation", enabled));
    EXPECT_TRUE(enabled);
    ASSERT_TRUE(EditorActorCreation::Get()->UnRegisterCreation("test.generic"));
    EXPECT_FALSE(editor.Create("test.generic"));
    ASSERT_TRUE(commands.Undo());
    EXPECT_EQ(document.GetWorld()->GetActors().size(), 1u);
    EXPECT_FALSE(document.IsSubSystemEnabled("TestAnimation", enabled));
    ASSERT_TRUE(commands.Redo());
    EXPECT_EQ(document.GetWorld()->GetActors().size(), 2u);
    EXPECT_TRUE(document.CreatePlayWorld());
    editor.Bind(nullptr);
}

TEST_F(RepositoryCreationTest, RepositoryDefaultMaterialUsesTheAuthoredCodec)
{
    const auto source = AssetDataBase::Get()->RegisterAsset(FilePath(aurora::scene_assets::LIT), false);
    ASSERT_TRUE(source);
    const auto file = AssetDataBase::Get()->OpenFile(source);
    ASSERT_TRUE(file);
    const auto input = file->ReadAsArchive();
    ASSERT_TRUE(input);
    JsonInputArchive          archive(*input);
    aurora::MaterialAssetData material;
    archive.LoadValueObject(material);
    std::string error;
    ASSERT_TRUE(aurora::ValidateMaterialAssetData(material, error)) << error;
    ASSERT_EQ(material.techniques.size(), 3u);
    EXPECT_EQ(material.techniques[0].program.vertex.relativePath, "aurora/materials/Lit.slang");
    EXPECT_EQ(material.techniques[1].tag, "shadow");
    EXPECT_EQ(material.techniques[2].tag, "motion");
    EXPECT_EQ(material.properties.size(), 2u);
}

TEST_F(RepositoryCreationTest, MissingRepositoryMeshDoesNotCreateAnEmptyActor)
{
    AssetDataBase::Get()->Reset();
    WorldDocument    document("", WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    EXPECT_FALSE(editor.Create("cube"));
    EXPECT_TRUE(document.GetWorld()->GetActors().empty());
    EXPECT_FALSE(EditorCore::GetCommandService().CanUndo());
    editor.Bind(nullptr);
}

TEST_F(RepositoryCreationTest, ProjectSourceCollisionDoesNotReplaceEngineCreationMesh)
{
    ASSERT_TRUE(filesystem->WriteFileExclusive(FilePath(aurora::scene_assets::CUBE), std::vector<uint8_t>{9}));
    const auto projectCube = AssetDataBase::Get()->RegisterAsset("workspace", FilePath(aurora::scene_assets::CUBE), false);
    ASSERT_TRUE(projectCube);
    ASSERT_NE(projectCube->uuid, cube->uuid);
    ASSERT_EQ(AssetDataBase::Get()->FindAsset(FilePath(aurora::scene_assets::CUBE))->uuid, projectCube->uuid);
    WorldDocument    document("", WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    ASSERT_TRUE(editor.Create("cube"));
    const auto *mesh = document.GetWorld()->GetActors().back()->GetComponent<aurora::StaticMeshComponent>();
    ASSERT_TRUE(mesh);
    EXPECT_EQ(mesh->GetMeshUuid(), cube->uuid);
    EXPECT_EQ(mesh->GetMaterialUuid(), material);
    editor.Bind(nullptr);
}

TEST_F(WorldSkinDefaultsTest, FailedDomainExecutionAndAttachmentRestoreDependenciesAndHistory)
{
    AuthoringAnimationControl control;
    WorldDocument             document("", WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService          selection;
    WorldEditorState          editor(selection, &extensions);
    editor.Bind(&document);
    ASSERT_TRUE(editor.Create("empty"));
    auto      *actor    = document.GetWorld()->GetActors().front().get();
    auto      &commands = EditorCore::GetCommandService();
    const auto before   = commands.GetUndoCount();
    document.ClearDirty();
    ASSERT_TRUE(editor.RequestAddComponent(TypeInfo<FailedAttachComponent>::RegisteredId()));
    editor.Tick();
    EXPECT_FALSE(actor->GetComponent<FailedAttachComponent>());
    bool enabled = false;
    EXPECT_FALSE(document.IsSubSystemEnabled("TestAnimation", enabled));
    EXPECT_EQ(commands.GetUndoCount(), before);
    EXPECT_FALSE(document.IsDirty());
    extensions.Add(std::make_unique<RejectingWorldExtension>(true));
    ASSERT_TRUE(editor.RequestAddComponent(control.GetComponentType()));
    editor.Tick();
    EXPECT_FALSE(actor->GetComponent(control.GetComponentType()));
    EXPECT_FALSE(document.IsSubSystemEnabled("TestAnimation", enabled));
    EXPECT_EQ(commands.GetUndoCount(), before);
    EXPECT_FALSE(document.IsDirty());
    editor.Bind(nullptr);
}

TEST_F(WorldSkinDefaultsTest, FailedPreparationAndConflictingOwnersDoNotFallbackToPropertyWrite)
{
    WorldDocument    document("", WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    auto         *actor    = document.GetWorld()->CreateActor("Skeletal");
    auto         *skeletal = actor->AddComponent<aurora::SkeletalMeshComponent>();
    PropertyModel model(PropertyObject{skeletal->GetPersistentData(), GetTypeNode(skeletal->GetPersistentDataType()->registeredId)});
    const auto   &fields = model.GetDescriptors();
    const auto    mesh   = std::ranges::find_if(fields, [](const auto &field) { return field.GetName() == "mesh"; });
    ASSERT_NE(mesh, fields.end());
    auto      &commands = EditorCore::GetCommandService();
    const auto before   = commands.GetUndoCount();
    extensions.Add(std::make_unique<RejectingWorldExtension>(true));
    EXPECT_FALSE(editor.MakeEditCommand(actor->GetUuid(), *mesh, Any(Uuid::Create())));
    EXPECT_FALSE(skeletal->GetMeshUuid());
    EXPECT_EQ(commands.GetUndoCount(), before);
    extensions.UnregisterAll();
    EditorExtensionHost rejected;
    rejected.Add(std::make_unique<RejectingWorldExtension>());
    rejected.RegisterAll();
    WorldEditorState rejectingEditor(selection, &rejected);
    rejectingEditor.Bind(&document);
    EXPECT_FALSE(rejectingEditor.MakeEditCommand(actor->GetUuid(), *mesh, Any(Uuid::Create())));
    EXPECT_FALSE(skeletal->GetMeshUuid());
    rejectingEditor.Bind(nullptr);
    editor.Bind(nullptr);
}

TEST_F(WorldSkinDefaultsTest, UnregisteredExtensionLeavesGenericEditingAndCommandsRejectMissingActors)
{
    WorldDocument    document("", WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    auto         *actor    = document.GetWorld()->CreateActor("Skeletal");
    auto         *skeletal = actor->AddComponent<aurora::SkeletalMeshComponent>();
    const auto    id       = actor->GetUuid();
    PropertyModel model(PropertyObject{skeletal->GetPersistentData(), GetTypeNode(skeletal->GetPersistentDataType()->registeredId)});
    const auto   &fields = model.GetDescriptors();
    const auto    mesh   = std::ranges::find_if(fields, [](const auto &field) { return field.GetName() == "mesh"; });
    ASSERT_NE(mesh, fields.end());
    auto prepared = extensions.MakePropertyEdit(*actor, *mesh, Any(Uuid::Create()));
    ASSERT_EQ(prepared.state, EditorEditState::Ready);
    extensions.UnregisterAll();
    for (const char *creator : {"cube", "plane", "point-light", "directional-light", "camera", "environment"})
        EXPECT_FALSE(EditorActorCreation::Get()->Find(creator));
    EXPECT_TRUE(EditorActorCreation::Get()->Find("empty"));
    const auto generic = Uuid::Create();
    ASSERT_TRUE(EditorCore::GetCommandService().Execute(editor.MakeEditCommand(id, *mesh, Any(generic))));
    EXPECT_EQ(skeletal->GetMeshUuid(), generic);
    ASSERT_TRUE(EditorCore::GetCommandService().Undo());
    EXPECT_FALSE(skeletal->GetMeshUuid());
    EditorCore::GetCommandService().Clear();
    auto detached = document.GetWorld()->DetachFromWorld(actor);
    detached.reset();
    EXPECT_FALSE(prepared.command->TryDo());
    EXPECT_FALSE(prepared.command->TryUndo());
    editor.Bind(nullptr);
}

TEST_F(RepositoryCreationTest, AuroraExtensionOwnsLightCameraAndEnvironmentCreators)
{
    WorldDocument    document("", WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    for (const char *creator : {"point-light", "directional-light", "camera", "environment"}) {
        ASSERT_TRUE(editor.Create(creator));
        ASSERT_EQ(document.GetWorld()->GetActors().size(), 1u);
        EXPECT_EQ(document.GetWorld()->GetActors().front()->GetComponents().size(), 2u);
        ASSERT_TRUE(EditorCore::GetCommandService().Undo());
        EXPECT_TRUE(document.GetWorld()->GetActors().empty());
        ASSERT_TRUE(EditorCore::GetCommandService().Redo());
        EXPECT_EQ(document.GetWorld()->GetActors().size(), 1u);
        ASSERT_TRUE(EditorCore::GetCommandService().Undo());
    }
    editor.Bind(nullptr);
}

TEST_F(WorldSkinDefaultsTest, AnimationSkeletonFieldMustHaveUuidTypeBeforePreparingDetachedComponent)
{
    AuthoringAnimationControl control(TypeInfo<MalformedAnimationComponent>::RegisteredId());
    WorldDocument             document("", WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService          selection;
    WorldEditorState          editor(selection, &extensions);
    editor.Bind(&document);
    auto *actor    = document.GetWorld()->CreateActor("Skeletal");
    auto *skeletal = actor->AddComponent<aurora::SkeletalMeshComponent>();
    skeletal->SetSkeletonUuid(Uuid::Create());
    MalformedAnimationComponent detached;
    const auto                  prepared = extensions.PrepareComponentAddition(*actor, detached);
    EXPECT_EQ(prepared.state, EditorEditState::Error);
    EXPECT_EQ(detached.skeleton, "unchanged");
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    const auto before = EditorCore::GetCommandService().GetUndoCount();
    ASSERT_TRUE(editor.RequestAddComponent(control.GetComponentType()));
    editor.Tick();
    EXPECT_FALSE(actor->GetComponent(control.GetComponentType()));
    EXPECT_EQ(skeletal->GetPoseMode(), aurora::SkeletalPoseMode::ReferencePose);
    EXPECT_EQ(EditorCore::GetCommandService().GetUndoCount(), before);
    bool enabled = false;
    EXPECT_FALSE(document.IsSubSystemEnabled("TestAnimation", enabled));
    editor.Bind(nullptr);
}

TEST_F(WorldSkinDefaultsTest, HeldPropertyCommandsRejectReboundDocumentsAndReplacementComponents)
{
    WorldDocument first((root / "first.world").string(), WorldDocument::Access::LEGACY_EDITABLE),
        second((root / "second.world").string(), WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection);
    editor.Bind(&first);
    auto         *actor     = first.GetWorld()->CreateActor(Uuid::Create());
    auto         *transform = actor->GetComponent<TransformComponent>();
    PropertyModel model(transform->GetReflectedObject(), GetTypeNode(transform->GetTypeId()));
    const auto    field = std::ranges::find_if(model.GetDescriptors(), [](const auto &value) { return value.GetName() == "translation"; });
    ASSERT_NE(field, model.GetDescriptors().end());
    auto edit = editor.MakeEditCommand(actor->GetUuid(), *field, Any(Vector3{4, 5, 6}));
    ASSERT_TRUE(edit);
    editor.Bind(&second);
    first.ClearDirty();
    second.ClearDirty();
    EXPECT_FALSE(edit->TryDo());
    EXPECT_FALSE(edit->TryUndo());
    EXPECT_FALSE(first.IsDirty());
    EXPECT_FALSE(second.IsDirty());
    EXPECT_FLOAT_EQ(transform->GetWorldMatrix().v[12], 0.f);
    editor.Bind(&first);
    edit = editor.MakeEditCommand(actor->GetUuid(), *field, Any(Vector3{4, 5, 6}));
    ASSERT_TRUE(edit);
    const auto incarnation = transform->GetIncarnation();
    actor->RemoveComponent<TransformComponent>();
    auto *replacement = actor->AddComponent<TransformComponent>();
    ASSERT_NE(replacement->GetIncarnation(), incarnation);
    EXPECT_FALSE(edit->TryDo());
    EXPECT_FLOAT_EQ(replacement->GetWorldMatrix().v[12], 0.f);
    EXPECT_FALSE(first.IsDirty());
}

TEST_F(WorldSkinDefaultsTest, HeldCommandsRejectDestroyedDocumentsAndActorsWithReusedUuid)
{
    auto             document = std::make_unique<WorldDocument>((root / "document.world").string(), WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection);
    editor.Bind(document.get());
    auto         *actor     = document->GetWorld()->CreateActor(Uuid::Create());
    const auto    id        = actor->GetUuid();
    auto         *transform = actor->GetComponent<TransformComponent>();
    PropertyModel model(transform->GetReflectedObject(), GetTypeNode(transform->GetTypeId()));
    const auto    field = std::ranges::find_if(model.GetDescriptors(), [](const auto &value) { return value.GetName() == "translation"; });
    ASSERT_NE(field, model.GetDescriptors().end());
    auto edit = editor.MakeEditCommand(id, *field, Any(Vector3{4, 5, 6}));
    ASSERT_TRUE(edit);
    auto detached = document->GetWorld()->DetachFromWorld(actor);
    ASSERT_TRUE(document->GetWorld()->CreateActor(id));
    EXPECT_FALSE(edit->TryDo());
    EXPECT_FALSE(document->IsDirty());
    document.reset();
    EXPECT_FALSE(edit->TryUndo());
    editor.Tick();
    EXPECT_TRUE(editor.Outline().empty());
}

TEST_F(RepositoryCreationTest, CreationUndoCannotDetachAnActorWithReusedUuid)
{
    WorldDocument    document((root / "scene.world").string(), WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    ASSERT_TRUE(editor.Create("cube"));
    auto      *original    = document.GetWorld()->GetActors().front().get();
    const auto id          = original->GetUuid();
    auto       detached    = document.GetWorld()->DetachFromWorld(original);
    auto      *replacement = document.GetWorld()->CreateActor(id);
    ASSERT_TRUE(replacement);
    document.ClearDirty();
    EXPECT_FALSE(EditorCore::GetCommandService().Undo());
    EXPECT_EQ(document.GetWorld()->GetActorByUuid(id), replacement);
    EXPECT_FALSE(document.IsDirty());
}

TEST_F(WorldSkinDefaultsTest, ComponentUndoRejectsReplacementComponentAndRelatedSkeletalTarget)
{
    AuthoringAnimationControl control;
    WorldDocument             document((root / "replacement-component.world").string(), WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService          selection;
    WorldEditorState          editor(selection, &extensions);
    editor.Bind(&document);
    editor.Create("empty");
    auto      *actor = document.GetWorld()->GetActors().front().get();
    const auto type  = TypeInfo<aurora::SkeletalMeshComponent>::RegisteredId();
    ASSERT_TRUE(editor.RequestAddComponent(type));
    editor.Tick();
    auto  old         = actor->DetachComponent(type);
    auto *replacement = actor->AddComponent<aurora::SkeletalMeshComponent>();
    document.ClearDirty();
    EXPECT_FALSE(EditorCore::GetCommandService().Undo());
    EXPECT_EQ(actor->GetComponent(type), replacement);
    EXPECT_FALSE(document.IsDirty());

    EditorCore::GetCommandService().Clear();
    ASSERT_TRUE(editor.RequestAddComponent(control.GetComponentType()));
    editor.Tick();
    auto *animation = actor->GetComponent(control.GetComponentType());
    ASSERT_NE(animation, nullptr);
    auto previous = actor->DetachComponent(type);
    replacement   = actor->AddComponent<aurora::SkeletalMeshComponent>();
    document.ClearDirty();
    EXPECT_FALSE(EditorCore::GetCommandService().Undo());
    EXPECT_EQ(actor->GetComponent(type), replacement);
    EXPECT_EQ(actor->GetComponent(control.GetComponentType()), animation);
    EXPECT_FALSE(document.IsDirty());
    editor.Bind(nullptr);
}

TEST_F(WorldSkinDefaultsTest, ComponentUndoRejectsSiblingDependencyAndPreservesHistory)
{
    WorldDocument    document((root / "component-dependency.world").string(), WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    auto *actor = document.GetWorld()->CreateActor("Dependent");
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    const auto type = TypeInfo<aurora::SkeletalMeshComponent>::RegisteredId();
    ASSERT_TRUE(editor.RequestAddComponent(type));
    editor.Tick();
    auto *component = actor->GetComponent(type);
    ASSERT_TRUE(component);
    const auto incarnation = component->GetIncarnation();
    auto      *dependent   = actor->AddComponent<RemovalDependencyComponent>();
    ASSERT_TRUE(dependent);
    dependent->requiredType = type;
    auto      &commands     = EditorCore::GetCommandService();
    const auto undoCount    = commands.GetUndoCount();
    ASSERT_GT(undoCount, 0u);
    const auto redoCount = commands.GetRedoCount();
    document.ClearDirty();

    EXPECT_FALSE(commands.Undo());
    EXPECT_EQ(actor->GetComponent(type), component);
    EXPECT_EQ(actor->GetComponent<RemovalDependencyComponent>(), dependent);
    EXPECT_EQ(actor->GetLastError(), "Component is required by a sibling");
    EXPECT_FALSE(document.IsDirty());
    EXPECT_EQ(commands.GetUndoCount(), undoCount);
    EXPECT_EQ(commands.GetRedoCount(), redoCount);

    ASSERT_TRUE(actor->RemoveComponent<RemovalDependencyComponent>());
    ASSERT_TRUE(commands.Undo());
    EXPECT_FALSE(actor->GetComponent(type));
    EXPECT_TRUE(document.IsDirty());
    EXPECT_EQ(commands.GetUndoCount(), undoCount - 1);
    EXPECT_EQ(commands.GetRedoCount(), redoCount + 1);
    document.ClearDirty();
    ASSERT_TRUE(commands.Redo());
    ASSERT_EQ(actor->GetComponent(type), component);
    EXPECT_EQ(actor->GetComponent(type)->GetIncarnation(), incarnation);
    EXPECT_TRUE(document.IsDirty());
    EXPECT_EQ(commands.GetUndoCount(), undoCount);
    EXPECT_EQ(commands.GetRedoCount(), redoCount);
    editor.Bind(nullptr);
}

TEST(WorldEditorStateTest, SourceStructureRequestsAreDeferredAndProjectionRebindPreservesHistory)
{
    sky::editor::test::StructureDocument document;
    SelectionService                     selection;
    WorldEditorState                     editor(selection);
    auto                                &commands = EditorCore::GetCommandService();
    editor.Bind(&document);
    std::vector<SceneStructureRequest> pending;
    editor.SetStructureDispatcher([&](const SceneStructureRequest &request) {
        pending.push_back(request);
        return true;
    });
    WorldPtr original = document.GetWorld();
    ASSERT_TRUE(editor.Create("source-empty"));
    ASSERT_EQ(pending.size(), 1u);
    EXPECT_EQ(document.made, 0);
    EXPECT_TRUE(original->GetActors().empty());
    const auto created = pending.front().createdEntity;
    ASSERT_TRUE(created);
    ASSERT_TRUE(editor.ExecuteStructure(pending.front()));
    EXPECT_NE(document.GetWorld(), original.Get());
    EXPECT_TRUE(original->GetActors().empty());
    EXPECT_EQ(commands.GetUndoCount(), 1u);
    ASSERT_EQ(selection.GetSelection().size(), 1u);
    EXPECT_EQ(selection.GetSelection().front().id, created);
    EXPECT_FALSE(editor.CanAddComponent(TypeInfo<FailedAttachComponent>::RegisteredId()));
    EXPECT_FALSE(editor.RequestAddComponent(TypeInfo<FailedAttachComponent>::RegisteredId()));
    EXPECT_FALSE(editor.ExecuteStructure(pending.front()));
    EXPECT_EQ(commands.GetUndoCount(), 1u);
    pending.clear();
    editor.DeleteSelection();
    ASSERT_EQ(pending.size(), 1u);
    EXPECT_NE(document.GetWorld()->GetActorByUuid(created), nullptr);
    ASSERT_TRUE(editor.ExecuteStructure(pending.front()));
    EXPECT_EQ(document.GetWorld()->GetActorByUuid(created), nullptr);
    EXPECT_TRUE(selection.IsEmpty());
    EXPECT_EQ(commands.GetUndoCount(), 2u);
    ASSERT_TRUE(commands.Undo());
    editor.Bind(&document);
    EXPECT_NE(document.GetWorld()->GetActorByUuid(created), nullptr);
    EXPECT_EQ(commands.GetUndoCount(), 1u);
    EXPECT_EQ(commands.GetRedoCount(), 1u);
    ASSERT_TRUE(commands.Redo());
    editor.Bind(&document);
    EXPECT_EQ(document.GetWorld()->GetActorByUuid(created), nullptr);
    EXPECT_EQ(commands.GetUndoCount(), 2u);
    editor.Bind(nullptr);
    EXPECT_EQ(commands.GetUndoCount(), 0u);
}

TEST_F(WorldSkinDefaultsTest, LegacyComponentAdditionDoesNotRequireAnActorTransform)
{
    WorldDocument    document((root / "component-without-transform.world").string(), WorldDocument::Access::LEGACY_EDITABLE);
    SelectionService selection;
    WorldEditorState editor(selection, &extensions);
    editor.Bind(&document);
    auto *actor = document.GetWorld()->CreateActor("No transform", false);
    ASSERT_NE(actor, nullptr);
    ASSERT_EQ(actor->GetComponent<TransformComponent>(), nullptr);
    selection.SetSelection({{SelectionType::ENTITY, actor->GetUuid()}});
    const auto type = TypeInfo<SimpleRotateComponent>::RegisteredId();
    ASSERT_TRUE(editor.CanAddComponent(type));
    ASSERT_TRUE(editor.RequestAddComponent(type));
    EXPECT_EQ(actor->GetComponent(type), nullptr);
    editor.Tick();
    EXPECT_NE(actor->GetComponent(type), nullptr);
    EXPECT_EQ(actor->GetComponent<TransformComponent>(), nullptr);
    ASSERT_TRUE(EditorCore::GetCommandService().Undo());
    EXPECT_EQ(actor->GetComponent(type), nullptr);
}
