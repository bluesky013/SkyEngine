//
// Created on 2026/12/15.
//

#pragma once

#include <core/environment/Singleton.h>
#include <mcp/McpTypes.h>

#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky::mcp {

    struct McpRegisteredTool {
        std::string    ownerId;
        McpToolDesc    desc;
        McpToolHandler handler;
    };

    struct McpRegisteredResource {
        std::string        ownerId;
        McpResourceDesc    desc;
        McpResourceHandler handler;
    };

    // Process-wide cross-DLL registry of MCP tools and resources.
    class McpRegistry : public Singleton<McpRegistry> {
    public:
        bool RegisterTool(std::string_view ownerId, McpToolDesc desc, McpToolHandler handler);
        bool UnregisterTool(std::string_view toolName);

        bool RegisterResource(std::string_view ownerId, McpResourceDesc desc, McpResourceHandler handler);
        bool UnregisterResource(std::string_view uriOrTemplate);

        void UnregisterByOwner(std::string_view ownerId);
        void Clear();

        bool FindTool(std::string_view toolName, McpToolDesc &outDesc, McpToolHandler &outHandler) const;
        bool ResolveResource(std::string_view                              uri,
                             McpResourceDesc                              &outDesc,
                             McpResourceHandler                           &outHandler,
                             std::unordered_map<std::string, std::string> &outParams) const;

        std::vector<McpToolDesc>     ListTools() const;
        std::vector<McpResourceDesc> ListResources() const;

        using ResourceNotifyFn    = std::function<void(std::string_view uri)>;
        using ProjectRootNotifyFn = std::function<bool(std::string_view projectRoot)>;

        // Bound by the active McpServer instance so editor/domain providers can push updates without linking McpServer.
        void SetResourceNotifier(ResourceNotifyFn fn);
        void NotifyResourceUpdated(std::string_view uri) const;

        void SetProjectRootHandler(ProjectRootNotifyFn fn);
        bool NotifyProjectRootChanged(std::string_view projectRoot) const;

        // Matches URI templates of the form "sky://reflection/type/{name}".
        static bool MatchUriTemplate(std::string_view                              pattern,
                                     std::string_view                              uri,
                                     std::unordered_map<std::string, std::string> &outParams);

    private:
        friend class Singleton<McpRegistry>;

        McpRegistry()           = default;
        ~McpRegistry() override = default;

        mutable std::mutex                                     registryMutex;
        std::unordered_map<std::string, McpRegisteredTool>     tools;
        std::unordered_map<std::string, McpRegisteredResource> resources;
        ResourceNotifyFn                                       resourceNotifier;
        ProjectRootNotifyFn                                    projectRootHandler;
    };

} // namespace sky::mcp
