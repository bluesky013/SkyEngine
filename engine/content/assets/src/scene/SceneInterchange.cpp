#include <content/scene/SceneInterchange.h>

#include <algorithm>
#include <mutex>
#include <shared_mutex>

namespace sky::scene {

    bool SceneInterchangeRegistry::RegisterExporter(std::shared_ptr<ISceneExporter> exporter)
    {
        if (!exporter) {
            return false;
        }
        const std::string id = exporter->FormatId();
        if (id.empty()) {
            return false;
        }
        std::unique_lock<std::shared_mutex> lock(mutex);
        if (exporters.contains(id)) {
            return false;
        }
        exporters.emplace(id, std::move(exporter));
        return true;
    }

    bool SceneInterchangeRegistry::UnregisterExporter(const std::string &formatId)
    {
        std::unique_lock<std::shared_mutex> lock(mutex);
        return exporters.erase(formatId) > 0;
    }

    std::shared_ptr<ISceneExporter> SceneInterchangeRegistry::FindExporter(std::string_view formatId) const
    {
        std::shared_lock<std::shared_mutex> lock(mutex);
        const auto                          it = exporters.find(std::string(formatId));
        return it == exporters.end() ? nullptr : it->second;
    }

    std::vector<std::shared_ptr<ISceneExporter>> SceneInterchangeRegistry::ListExporters() const
    {
        std::shared_lock<std::shared_mutex>          lock(mutex);
        std::vector<std::shared_ptr<ISceneExporter>> out;
        out.reserve(exporters.size());
        for (const auto &[id, exporter] : exporters) {
            (void)id;
            out.push_back(exporter);
        }
        std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a->FormatId() < b->FormatId(); });
        return out;
    }

} // namespace sky::scene
