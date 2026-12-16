//
// Created on 2026/10/07.
//

#pragma once

#include <editor/core/command/UndoCommand.h>
#include <editor/core/document/SceneDocument.h>
#include <framework/serialization/Any.h>
#include <framework/world/World.h>

#include <string>

namespace sky {
    struct WorldDesc;
    class PreparedTransformUpdates;
} // namespace sky

namespace sky::editor {
    class PropertyDescriptor;
    class WorldTransformCommand;

    // Owns the authoring World; play sessions receive a separate validated instance.
    class WorldDocument : public SceneDocument {
    public:
        enum class Access : uint32_t { READ_ONLY, LEGACY_EDITABLE, END };
        explicit WorldDocument(std::string path, Access access = Access::READ_ONLY);
        ~WorldDocument() override;

        bool        Load() override;
        bool        Save() override;
        bool        IsReadOnly() const override;
        std::string GetReadOnlyReason() const override
        {
            return "Legacy flat .world is read-only. Use File > Upgrade Legacy World... before editing.";
        }

        sky::World *GetWorld() const override
        {
            return world.Get();
        }
        const sky::WorldDesc *GetDesc() const override;
        bool                  AllowsStructuralEditing() const override
        {
            return !IsReadOnly();
        }
        bool AllowsWorldConfiguration() const override
        {
            return !IsReadOnly();
        }
        bool AllowsDirectWorldEditing() const override
        {
            return !IsReadOnly();
        }
        uint64_t GetEditRevision() const override
        {
            return editRevision;
        }
        bool           CanEditTransform(const Uuid &entity, SceneTransformOperation operation) const override;
        UndoCommandPtr MakeTransformCommand(const SceneTransformState &expected, const Transform &after) override;
        UndoCommandPtr MakeClearTransformCommand(const SceneTransformState &expected) override;
        UndoCommandPtr MakeClearTransformCommand(const SceneTransformState &expected, SceneTransformOperation operation) override;
        bool           PreviewTransform(const SceneTransformState &expected, const Transform &value) override;
        bool           IsTransformPreviewCurrent(const SceneTransformState &expected, const Transform &lastRequested) const override;
        bool           CancelTransformPreview(const SceneTransformState &expected, const Transform &lastRequested) override;

        // Config surface: enable/disable a registered subsystem (adds an entry if absent).
        bool     SetSubSystemEnabled(const std::string &name, bool enabled) override;
        bool     RemoveSubSystem(const std::string &name) override;
        uint64_t GetConfigRevision() const override
        {
            return configRevision;
        }
        std::vector<std::string> GetSubSystemNames() const override;
        bool                     IsSubSystemEnabled(const std::string &name, bool &enabled) const override;

        const std::string &GetLastError() const override
        {
            return lastError;
        }

        // Finds (or creates, with the registry's default) the stored config for a
        // subsystem so a reflected form can edit it in place. Returns null when unregistered.
        Any           *EnsureSubSystemConfig(const std::string &name) override;
        UndoCommandPtr MakeConfigEditCommand(const std::string &name, const PropertyDescriptor &property, Any value) override;
        UndoCommandPtr MakeSubSystemEnabledCommand(const std::string &name, bool enabled) override;

        // Builds a validated runtime snapshot without changing the authoring world.
        // PlaySession owns StartSimulation/StopSimulation.
        sky::WorldPtr CreatePlayWorld() override;

    private:
        friend class WorldTransformCommand;
        bool          ApplyTransformEdit(const SceneTransformState &expected, const Transform &value, PreparedTransformUpdates &updates);
        bool          RequireEditable();
        Access        access;
        uint64_t      editRevision = 0;
        sky::WorldPtr world;
        std::string   lastError;
        uint64_t      configRevision = 0;
    };

} // namespace sky::editor
