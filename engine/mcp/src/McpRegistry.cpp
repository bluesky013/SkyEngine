//
// Created on 2026/12/15.
//

#include <mcp/McpRegistry.h>

#include <algorithm>

namespace sky::mcp {

    bool McpRegistry::RegisterTool(std::string_view ownerId, McpToolDesc desc, McpToolHandler handler)
    {
        if (ownerId.empty() || desc.name.empty() || !handler) {
            return false;
        }
        if (!IsValidMcpPermissionTier(static_cast<uint32_t>(desc.requiredTier))) {
            return false;
        }

        std::lock_guard<std::mutex> lock(registryMutex);
        if (tools.find(desc.name) != tools.end()) {
            return false;
        }

        std::string key = desc.name;
        tools.emplace(std::move(key), McpRegisteredTool{std::string(ownerId), std::move(desc), std::move(handler)});
        return true;
    }

    bool McpRegistry::UnregisterTool(std::string_view toolName)
    {
        if (toolName.empty()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(registryMutex);
        const auto                  iter = tools.find(std::string(toolName));
        if (iter == tools.end()) {
            return false;
        }
        tools.erase(iter);
        return true;
    }

    bool McpRegistry::RegisterResource(std::string_view ownerId, McpResourceDesc desc, McpResourceHandler handler)
    {
        if (ownerId.empty() || desc.uri.empty() || !handler) {
            return false;
        }
        if (!IsValidMcpPermissionTier(static_cast<uint32_t>(desc.requiredTier))) {
            return false;
        }

        std::lock_guard<std::mutex> lock(registryMutex);
        if (resources.find(desc.uri) != resources.end()) {
            return false;
        }

        if (desc.uri.find('{') != std::string::npos) {
            desc.isTemplate = true;
        }

        std::string key = desc.uri;
        resources.emplace(std::move(key), McpRegisteredResource{std::string(ownerId), std::move(desc), std::move(handler)});
        return true;
    }

    bool McpRegistry::UnregisterResource(std::string_view uriOrTemplate)
    {
        if (uriOrTemplate.empty()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(registryMutex);
        const auto                  iter = resources.find(std::string(uriOrTemplate));
        if (iter == resources.end()) {
            return false;
        }
        resources.erase(iter);
        return true;
    }

    void McpRegistry::UnregisterByOwner(std::string_view ownerId)
    {
        if (ownerId.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lock(registryMutex);
        for (auto it = tools.begin(); it != tools.end();) {
            if (it->second.ownerId == ownerId) {
                it = tools.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = resources.begin(); it != resources.end();) {
            if (it->second.ownerId == ownerId) {
                it = resources.erase(it);
            } else {
                ++it;
            }
        }
    }

    void McpRegistry::Clear()
    {
        std::lock_guard<std::mutex> lock(registryMutex);
        tools.clear();
        resources.clear();
    }

    bool McpRegistry::FindTool(std::string_view toolName, McpToolDesc &outDesc, McpToolHandler &outHandler) const
    {
        if (toolName.empty()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(registryMutex);
        const auto                  iter = tools.find(std::string(toolName));
        if (iter == tools.end()) {
            return false;
        }
        outDesc    = iter->second.desc;
        outHandler = iter->second.handler;
        return true;
    }

    bool McpRegistry::ResolveResource(std::string_view                              uri,
                                      McpResourceDesc                              &outDesc,
                                      McpResourceHandler                           &outHandler,
                                      std::unordered_map<std::string, std::string> &outParams) const
    {
        if (uri.empty()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(registryMutex);

        const auto exact = resources.find(std::string(uri));
        if (exact != resources.end() && !exact->second.desc.isTemplate) {
            outDesc    = exact->second.desc;
            outHandler = exact->second.handler;
            outParams.clear();
            return true;
        }

        // Fall back to deterministic template matching (longest literal prefix wins on ties).
        const McpRegisteredResource                  *bestMatch  = nullptr;
        size_t                                        bestScore  = 0;
        std::unordered_map<std::string, std::string>  bestParams;

        for (const auto &entry : resources) {
            if (!entry.second.desc.isTemplate) {
                continue;
            }
            std::unordered_map<std::string, std::string> candidateParams;
            if (MatchUriTemplate(entry.second.desc.uri, uri, candidateParams)) {
                const size_t score = entry.second.desc.uri.size();
                if (bestMatch == nullptr || score > bestScore ||
                    (score == bestScore && entry.second.desc.uri < bestMatch->desc.uri)) {
                    bestMatch  = &entry.second;
                    bestScore  = score;
                    bestParams = std::move(candidateParams);
                }
            }
        }

        if (bestMatch == nullptr) {
            return false;
        }
        outDesc    = bestMatch->desc;
        outHandler = bestMatch->handler;
        outParams  = std::move(bestParams);
        return true;
    }

    std::vector<McpToolDesc> McpRegistry::ListTools() const
    {
        std::vector<McpToolDesc> result;
        {
            std::lock_guard<std::mutex> lock(registryMutex);
            result.reserve(tools.size());
            for (const auto &entry : tools) {
                result.push_back(entry.second.desc);
            }
        }
        std::sort(result.begin(), result.end(), [](const McpToolDesc &a, const McpToolDesc &b) {
            return a.name < b.name;
        });
        return result;
    }

    std::vector<McpResourceDesc> McpRegistry::ListResources() const
    {
        std::vector<McpResourceDesc> result;
        {
            std::lock_guard<std::mutex> lock(registryMutex);
            result.reserve(resources.size());
            for (const auto &entry : resources) {
                result.push_back(entry.second.desc);
            }
        }
        std::sort(result.begin(), result.end(), [](const McpResourceDesc &a, const McpResourceDesc &b) {
            return a.uri < b.uri;
        });
        return result;
    }

    void McpRegistry::SetResourceNotifier(ResourceNotifyFn fn)
    {
        std::lock_guard<std::mutex> lock(registryMutex);
        resourceNotifier = std::move(fn);
    }

    void McpRegistry::NotifyResourceUpdated(std::string_view uri) const
    {
        ResourceNotifyFn fn;
        {
            std::lock_guard<std::mutex> lock(registryMutex);
            fn = resourceNotifier;
        }
        if (fn) {
            fn(uri);
        }
    }

    void McpRegistry::SetProjectRootHandler(ProjectRootNotifyFn fn)
    {
        std::lock_guard<std::mutex> lock(registryMutex);
        projectRootHandler = std::move(fn);
    }

    bool McpRegistry::NotifyProjectRootChanged(std::string_view projectRoot) const
    {
        ProjectRootNotifyFn fn;
        {
            std::lock_guard<std::mutex> lock(registryMutex);
            fn = projectRootHandler;
        }
        return fn ? fn(projectRoot) : false;
    }

    bool McpRegistry::MatchUriTemplate(std::string_view                              pattern,
                                       std::string_view                              uri,
                                       std::unordered_map<std::string, std::string> &outParams)
    {
        std::unordered_map<std::string, std::string> captured;
        size_t                                       pPos = 0;
        size_t                                       uPos = 0;

        while (pPos < pattern.size()) {
            if (pattern[pPos] == '{') {
                const size_t closeBrace = pattern.find('}', pPos + 1);
                if (closeBrace == std::string_view::npos || closeBrace == pPos + 1) {
                    return false;
                }
                const std::string_view paramName = pattern.substr(pPos + 1, closeBrace - pPos - 1);
                pPos                             = closeBrace + 1;

                // Capture until the next literal delimiter or end-of-URI (single path segment).
                size_t endPos = uri.size();
                if (pPos < pattern.size()) {
                    const char nextDelim = pattern[pPos];
                    const size_t found   = uri.find(nextDelim, uPos);
                    if (found == std::string_view::npos) {
                        return false;
                    }
                    endPos = found;
                } else {
                    const size_t slash = uri.find('/', uPos);
                    if (slash != std::string_view::npos) {
                        return false;
                    }
                }

                if (endPos == uPos) {
                    return false;
                }
                captured.emplace(std::string(paramName), std::string(uri.substr(uPos, endPos - uPos)));
                uPos = endPos;
            } else {
                if (uPos >= uri.size() || pattern[pPos] != uri[uPos]) {
                    return false;
                }
                ++pPos;
                ++uPos;
            }
        }

        if (uPos != uri.size()) {
            return false;
        }
        outParams = std::move(captured);
        return true;
    }

} // namespace sky::mcp
