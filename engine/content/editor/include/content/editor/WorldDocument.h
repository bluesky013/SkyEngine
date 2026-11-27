//
// Created on 2026/10/07.
//

#pragma once

#include <editor/core/command/UndoCommand.h>
#include <editor/core/document/IWorldDocument.h>
#include <framework/serialization/Any.h>
#include <framework/world/World.h>

#include <string>

namespace sky {
    struct WorldDesc;
} // namespace sky

namespace sky::editor {
    class PropertyDescriptor;

    // Owns the authoring World; play sessions receive a separate validated instance.
    class WorldDocument : public IWorldDocument {
    public:
        explicit WorldDocument(std::string path);
        ~WorldDocument() override;

        bool Load() override;
        bool Save() override;

        sky::World *GetWorld() const override
        {
            return world.Get();
        }
        const sky::WorldDesc *GetDesc() const override;
        std::weak_ptr<void>   GetEditLifetime() const override
        {
            return editLifetime;
        }
        std::weak_ptr<void> GetLifetime() const override
        {
            return lifetime;
        }

        // Config surface: enable/disable a registered subsystem (adds an entry if absent).
        bool     SetSubSystemEnabled(const std::string &name, bool enabled) override;
        bool     RemoveSubSystem(const std::string &name) override;
        uint64_t GetConfigRevision() const override
        {
            return configRevision;
        }
        bool IsSubSystemEnabled(const std::string &name, bool &enabled) const override;

        const std::string &GetLastError() const override
        {
            return lastError;
        }

        // Finds (or creates, with the registry's default) the stored config for a
        // subsystem so a reflected form can edit it in place.
        Any           *EnsureSubSystemConfig(const std::string &name) override;
        UndoCommandPtr MakeConfigEditCommand(const std::string &name, const PropertyDescriptor &property, Any value) override;
        UndoCommandPtr MakeSubSystemEnabledCommand(const std::string &name, bool enabled) override;

        // Builds a validated runtime snapshot without changing the authoring world.
        // PlaySession owns StartSimulation/StopSimulation.
        sky::WorldPtr CreatePlayWorld() override;

    private:
        sky::WorldPtr         world;
        std::string           lastError;
        uint64_t              configRevision = 0;
        std::shared_ptr<void> lifetime       = std::make_shared<int>(0);
        std::shared_ptr<void> editLifetime   = std::make_shared<int>(0);
    };

} // namespace sky::editor
