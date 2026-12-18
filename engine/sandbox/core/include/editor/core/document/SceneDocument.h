//
// Created on 2026/11/28.
//

#pragma once

#include <core/math/Transform.h>
#include <editor/core/command/UndoCommand.h>
#include <editor/core/document/IWorldDocument.h>
#include <framework/serialization/Any.h>
#include <framework/world/World.h>
#include <string>
#include <vector>

namespace sky::editor {
    class IEditorPropertySource;
    class PropertyDescriptor;

    enum class SceneTransformOperation : uint32_t { TRANSLATE, ROTATE, SCALE, END };

    struct SceneTransformState {
        Uuid      entity;
        Uuid      incarnation;
        Uuid      parent;
        Transform local;
        Transform parentWorld;
        uint64_t  revision = 0;
    };

    enum class SceneStructureOperation : uint32_t { CREATE, DELETE_SUBTREE, RENAME, DUPLICATE_SUBTREE, REPARENT, END };

    struct SceneCreationType {
        std::string id;
        std::string label;
        std::string group;
        int         order = 0;
    };

    struct SceneStructureRequest {
        SceneStructureOperation operation = SceneStructureOperation::CREATE;
        SceneTransformState     expected;
        Uuid                    parent;
        Uuid                    parentIncarnation;
        Uuid                    createdEntity;
        std::string             name;
        std::string             creatorId;
    };

    enum class SceneComponentOperation : uint32_t { ADD, REMOVE, END };

    struct SceneComponentRequest {
        SceneComponentOperation operation = SceneComponentOperation::ADD;
        Uuid                    entity;
        Uuid                    incarnation;
        Uuid                    componentType;
        uint64_t                revision = 0;
    };

    struct SceneStructureSettings {
        std::string target;
        std::string name;
        std::string parent;
        static void Reflect();
    };

    struct SceneExportDocumentRequest {
        std::string formatId;
        std::string outputPath;
        std::string projectDirectory;
        bool        flattened              = false;
        bool        exportMeshes           = true;
        bool        exportMaterials        = true;
        bool        exportCustomComponents = false;
        bool        copyTextures           = true;
    };

    struct SceneExportDocumentResult {
        bool                     ok = false;
        std::vector<std::string> writtenFiles;
        std::vector<std::string> warnings;
        std::string              error;
    };

    class SceneDocument : public IWorldDocument {
    public:
        explicit SceneDocument(std::string path);
        ~SceneDocument() override;
        SceneDocument *AsSceneDocument() override;

        World             *GetWorld() const override = 0;
        WorldPtr           CreatePlayWorld() override = 0;
        virtual void       ReleasePlayWorld(const World *world);
        const std::string &GetLastError() const override = 0;
        virtual bool                IsReadOnly() const;
        virtual std::string         GetReadOnlyReason() const;

        // Multi-layer and Prefab collaboration hooks (format-agnostic).
        virtual std::vector<std::string> GetLayerPaths() const;
        virtual std::string              GetActiveEditLayer() const;
        virtual bool                     SetActiveEditLayer(const std::string &layerPath);
        virtual bool                     AddSubLayer(const std::string &relativePath);
        virtual bool                     RemoveSubLayer(const std::string &relativePath);
        virtual bool                     ReorderSubLayer(const std::string &relativePath, size_t newIndex);
        virtual bool                     SetLayerMuted(const std::string &layerPathOrRel, bool muted);
        virtual bool                     IsLayerMuted(const std::string &layerPathOrRel) const;
        virtual std::string              GetDefaultSubLayerExtension() const;
        virtual bool                     SaveActiveLayer();
        virtual bool                     ReloadExternalChanges();
        virtual bool                     InstantiatePrefab(const std::string &relativePrefabPath,
                                                           const Uuid        &parentEntity = {},
                                                           const std::string &name         = {});
        virtual bool                     SaveSelectionAsPrefab(const Uuid        &entity,
                                                               const std::string &prefabAbsolutePath,
                                                               bool               replaceWithReference = false);
        // Transient session-scoped Payload load/unload hooks (never dirties disk layers).
        virtual bool                     LoadPayload(const std::string &primPath, bool recursive = true);
        virtual bool                     UnloadPayload(const std::string &primPath);
        virtual bool                     IsPayloadLoaded(const std::string &primPath) const;
        virtual std::vector<std::string> CollectPayloadPrimPaths() const;
        // Exports the live in-memory scene via SceneInterchangeRegistry without coupling EditorCore to any format plugin.
        virtual SceneExportDocumentResult ExportScene(const SceneExportDocumentRequest &request) const;

        virtual IEditorPropertySource *GetPropertySource();
        virtual bool                   AllowsStructuralEditing() const;
        virtual bool                   AllowsDirectWorldEditing() const;
        virtual bool                   AllowsWorldConfiguration() const;
        virtual uint64_t               GetEditRevision() const;
        virtual uint64_t               GetProjectionGeneration() const;
        virtual void                   ReleaseRetiredProjection();

        virtual bool                           SupportsStructureCommands() const;
        virtual std::vector<SceneCreationType> GetCreationTypes() const;
        virtual bool                           CanStructure(const SceneStructureRequest &request) const;
        virtual UndoCommandPtr                 MakeStructureCommand(const SceneStructureRequest &request);
        virtual bool                           CanComponent(const SceneComponentRequest &request) const;
        virtual UndoCommandPtr                 MakeComponentCommand(const SceneComponentRequest &request);

        std::weak_ptr<void>    GetLifetime() const override;
        std::weak_ptr<void>    GetEditLifetime() const override;
        virtual bool           ReadTransform(const Uuid &entity, SceneTransformState &out) const;
        virtual bool           CanEditTransform(const Uuid &entity, SceneTransformOperation operation) const;
        virtual UndoCommandPtr MakeTransformCommand(const SceneTransformState &expected, const Transform &after);
        virtual UndoCommandPtr MakeClearTransformCommand(const SceneTransformState &expected);
        virtual UndoCommandPtr MakeClearTransformCommand(const SceneTransformState &expected, SceneTransformOperation operation);

        virtual bool PreviewTransform(const SceneTransformState &expected, const Transform &value);
        virtual bool IsTransformPreviewCurrent(const SceneTransformState &expected, const Transform &lastRequested) const;
        virtual bool CancelTransformPreview(const SceneTransformState &expected, const Transform &lastRequested);

        const WorldDesc                 *GetDesc() const override;
        uint64_t                         GetConfigRevision() const override;
        virtual std::vector<std::string> GetSubSystemNames() const;
        virtual bool                     CanEditWorldConfiguration(const std::string &name) const;
        virtual bool                     CanEditConfigProperty(const std::string &name, const PropertyDescriptor &property) const;
        virtual bool                     CanClearConfigOpinion(const std::string &name, const PropertyDescriptor &property) const;
        virtual UndoCommandPtr           MakeClearConfigOpinionCommand(const std::string &name, const PropertyDescriptor &property);
        virtual UndoCommandPtr           MakeRemoveSubSystemCommand(const std::string &name);
        bool                             SetSubSystemEnabled(const std::string &name, bool enabled) override;
        bool                             RemoveSubSystem(const std::string &name) override;
        bool                             IsSubSystemEnabled(const std::string &name, bool &enabled) const override;
        Any                             *EnsureSubSystemConfig(const std::string &name) override;
        UndoCommandPtr                   MakeConfigEditCommand(const std::string &name, const PropertyDescriptor &property, Any value) override;
        UndoCommandPtr                   MakeSubSystemEnabledCommand(const std::string &name, bool enabled) override;

    protected:
        void InvalidateEditLifetime();

    private:
        std::shared_ptr<void> lifetime     = std::make_shared<char>();
        std::shared_ptr<void> editLifetime = std::make_shared<char>();
    };

    bool SameSceneTransform(const Transform &a, const Transform &b);
} // namespace sky::editor
