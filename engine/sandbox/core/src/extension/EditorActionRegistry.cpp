//
// Created on 2026/10/07.
//

#include <editor/core/extension/EditorActionRegistry.h>

#include <algorithm>

namespace sky::editor {

    namespace {

        std::string ActionKey(const std::string &scope, const std::string &id)
        {
            return scope + '\x1f' + id;
        }

    } // namespace

    std::string EditorActionRegistry::ScopeOf(const EditorAction &action)
    {
        return action.scope.empty() ? std::string(EditorScopeStack::GlobalScope()) : action.scope;
    }

    const char *EditorMenuLabel(EditorMenu menu)
    {
        switch (menu) {
        case EditorMenu::File: return "File";
        case EditorMenu::Edit: return "Edit";
        case EditorMenu::View: return "View";
        case EditorMenu::Help: return "Help";
        case EditorMenu::Assets: return "Assets";
        case EditorMenu::None:
        default: return nullptr;
        }
    }

    void EditorActionRegistry::Add(EditorAction action)
    {
        if (action.id.empty()) {
            return;
        }
        if (action.scope.empty()) {
            action.scope = EditorScopeStack::GlobalScope();
        }
        const std::string key = ActionKey(action.scope, action.id);
        actions[key]          = Entry{std::move(action), ++revision};
    }

    void EditorActionRegistry::Remove(const std::string &scope, const std::string &id)
    {
        if (actions.erase(ActionKey(scope.empty() ? EditorScopeStack::GlobalScope() : scope, id)) != 0) {
            ++revision;
        }
    }

    void EditorActionRegistry::Clear()
    {
        actions.clear();
        ++revision;
    }
    void EditorActionRegistry::RemoveScope(const std::string &scope)
    {
        if (std::erase_if(actions, [&](const auto &entry) { return ScopeOf(entry.second.action) == scope; })) ++revision;
    }

    std::vector<EditorAction> EditorActionRegistry::GetActions() const
    {
        const std::string         active = EditorScopeStack::Get()->Active();
        std::vector<EditorAction> out;
        for (const auto &[key, entry] : actions) {
            const auto &action = entry.action;
            if (ScopeOf(action) == active) {
                out.push_back(action);
            }
        }
        std::sort(out.begin(), out.end(), [](const EditorAction &a, const EditorAction &b) { return a.id < b.id; });
        return out;
    }

    std::vector<EditorAction> EditorActionRegistry::GetToolbarActions() const
    {
        std::vector<EditorAction> out;
        for (const EditorAction &action : GetActions()) {
            if (action.group != EditorGroup::None) {
                out.push_back(action);
            }
        }
        std::sort(out.begin(), out.end(), [](const EditorAction &a, const EditorAction &b) {
            const int ga = static_cast<int>(a.group);
            const int gb = static_cast<int>(b.group);
            if (ga != gb) {
                return ga < gb;
            }
            if (a.order != b.order) {
                return a.order < b.order;
            }
            return a.id < b.id;
        });
        return out;
    }

    std::vector<EditorAction> EditorActionRegistry::GetMenuActions() const
    {
        std::vector<EditorAction> out;
        for (const EditorAction &action : GetActions()) {
            if (action.menu != EditorMenu::None) {
                out.push_back(action);
            }
        }
        std::sort(out.begin(), out.end(), [](const EditorAction &a, const EditorAction &b) {
            const int ma = static_cast<int>(a.menu);
            const int mb = static_cast<int>(b.menu);
            if (ma != mb) {
                return ma < mb;
            }
            if (a.order != b.order) {
                return a.order < b.order;
            }
            return a.id < b.id;
        });
        return out;
    }

    const EditorAction *EditorActionRegistry::Find(const std::string &id) const
    {
        const std::string active = EditorScopeStack::Get()->Active();
        if (const auto it = actions.find(ActionKey(active, id)); it != actions.end()) {
            return &it->second.action;
        }
        if (active != EditorScopeStack::GlobalScope()) {
            if (const auto it = actions.find(ActionKey(EditorScopeStack::GlobalScope(), id)); it != actions.end()) {
                return &it->second.action;
            }
        }
        return nullptr;
    }

    EditorActionSnapshot EditorActionRegistry::GetSnapshot(const std::string &id) const
    {
        const EditorAction *action = Find(id);
        if (action == nullptr) {
            return {};
        }
        const auto it = actions.find(ActionKey(ScopeOf(*action), id));
        return {it->second.action, it->second.generation, EditorScopeStack::Get()->Active()};
    }

    std::vector<EditorActionSnapshot> EditorActionRegistry::GetActionSnapshots() const
    {
        const std::string                 active = EditorScopeStack::Get()->Active();
        std::vector<EditorActionSnapshot> out;
        for (const auto &[key, entry] : actions) {
            if (ScopeOf(entry.action) == active) {
                out.push_back({entry.action, entry.generation, active});
            }
        }
        std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.action.id < b.action.id; });
        return out;
    }

    bool EditorActionRegistry::IsCurrent(const EditorActionSnapshot &snapshot) const
    {
        if (snapshot.generation == 0) {
            return false;
        }
        const std::string active = EditorScopeStack::Get()->Active();
        if (snapshot.activeScope != active) {
            return false;
        }
        const std::string scope = ScopeOf(snapshot.action);
        const auto        it    = actions.find(ActionKey(scope, snapshot.action.id));
        if (it == actions.end() || it->second.generation != snapshot.generation) {
            return false;
        }
        if (scope == active) {
            return true;
        }
        if (scope != EditorScopeStack::GlobalScope()) {
            return false;
        }
        // Preserve Find's existing global fallback while rejecting shadowed global entries.
        return actions.find(ActionKey(active, snapshot.action.id)) == actions.end();
    }

    EditorActionState EditorActionRegistry::ResolveState(const EditorActionSnapshot &snapshot) const
    {
        const auto stale = []() { return EditorActionState{false, false, false, false}; };
        if (!IsCurrent(snapshot)) {
            return stale();
        }
        const bool hasCallbacks =
            static_cast<bool>(snapshot.action.visible) || static_cast<bool>(snapshot.action.enabled) ||
            (snapshot.action.checkable && static_cast<bool>(snapshot.action.checked));
        if (!hasCallbacks) {
            return EditorActionState{true, true, snapshot.action.checkable, false};
        }
        // Copy before calling user code: it may remove or replace the registration (or its owner).
        const EditorActionSnapshot current    = snapshot;
        const EditorAction        &action     = current.action;
        const uint64_t             revBefore  = revision;
        const auto                 stillValid = [&]() {
            return (revision == revBefore && current.activeScope == EditorScopeStack::Get()->Active()) || IsCurrent(current);
        };
        EditorActionState state;
        state.checkable = action.checkable;
        if (action.visible) {
            state.visible = action.visible();
            if (!stillValid() || !state.visible) {
                return stale();
            }
        } else {
            state.visible = true;
        }
        if (action.enabled) {
            state.enabled = action.enabled();
            if (!stillValid()) {
                return stale();
            }
        } else {
            state.enabled = true;
        }
        if (state.checkable && action.checked) {
            state.checked = action.checked();
            if (!stillValid()) {
                return stale();
            }
        }
        return state;
    }

    bool EditorActionRegistry::Invoke(const EditorActionSnapshot &snapshot, const std::function<void()> &dispatcher) const
    {
        const EditorActionSnapshot  current  = snapshot;
        const std::function<void()> dispatch = dispatcher;
        const EditorActionState     state    = ResolveState(current);
        if (!state.visible || !IsCurrent(current)) {
            return false;
        }
        if (!state.enabled) {
            return true;
        }
        const std::function<void()> invoke = dispatch ? dispatch : current.action.invoke;
        if (invoke) {
            invoke();
        }
        return true;
    }

    bool EditorActionRegistry::Invoke(const std::string &id) const
    {
        return Invoke(GetSnapshot(id));
    }

} // namespace sky::editor
