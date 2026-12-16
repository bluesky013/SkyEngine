//
// EditorExtensionRegistry: cross-DLL staging for plugin editor extensions.
//
// Domain editor modules (e.g. Aurora.Render.Editor / Animation.Editor) add their EditorExtension here
// during Init; the editor host (SandboxModule) drains it into its EditorExtensionHost before
// RegisterAll, so loaded modules contribute asset/actor creators, actions, etc. without linking the
// host. See docs/editor/ui-standards.md.
//

#pragma once

#include <core/environment/Singleton.h>
#include <editor/core/extension/EditorExtension.h>

#include <cstdint>
#include <utility>
#include <vector>

namespace sky::editor {

    class EditorExtensionRegistry;

    // Move-only RAII handle that drops an unconsumed staged extension on shutdown/destruction.
    class ScopedEditorExtension {
    public:
        ScopedEditorExtension() = default;
        explicit ScopedEditorExtension(uint64_t token) noexcept : token(token)
        {
        }
        ~ScopedEditorExtension()
        {
            Reset();
        }
        ScopedEditorExtension(const ScopedEditorExtension &)            = delete;
        ScopedEditorExtension &operator=(const ScopedEditorExtension &) = delete;
        ScopedEditorExtension(ScopedEditorExtension &&other) noexcept : token(std::exchange(other.token, 0))
        {
        }
        ScopedEditorExtension &operator=(ScopedEditorExtension &&other) noexcept
        {
            if (this != &other) {
                Reset();
                token = std::exchange(other.token, 0);
            }
            return *this;
        }
        void Reset() noexcept;
        explicit operator bool() const noexcept
        {
            return token != 0;
        }

    private:
        uint64_t token = 0;
    };

    class EditorExtensionRegistry : public sky::Singleton<EditorExtensionRegistry> {
        friend class sky::Singleton<EditorExtensionRegistry>;

    public:
        [[nodiscard]] ScopedEditorExtension Add(EditorExtensionPtr extension)
        {
            if (!extension)
                return {};
            const uint64_t token = nextToken++;
            pending.push_back({token, EditorExtensionRegistration(std::move(extension))});
            return ScopedEditorExtension(token);
        }

        // Drops an unconsumed staged extension by token (e.g. Hub-only shutdown before host TakeAll).
        void Remove(uint64_t token)
        {
            if (token == 0)
                return;
            std::erase_if(pending, [&](const Entry &entry) { return entry.token == token; });
        }

        // Transfers ownership of all staged extensions to the caller (the host).
        std::vector<EditorExtensionRegistration> TakeAll()
        {
            std::vector<EditorExtensionRegistration> out;
            out.reserve(pending.size());
            for (auto &entry : pending)
                out.push_back(std::move(entry.registration));
            pending.clear();
            return out;
        }

    private:
        struct Entry {
            uint64_t                    token = 0;
            EditorExtensionRegistration registration;
        };
        uint64_t           nextToken = 1;
        std::vector<Entry> pending;
    };

    inline void ScopedEditorExtension::Reset() noexcept
    {
        const uint64_t stale = std::exchange(token, 0);
        if (stale != 0) {
            if (auto *registry = EditorExtensionRegistry::Get())
                registry->Remove(stale);
        }
    }

} // namespace sky::editor
