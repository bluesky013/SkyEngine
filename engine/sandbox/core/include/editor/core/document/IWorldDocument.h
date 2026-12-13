#pragma once

#include <editor/core/command/UndoCommand.h>
#include <editor/core/document/Document.h>
#include <framework/serialization/Any.h>
#include <framework/world/World.h>

namespace sky::editor {
    class PropertyDescriptor;

    class IWorldDocument : public Document {
    public:
        using Document::Document;
        virtual World              *GetWorld() const                                                                              = 0;
        virtual const WorldDesc    *GetDesc() const                                                                               = 0;
        virtual std::weak_ptr<void> GetEditLifetime() const                                                                       = 0;
        virtual std::weak_ptr<void> GetLifetime() const                                                                           = 0;
        virtual bool                SetSubSystemEnabled(const std::string &name, bool enabled)                                    = 0;
        virtual bool                RemoveSubSystem(const std::string &name)                                                      = 0;
        virtual uint64_t            GetConfigRevision() const                                                                     = 0;
        virtual bool                IsSubSystemEnabled(const std::string &name, bool &enabled) const                              = 0;
        virtual const std::string  &GetLastError() const                                                                          = 0;
        virtual Any                *EnsureSubSystemConfig(const std::string &name)                                                = 0;
        virtual UndoCommandPtr      MakeConfigEditCommand(const std::string &name, const PropertyDescriptor &property, Any value) = 0;
        virtual UndoCommandPtr      MakeSubSystemEnabledCommand(const std::string &name, bool enabled)                            = 0;
        virtual WorldPtr            CreatePlayWorld()                                                                             = 0;
    };
} // namespace sky::editor
