//
// Created on 2026/11/28.
//

#include <editor/core/document/SceneDocument.h>
#include <editor/core/property/PropertyDescriptor.h>

#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/TransformComponent.h>

namespace sky::editor {
    void SceneStructureSettings::Reflect()
    {
        SerializationContext::Get()
            ->Register<SceneStructureSettings>("SceneStructureSettings")
            .Member<&SceneStructureSettings::target>("target")
            .Property(CommonPropertyKey::LABEL, Any(std::string("Target object UUID")))
            .Property(CommonPropertyKey::READONLY, Any(true))
            .Property(CommonPropertyKey::ORDER, Any(-1))
            .Member<&SceneStructureSettings::name>("name")
            .Property(CommonPropertyKey::LABEL, Any(std::string("Object name")))
            .Property(CommonPropertyKey::ORDER, Any(0))
            .Member<&SceneStructureSettings::parent>("parent")
            .Property(CommonPropertyKey::LABEL, Any(std::string("Parent UUID (empty = root)")))
            .Property(CommonPropertyKey::ORDER, Any(1));
    }
    void SceneDocument::ReleaseRetiredProjection()
    {
    }
    SceneDocument::SceneDocument(std::string path) : IWorldDocument(std::move(path))
    {
    }
    SceneDocument::~SceneDocument() = default;
    void SceneDocument::ReleasePlayWorld(const World *)
    {
    }
    std::string SceneDocument::GetReadOnlyReason() const
    {
        return "This scene is read-only";
    }
    std::vector<std::string> SceneDocument::GetLayerPaths() const
    {
        return {};
    }
    std::string SceneDocument::GetActiveEditLayer() const
    {
        return {};
    }
    bool SceneDocument::SetActiveEditLayer(const std::string &)
    {
        return false;
    }
    bool SceneDocument::AddSubLayer(const std::string &)
    {
        return false;
    }
    bool SceneDocument::RemoveSubLayer(const std::string &)
    {
        return false;
    }
    bool SceneDocument::ReorderSubLayer(const std::string &, size_t)
    {
        return false;
    }
    bool SceneDocument::SetLayerMuted(const std::string &, bool)
    {
        return false;
    }
    bool SceneDocument::IsLayerMuted(const std::string &) const
    {
        return false;
    }
    std::string SceneDocument::GetDefaultSubLayerExtension() const
    {
        return ".layer.world";
    }
    bool SceneDocument::SaveActiveLayer()
    {
        return Save();
    }
    bool SceneDocument::ReloadExternalChanges()
    {
        return false;
    }
    bool SceneDocument::InstantiatePrefab(const std::string &, const Uuid &, const std::string &)
    {
        return false;
    }
    bool SceneDocument::SaveSelectionAsPrefab(const Uuid &, const std::string &, bool)
    {
        return false;
    }
    bool SceneDocument::LoadPayload(const std::string &, bool)
    {
        return false;
    }
    bool SceneDocument::UnloadPayload(const std::string &)
    {
        return false;
    }
    bool SceneDocument::IsPayloadLoaded(const std::string &) const
    {
        return false;
    }
    std::vector<std::string> SceneDocument::CollectPayloadPrimPaths() const
    {
        return {};
    }
    SceneExportDocumentResult SceneDocument::ExportScene(const SceneExportDocumentRequest &) const
    {
        SceneExportDocumentResult result;
        result.error = "Active scene document does not support scene export";
        return result;
    }
    SceneDocument *SceneDocument::AsSceneDocument()
    {
        return this;
    }
    bool SceneDocument::IsReadOnly() const
    {
        return true;
    }
    IEditorPropertySource *SceneDocument::GetPropertySource()
    {
        return nullptr;
    }
    bool SceneDocument::AllowsStructuralEditing() const
    {
        return false;
    }
    bool SceneDocument::AllowsDirectWorldEditing() const
    {
        return false;
    }
    bool SceneDocument::AllowsWorldConfiguration() const
    {
        return false;
    }
    uint64_t SceneDocument::GetEditRevision() const
    {
        return 0;
    }
    uint64_t SceneDocument::GetProjectionGeneration() const
    {
        return 0;
    }
    bool SceneDocument::SupportsStructureCommands() const
    {
        return false;
    }
    std::vector<SceneCreationType> SceneDocument::GetCreationTypes() const
    {
        return {};
    }
    bool SceneDocument::CanStructure(const SceneStructureRequest &) const
    {
        return false;
    }
    UndoCommandPtr SceneDocument::MakeStructureCommand(const SceneStructureRequest &)
    {
        return {};
    }
    bool SceneDocument::CanComponent(const SceneComponentRequest &) const
    {
        return false;
    }
    UndoCommandPtr SceneDocument::MakeComponentCommand(const SceneComponentRequest &)
    {
        return {};
    }
    std::weak_ptr<void> SceneDocument::GetLifetime() const
    {
        return lifetime;
    }
    std::weak_ptr<void> SceneDocument::GetEditLifetime() const
    {
        return editLifetime;
    }
    void SceneDocument::InvalidateEditLifetime()
    {
        editLifetime = std::make_shared<char>();
    }
    bool SceneDocument::ReadTransform(const Uuid &entity, SceneTransformState &out) const
    {
        auto       *world     = GetWorld();
        auto       *actor     = world ? world->GetActorByUuid(entity) : nullptr;
        const auto *transform = actor ? actor->GetComponent<TransformComponent>() : nullptr;
        if (!transform) {
            return false;
        }
        const auto *parent      = transform->GetParent();
        auto *const parentActor = parent ? parent->GetActor() : nullptr;
        if (parent && (!parentActor || parentActor->GetWorld() != world || parentActor->GetComponent<TransformComponent>() != parent)) {
            return false;
        }
        SceneTransformState result;
        result.entity      = entity;
        result.incarnation = actor->GetIncarnation();
        result.parent      = parentActor ? parentActor->GetUuid() : Uuid{};
        result.local       = transform->GetLocalTransform();
        result.parentWorld = parent ? parent->GetWorldTransform() : Transform{};
        result.revision    = GetEditRevision();
        out                = result;
        return true;
    }
    bool SceneDocument::CanEditTransform(const Uuid &, SceneTransformOperation) const
    {
        return false;
    }
    UndoCommandPtr SceneDocument::MakeTransformCommand(const SceneTransformState &, const Transform &)
    {
        return {};
    }
    UndoCommandPtr SceneDocument::MakeClearTransformCommand(const SceneTransformState &)
    {
        return {};
    }
    UndoCommandPtr SceneDocument::MakeClearTransformCommand(const SceneTransformState &expected, SceneTransformOperation operation)
    {
        return operation == SceneTransformOperation::TRANSLATE ? MakeClearTransformCommand(expected) : nullptr;
    }
    bool SceneDocument::PreviewTransform(const SceneTransformState &, const Transform &)
    {
        return false;
    }
    bool SceneDocument::IsTransformPreviewCurrent(const SceneTransformState &, const Transform &) const
    {
        return false;
    }
    bool SceneDocument::CancelTransformPreview(const SceneTransformState &, const Transform &)
    {
        return false;
    }
    const WorldDesc *SceneDocument::GetDesc() const
    {
        return nullptr;
    }
    uint64_t SceneDocument::GetConfigRevision() const
    {
        return 0;
    }
    std::vector<std::string> SceneDocument::GetSubSystemNames() const
    {
        return {};
    }
    bool SceneDocument::CanEditWorldConfiguration(const std::string &) const
    {
        return AllowsWorldConfiguration() && !IsReadOnly();
    }
    bool SceneDocument::CanEditConfigProperty(const std::string &name, const PropertyDescriptor &property) const
    {
        return CanEditWorldConfiguration(name) && property.CanEdit();
    }
    bool SceneDocument::CanClearConfigOpinion(const std::string &, const PropertyDescriptor &) const
    {
        return false;
    }
    UndoCommandPtr SceneDocument::MakeClearConfigOpinionCommand(const std::string &, const PropertyDescriptor &)
    {
        return {};
    }
    UndoCommandPtr SceneDocument::MakeRemoveSubSystemCommand(const std::string &)
    {
        return {};
    }
    bool SceneDocument::SetSubSystemEnabled(const std::string &, bool)
    {
        return false;
    }
    bool SceneDocument::RemoveSubSystem(const std::string &)
    {
        return false;
    }
    bool SceneDocument::IsSubSystemEnabled(const std::string &, bool &) const
    {
        return false;
    }
    Any *SceneDocument::EnsureSubSystemConfig(const std::string &)
    {
        return nullptr;
    }
    UndoCommandPtr SceneDocument::MakeConfigEditCommand(const std::string &, const PropertyDescriptor &, Any)
    {
        return {};
    }
    UndoCommandPtr SceneDocument::MakeSubSystemEnabledCommand(const std::string &, bool)
    {
        return {};
    }
    bool SameSceneTransform(const Transform &a, const Transform &b)
    {
        const float sign          = a.rotation.Dot(b.rotation) < 0.f ? -1.f : 1.f;
        float       rotationDelta = 0.f;
        for (size_t i = 0; i < 4; ++i) {
            const float delta = a.rotation.v[i] - sign * b.rotation.v[i];
            rotationDelta += delta * delta;
        }
        return (a.translation - b.translation).Length() < 1.e-6f && (a.scale - b.scale).Length() < 1.e-6f && rotationDelta < 1.e-12f;
    }
} // namespace sky::editor
