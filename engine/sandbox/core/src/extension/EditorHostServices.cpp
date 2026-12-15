//
// Created on 2026/12/15.
//

#include <editor/core/extension/EditorHostServices.h>

#include <utility>
#include <vector>

namespace sky::editor {

    void EditorHostServiceRegistry::BindServices(EditorHostServices services)
    {
        std::lock_guard<std::mutex> lock(mutex);
        bound = std::move(services);
    }

    void EditorHostServiceRegistry::ClearServices()
    {
        std::lock_guard<std::mutex> lock(mutex);
        bound = {};
    }

    EditorHostServices EditorHostServiceRegistry::GetServices() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return bound;
    }

    void EditorHostServiceRegistry::SetProjectRoot(std::string root)
    {
        std::vector<ProjectRootListener> snapshot;
        std::string                      published;
        {
            std::lock_guard<std::mutex> lock(mutex);
            projectRoot = std::move(root);
            published   = projectRoot;
            snapshot.reserve(listeners.size());
            for (const auto &kv : listeners) {
                snapshot.push_back(kv.second);
            }
        }
        for (const auto &fn : snapshot) {
            if (fn) {
                fn(published);
            }
        }
    }

    std::string EditorHostServiceRegistry::GetProjectRoot() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return projectRoot;
    }

    uint64_t EditorHostServiceRegistry::AddProjectRootListener(ProjectRootListener listener)
    {
        if (!listener) {
            return 0;
        }
        std::lock_guard<std::mutex> lock(mutex);
        const uint64_t              id = nextListenerId++;
        listeners.emplace(id, std::move(listener));
        return id;
    }

    void EditorHostServiceRegistry::RemoveProjectRootListener(uint64_t listenerId)
    {
        if (listenerId == 0) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex);
        listeners.erase(listenerId);
    }

} // namespace sky::editor
