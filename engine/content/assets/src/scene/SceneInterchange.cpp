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

    bool SceneInterchangeRegistry::RegisterImporter(std::shared_ptr<ISceneImporter> importer)
    {
        if (!importer) {
            return false;
        }
        const std::string id = importer->FormatId();
        if (id.empty()) {
            return false;
        }
        std::unique_lock<std::shared_mutex> lock(mutex);
        if (importers.contains(id)) {
            return false;
        }
        importers.emplace(id, std::move(importer));
        return true;
    }

    bool SceneInterchangeRegistry::UnregisterImporter(const std::string &formatId)
    {
        std::unique_lock<std::shared_mutex> lock(mutex);
        return importers.erase(formatId) > 0;
    }

    std::shared_ptr<ISceneImporter> SceneInterchangeRegistry::FindImporter(std::string_view formatId) const
    {
        std::shared_lock<std::shared_mutex> lock(mutex);
        const auto                          it = importers.find(std::string(formatId));
        return it == importers.end() ? nullptr : it->second;
    }

    std::shared_ptr<ISceneImporter> SceneInterchangeRegistry::FindImporterByExtension(std::string_view ext) const
    {
        std::shared_lock<std::shared_mutex> lock(mutex);
        for (const auto &[id, importer] : importers) {
            (void)id;
            for (const auto &supported : importer->Extensions()) {
                if (supported == ext) {
                    return importer;
                }
            }
        }
        return nullptr;
    }

    std::vector<std::shared_ptr<ISceneImporter>> SceneInterchangeRegistry::ListImporters() const
    {
        std::shared_lock<std::shared_mutex>          lock(mutex);
        std::vector<std::shared_ptr<ISceneImporter>> out;
        out.reserve(importers.size());
        for (const auto &[id, importer] : importers) {
            (void)id;
            out.push_back(importer);
        }
        std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a->FormatId() < b->FormatId(); });
        return out;
    }

} // namespace sky::scene
