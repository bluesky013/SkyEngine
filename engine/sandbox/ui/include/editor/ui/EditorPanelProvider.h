//
// Cross-DLL panel provider registry so subsystem editor modules (e.g. Weather.Editor)
// can contribute dockable panels to Sandbox without coupling Sandbox to subsystem types.
//

#pragma once

#include <core/environment/Singleton.h>
#include <ui/UIElement.h>

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace sky::ui {
    class UITextSystem;
} // namespace sky::ui

namespace sky::editor {
    class CommandService;

    class IEditorPanelProvider {
    public:
        virtual ~IEditorPanelProvider() = default;

        virtual std::string GetId() const    = 0;
        virtual std::string GetTitle() const = 0;
        virtual std::string GetMenuActionId() const
        {
            return {};
        }
        virtual int GetMenuOrder() const
        {
            return 50;
        }
        virtual CommandService *GetCommands()
        {
            return nullptr;
        }
        virtual std::unique_ptr<sky::ui::UIElement> CreateView(sky::ui::UITextSystem *text) = 0;
        virtual void                                Tick(float delta)
        {
            (void)delta;
        }
    };

    class EditorPanelProviderRegistry : public sky::Singleton<EditorPanelProviderRegistry> {
        friend class sky::Singleton<EditorPanelProviderRegistry>;

    public:
        using AddObserver    = std::function<void(IEditorPanelProvider *)>;
        using RemoveObserver = std::function<void(const std::string &, const std::string &)>;

        bool Register(IEditorPanelProvider *provider)
        {
            if (!provider)
                return false;
            const std::string id = provider->GetId();
            if (id.empty() || Find(id) != nullptr)
                return false;
            providers.push_back(provider);
            if (onAdd)
                onAdd(provider);
            return true;
        }

        void Unregister(const std::string &id, IEditorPanelProvider *expected = nullptr)
        {
            const auto it = std::find_if(providers.begin(), providers.end(), [&](const IEditorPanelProvider *entry) {
                return entry && entry->GetId() == id && (!expected || entry == expected);
            });
            if (it == providers.end())
                return;
            const std::string actionId = (*it)->GetMenuActionId();
            providers.erase(it);
            if (onRemove)
                onRemove(id, actionId);
        }

        IEditorPanelProvider *Find(const std::string &id) const
        {
            const auto it = std::find_if(providers.begin(), providers.end(),
                                         [&](const IEditorPanelProvider *entry) { return entry && entry->GetId() == id; });
            return it != providers.end() ? *it : nullptr;
        }

        std::vector<IEditorPanelProvider *> Entries() const
        {
            return providers;
        }

        void TickAll(float delta)
        {
            const auto snapshot = providers;
            for (IEditorPanelProvider *provider : snapshot) {
                if (provider && std::find(providers.begin(), providers.end(), provider) != providers.end())
                    provider->Tick(delta);
            }
        }

        void SetHostObserver(AddObserver addObserver, RemoveObserver removeObserver)
        {
            onAdd    = std::move(addObserver);
            onRemove = std::move(removeObserver);
        }

    private:
        std::vector<IEditorPanelProvider *> providers;
        AddObserver                         onAdd;
        RemoveObserver                      onRemove;
    };
} // namespace sky::editor
