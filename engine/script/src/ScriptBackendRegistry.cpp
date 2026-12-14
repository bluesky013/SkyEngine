//
// Created on 2026/12/14.
//

#include <script/ScriptBackendRegistry.h>

#include <algorithm>
#include <cctype>

namespace sky::script {
namespace {

    std::string NormalizeLower(std::string_view text)
    {
        std::string out(text);
        std::transform(out.begin(), out.end(), out.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });
        return out;
    }

} // namespace

    ScriptBackendRegistry &ScriptBackendRegistry::Get()
    {
        return *Singleton<ScriptBackendRegistry>::Get();
    }

    bool ScriptBackendRegistry::Register(std::string_view languageId, IScriptBackend *backend)
    {
        if (languageId.empty() || backend == nullptr) {
            return false;
        }
        const std::string key = NormalizeLower(languageId);
        std::unique_lock<std::shared_mutex> lock(registryMutex);
        if (backends.find(key) != backends.end()) {
            return false;
        }
        backends.emplace(key, backend);
        return true;
    }

    void ScriptBackendRegistry::Unregister(std::string_view languageId)
    {
        if (languageId.empty()) {
            return;
        }
        const std::string key = NormalizeLower(languageId);
        std::unique_lock<std::shared_mutex> lock(registryMutex);
        backends.erase(key);
    }

    IScriptBackend *ScriptBackendRegistry::Find(std::string_view languageId) const
    {
        if (languageId.empty()) {
            return nullptr;
        }
        const std::string key = NormalizeLower(languageId);
        std::shared_lock<std::shared_mutex> lock(registryMutex);
        const auto iter = backends.find(key);
        return iter != backends.end() ? iter->second : nullptr;
    }

    IScriptBackend *ScriptBackendRegistry::FindByExtension(std::string_view extension) const
    {
        if (extension.empty()) {
            return nullptr;
        }
        const std::string normalized = NormalizeLower(extension);
        std::shared_lock<std::shared_mutex> lock(registryMutex);
        for (const auto &entry : backends) {
            const auto *backend = entry.second;
            if (backend == nullptr) {
                continue;
            }
            for (const auto &ext : backend->GetDesc().fileExtensions) {
                if (NormalizeLower(ext) == normalized) {
                    return entry.second;
                }
            }
        }
        return nullptr;
    }

    bool ScriptBackendRegistry::Has(std::string_view languageId) const
    {
        return Find(languageId) != nullptr;
    }

    std::vector<std::string> ScriptBackendRegistry::GetLanguageIds() const
    {
        std::shared_lock<std::shared_mutex> lock(registryMutex);
        std::vector<std::string>            ids;
        ids.reserve(backends.size());
        for (const auto &entry : backends) {
            ids.push_back(entry.first);
        }
        std::sort(ids.begin(), ids.end());
        return ids;
    }

    void ScriptBackendRegistry::Clear()
    {
        std::unique_lock<std::shared_mutex> lock(registryMutex);
        backends.clear();
    }

} // namespace sky::script
