//
// Created by blues on 2026/10/2.
//

#include <framework/asset/AssetDependencyProvider.h>

#include <algorithm>
#include <unordered_set>

namespace sky {

    void AssetDependencyGraph::Clear()
    {
        std::lock_guard<std::mutex> lock(mutex);
        forward.clear();
        reverse.clear();
        reverseDirty = true;
    }

    void AssetDependencyGraph::Add(const Uuid &id, const std::vector<Uuid> &dependencies)
    {
        if (!id) {
            return;
        }
        std::vector<Uuid>        clean;
        std::unordered_set<Uuid> seen;
        clean.reserve(dependencies.size());
        for (const auto &dep : dependencies) {
            if (!dep || dep == id) {
                continue;
            }
            if (seen.insert(dep).second) {
                clean.push_back(dep);
            }
        }
        std::lock_guard<std::mutex> lock(mutex);
        forward[id]  = std::move(clean);
        reverseDirty = true;
    }

    std::vector<Uuid> AssetDependencyGraph::Dependencies(const Uuid &id) const
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto                  iter = forward.find(id);
        return iter != forward.end() ? iter->second : std::vector<Uuid>{};
    }

    void AssetDependencyGraph::EnsureReverseLocked() const
    {
        if (!reverseDirty) {
            return;
        }

        reverse.clear();
        for (const auto &[id, deps] : forward) {
            for (const auto &dep : deps) {
                reverse[dep].push_back(id);
            }
        }
        reverseDirty = false;
    }

    std::vector<Uuid> AssetDependencyGraph::Dependents(const Uuid &id) const
    {
        std::lock_guard<std::mutex> lock(mutex);
        EnsureReverseLocked();
        const auto iter = reverse.find(id);
        return iter != reverse.end() ? iter->second : std::vector<Uuid>{};
    }

    void AssetDependencyGraph::ForEach(const std::function<void(const Uuid &, const std::vector<Uuid> &)> &fn) const
    {
        if (!fn) {
            return;
        }
        std::vector<std::pair<Uuid, std::vector<Uuid>>> snapshot;
        {
            std::lock_guard<std::mutex> lock(mutex);
            snapshot.reserve(forward.size());
            for (const auto &[id, deps] : forward) {
                snapshot.emplace_back(id, deps);
            }
        }
        for (const auto &[id, deps] : snapshot) {
            fn(id, deps);
        }
    }

    bool AssetDependencyGraph::TopologicalWaves(std::vector<std::vector<Uuid>> &outWaves, std::vector<Uuid> &outCycleNodes) const
    {
        outWaves.clear();
        outCycleNodes.clear();

        std::unordered_map<Uuid, uint32_t>          inDegree;
        std::unordered_map<Uuid, std::vector<Uuid>> dependents;
        {
            std::lock_guard<std::mutex> lock(mutex);
            inDegree.reserve(forward.size());
            for (const auto &[node, deps] : forward) {
                inDegree.try_emplace(node, 0u);
            }
            for (const auto &[node, deps] : forward) {
                uint32_t count = 0;
                for (const auto &dep : deps) {
                    if (inDegree.contains(dep)) {
                        dependents[dep].push_back(node);
                        ++count;
                    }
                }
                inDegree[node] = count;
            }
        }

        std::vector<Uuid> ready;
        for (const auto &[node, deg] : inDegree) {
            if (deg == 0) {
                ready.push_back(node);
            }
        }

        const auto sortUuids = [](std::vector<Uuid> &vec) {
            std::sort(vec.begin(), vec.end(), [](const Uuid &a, const Uuid &b) { return a.ToString() < b.ToString(); });
        };

        size_t visited = 0;
        while (!ready.empty()) {
            sortUuids(ready);
            outWaves.push_back(ready);
            visited += ready.size();

            std::vector<Uuid> next;
            for (const auto &node : ready) {
                const auto depIt = dependents.find(node);
                if (depIt == dependents.end()) {
                    continue;
                }
                for (const auto &dependent : depIt->second) {
                    auto &deg = inDegree[dependent];
                    if (deg > 0 && --deg == 0) {
                        next.push_back(dependent);
                    }
                }
            }
            ready = std::move(next);
        }

        if (visited < inDegree.size()) {
            for (const auto &[node, deg] : inDegree) {
                if (deg > 0) {
                    outCycleNodes.push_back(node);
                }
            }
            sortUuids(outCycleNodes);
            return false;
        }
        return true;
    }

} // namespace sky
