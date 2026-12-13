#pragma once

#include <editor/core/document/SceneDocument.h>
#include <editor/core/property/EditorPropertySource.h>

#include <memory>
#include <string>
#include <vector>

namespace sky::editor {
    class PreparedSceneDocument;
    struct SceneDocumentCreateRequest;
    struct SceneDocumentOpenContext;
}

namespace sky::usd {

    class UsdSceneDocument final : public editor::SceneDocument, public editor::IEditorPropertySource {
    public:
        explicit UsdSceneDocument(const editor::SceneDocumentOpenContext &context);
        ~UsdSceneDocument() override;

        static bool IsSdkReady();
        static std::shared_ptr<editor::PreparedSceneDocument>
        Prepare(const editor::SceneDocumentCreateRequest &request, std::vector<std::string> &report, std::string &error);

        bool        Load() override;
        bool        Save() override;
        bool        IsReadOnly() const override;
        std::string GetReadOnlyReason() const override;

        std::vector<std::string> GetLayerPaths() const override;
        std::string              GetActiveEditLayer() const override;
        bool                     SetActiveEditLayer(const std::string &layerPath) override;
        bool                     AddSubLayer(const std::string &relativePath) override;
        bool                     SaveActiveLayer() override;
        bool                     ReloadExternalChanges() override;

        World                     *GetWorld() const override;
        WorldPtr                   CreatePlayWorld() override;
        const std::string         &GetLastError() const override;
        editor::IEditorPropertySource *GetPropertySource() override;

        bool     AllowsStructuralEditing() const override;
        bool     AllowsWorldConfiguration() const override;
        bool     SupportsStructureCommands() const override;
        uint64_t GetEditRevision() const override;
        uint64_t GetProjectionGeneration() const override;

        bool                     ReadTransform(const Uuid &entity, editor::SceneTransformState &out) const override;
        bool                     CanEditTransform(const Uuid &entity, editor::SceneTransformOperation operation) const override;
        editor::UndoCommandPtr   MakeTransformCommand(const editor::SceneTransformState &expected, const Transform &after) override;
        editor::UndoCommandPtr   MakeClearTransformCommand(const editor::SceneTransformState &expected) override;
        editor::UndoCommandPtr   MakeClearTransformCommand(const editor::SceneTransformState &expected,
                                                           editor::SceneTransformOperation    operation) override;
        bool                     PreviewTransform(const editor::SceneTransformState &expected, const Transform &value) override;
        bool                     IsTransformPreviewCurrent(const editor::SceneTransformState &expected,
                                                           const Transform                   &lastRequested) const override;
        bool                     CancelTransformPreview(const editor::SceneTransformState &expected,
                                                        const Transform                   &lastRequested) override;

        std::vector<editor::SceneCreationType> GetCreationTypes() const override;
        bool                                   CanStructure(const editor::SceneStructureRequest &request) const override;
        editor::UndoCommandPtr                 MakeStructureCommand(const editor::SceneStructureRequest &request) override;
        bool                                   CanComponent(const editor::SceneComponentRequest &request) const override;
        editor::UndoCommandPtr                 MakeComponentCommand(const editor::SceneComponentRequest &request) override;

        uint64_t                 GetConfigRevision() const override;
        std::vector<std::string> GetSubSystemNames() const override;
        bool                     IsSubSystemEnabled(const std::string &name, bool &enabled) const override;
        bool                     CanClearConfigOpinion(const std::string &name, const editor::PropertyDescriptor &property) const override;
        Any                     *EnsureSubSystemConfig(const std::string &name) override;
        editor::UndoCommandPtr   MakeConfigEditCommand(const std::string &name, const editor::PropertyDescriptor &property, Any value) override;
        editor::UndoCommandPtr   MakeClearConfigOpinionCommand(const std::string &name, const editor::PropertyDescriptor &property) override;
        editor::UndoCommandPtr   MakeSubSystemEnabledCommand(const std::string &name, bool enabled) override;
        editor::UndoCommandPtr   MakeRemoveSubSystemCommand(const std::string &name) override;

        std::vector<editor::PropertyObject>    Resolve(const Uuid &selection) const override;
        std::vector<editor::EditorOutlineItem> Outline() const override;
        bool                                   CanEditProperty(const Uuid &entity, const editor::PropertyDescriptor &property) const override;
        bool                                   CanClearOpinion(const Uuid &entity, const editor::PropertyDescriptor &property) const override;
        editor::UndoCommandPtr                 MakeClearOpinionCommand(const Uuid &entity, const editor::PropertyDescriptor &property) override;
        editor::UndoCommandPtr                 MakeEditCommand(const Uuid &entity, const editor::PropertyDescriptor &property, Any value) override;

    private:
        struct Impl;
        std::unique_ptr<Impl> impl;
    };

} // namespace sky::usd
