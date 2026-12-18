#pragma once

#include <editor/core/document/SceneDocument.h>
#include <editor/core/property/EditorPropertySource.h>

#include <memory>
#include <string>
#include <vector>

namespace sky::scene {
    enum class SceneLoadPolicy : uint32_t;
    class SceneStage;
}

namespace sky::editor {
    class PreparedSceneDocument;
    struct SceneDocumentCreateRequest;
    struct SceneDocumentOpenContext;

    // Native OpenUSD-inspired layered scene document backed by sky::scene::SceneStage (zero OpenUSD SDK dependency).
    class LayeredSceneDocument final : public SceneDocument, public IEditorPropertySource {
    public:
        explicit LayeredSceneDocument(const SceneDocumentOpenContext &context);
        ~LayeredSceneDocument() override;

        static std::shared_ptr<PreparedSceneDocument>
        Prepare(const SceneDocumentCreateRequest &request, std::vector<std::string> &report, std::string &error);

        const scene::SceneStage *GetStage() const;

        bool        Load() override;
        bool        LoadWithPolicy(scene::SceneLoadPolicy policy);
        bool        Save() override;
        bool        IsReadOnly() const override;
        std::string GetReadOnlyReason() const override;

        std::vector<std::string> GetLayerPaths() const override;
        std::string              GetActiveEditLayer() const override;
        bool                     SetActiveEditLayer(const std::string &layerPath) override;
        bool                     AddSubLayer(const std::string &relativePath) override;
        bool                     RemoveSubLayer(const std::string &relativePath) override;
        bool                     ReorderSubLayer(const std::string &relativePath, size_t newIndex) override;
        bool                     SetLayerMuted(const std::string &layerPathOrRel, bool muted) override;
        bool                     IsLayerMuted(const std::string &layerPathOrRel) const override;
        std::string              GetDefaultSubLayerExtension() const override;
        bool                     SaveActiveLayer() override;
        bool                     ReloadExternalChanges() override;
        bool                     InstantiatePrefab(const std::string &relativePrefabPath,
                                                   const Uuid        &parentEntity = {},
                                                   const std::string &name         = {}) override;
        bool                     SaveSelectionAsPrefab(const Uuid        &entity,
                                                       const std::string &prefabAbsolutePath,
                                                       bool               replaceWithReference = false) override;
        bool                     LoadPayload(const std::string &primPath, bool recursive = true) override;
        bool                     UnloadPayload(const std::string &primPath) override;
        bool                     IsPayloadLoaded(const std::string &primPath) const override;
        std::vector<std::string> CollectPayloadPrimPaths() const override;
        SceneExportDocumentResult ExportScene(const SceneExportDocumentRequest &request) const override;

        World                 *GetWorld() const override;
        WorldPtr               CreatePlayWorld() override;
        const std::string     &GetLastError() const override;
        IEditorPropertySource *GetPropertySource() override;

        bool     AllowsStructuralEditing() const override;
        bool     AllowsWorldConfiguration() const override;
        bool     SupportsStructureCommands() const override;
        uint64_t GetEditRevision() const override;
        uint64_t GetProjectionGeneration() const override;

        bool           ReadTransform(const Uuid &entity, SceneTransformState &out) const override;
        bool           CanEditTransform(const Uuid &entity, SceneTransformOperation operation) const override;
        UndoCommandPtr MakeTransformCommand(const SceneTransformState &expected, const Transform &after) override;
        UndoCommandPtr MakeClearTransformCommand(const SceneTransformState &expected) override;
        UndoCommandPtr MakeClearTransformCommand(const SceneTransformState &expected, SceneTransformOperation operation) override;
        bool           PreviewTransform(const SceneTransformState &expected, const Transform &value) override;
        bool           IsTransformPreviewCurrent(const SceneTransformState &expected, const Transform &lastRequested) const override;
        bool           CancelTransformPreview(const SceneTransformState &expected, const Transform &lastRequested) override;

        std::vector<SceneCreationType> GetCreationTypes() const override;
        bool                           CanStructure(const SceneStructureRequest &request) const override;
        UndoCommandPtr                 MakeStructureCommand(const SceneStructureRequest &request) override;
        bool                           CanComponent(const SceneComponentRequest &request) const override;
        UndoCommandPtr                 MakeComponentCommand(const SceneComponentRequest &request) override;

        uint64_t                 GetConfigRevision() const override;
        std::vector<std::string> GetSubSystemNames() const override;
        bool                     IsSubSystemEnabled(const std::string &name, bool &enabled) const override;
        bool                     CanClearConfigOpinion(const std::string &name, const PropertyDescriptor &property) const override;
        Any                     *EnsureSubSystemConfig(const std::string &name) override;
        UndoCommandPtr           MakeConfigEditCommand(const std::string &name, const PropertyDescriptor &property, Any value) override;
        UndoCommandPtr           MakeClearConfigOpinionCommand(const std::string &name, const PropertyDescriptor &property) override;
        UndoCommandPtr           MakeSubSystemEnabledCommand(const std::string &name, bool enabled) override;
        UndoCommandPtr           MakeRemoveSubSystemCommand(const std::string &name) override;

        std::vector<PropertyObject>    Resolve(const Uuid &selection) const override;
        std::vector<EditorOutlineItem> Outline() const override;
        bool                           CanEditProperty(const Uuid &entity, const PropertyDescriptor &property) const override;
        bool                           CanClearOpinion(const Uuid &entity, const PropertyDescriptor &property) const override;
        UndoCommandPtr                 MakeClearOpinionCommand(const Uuid &entity, const PropertyDescriptor &property) override;
        UndoCommandPtr                 MakeEditCommand(const Uuid &entity, const PropertyDescriptor &property, Any value) override;

    private:
        struct Impl;
        std::unique_ptr<Impl> impl;
    };

} // namespace sky::editor
