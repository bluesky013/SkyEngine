//
// Created on 2026/10/30.
//

#pragma once

#include <core/environment/Singleton.h>
#include <framework/world/World.h>

#include <string>
#include <utility>

namespace sky::editor {

    // Published by the host on the main thread; plugins never retain a document pointer.
    class EditorWorldContext : public Singleton<EditorWorldContext> {
        friend class Singleton<EditorWorldContext>;

    public:
        void SetWorld(World *value, bool allowEditing, std::string inSourcePath = {})
        {
            world      = value;
            editable   = allowEditing;
            sourcePath = std::move(inSourcePath);
        }
        World *GetWorld() const
        {
            return world.Get();
        }
        bool IsEditable() const
        {
            return editable && world != nullptr;
        }
        const std::string &GetSourcePath() const
        {
            return sourcePath;
        }
        void Clear()
        {
            SetWorld(nullptr, false, {});
        }

    private:
        WorldPtr    world;
        bool        editable = false;
        std::string sourcePath;
    };

} // namespace sky::editor
