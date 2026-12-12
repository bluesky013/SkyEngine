#pragma once

#include <editor/core/document/SceneDocument.h>
#include <editor/core/property/EditorPropertySource.h>
#include <editor/core/selection/SelectionService.h>
#include <functional>

namespace sky::editor {
    class EditorExtensionHost;
    std::vector<std::string> RegisterBuiltinActorCreators();
    class WorldEditorState   final : public IEditorPropertySource, public IWorldEvent {
    public:
        explicit WorldEditorState(SelectionService &selection, EditorExtensionHost *extensions = nullptr)
            : selection(selection), extensions(extensions)
        {
        }
        ~WorldEditorState() override;
        void Bind(SceneDocument *document);
        bool Create(const std::string &creatorId);
        void DeleteSelection();
        using StructureDispatcher = std::function<bool(const SceneStructureRequest &)>;
        void SetStructureDispatcher(StructureDispatcher dispatcher);
        bool RequestStructure(SceneStructureOperation operation, std::string name = {}, Uuid parent = {}, std::string creatorId = {});
        bool ExecuteStructure(const SceneStructureRequest &request);
        bool CanAddComponent(const Uuid &type) const;
        bool RequestAddComponent(const Uuid &type);
        bool CanRemoveComponent(const Uuid &type) const;
        bool RequestRemoveComponent(const Uuid &type);
        void Tick();
        std::vector<PropertyObject>    Resolve(const Uuid &id) const override;
        std::vector<EditorOutlineItem> Outline() const override;
        void                           OnEdited(const Uuid &) override;
        bool                           CanEditProperty(const Uuid &, const PropertyDescriptor &) const override;
        bool                           CanClearOpinion(const Uuid &, const PropertyDescriptor &) const override;
        UndoCommandPtr                 MakeClearOpinionCommand(const Uuid &, const PropertyDescriptor &) override;
        UndoCommandPtr                 MakeEditCommand(const Uuid &, const PropertyDescriptor &, Any) override;
        void                           OnActorAttached(Actor *) override
        {
        }
        void OnActorDetached(Actor *) override;

    private:
        bool                  BuildComponentRequest(const Uuid &type, SceneComponentOperation operation, SceneComponentRequest &out) const;
        SelectionService     &selection;
        EditorExtensionHost  *extensions = nullptr;
        SceneDocument        *document   = nullptr;
        WorldPtr              world;
        uint64_t              projectionGeneration = 0;
        std::shared_ptr<void> bindingLifetime      = std::make_shared<char>();
        std::weak_ptr<void>   documentLifetime;
        std::vector<std::pair<Uuid, Uuid>> pendingComponents;
        StructureDispatcher                structureDispatcher;
        bool                               refreshSelection = false;
    };
} // namespace sky::editor
