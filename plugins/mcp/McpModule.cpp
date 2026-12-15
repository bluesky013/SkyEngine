//
// Created on 2026/12/15.
//

#include <core/logger/Logger.h>
#include <framework/interface/IModule.h>
#include <mcp_server/McpServer.h>

#include <string>
#include <string_view>

static const char *TAG = "McpModule";

namespace sky::mcp {
namespace {

    bool ParseTierName(std::string_view text, McpPermissionTier &outTier)
    {
        if (text == "read_only" || text == "READ_ONLY") {
            outTier = McpPermissionTier::READ_ONLY;
            return true;
        }
        if (text == "editor_safe" || text == "EDITOR_SAFE") {
            outTier = McpPermissionTier::EDITOR_SAFE;
            return true;
        }
        if (text == "asset_and_console" || text == "ASSET_AND_CONSOLE") {
            outTier = McpPermissionTier::ASSET_AND_CONSOLE;
            return true;
        }
        if (text == "script_exec" || text == "SCRIPT_EXEC") {
            outTier = McpPermissionTier::SCRIPT_EXEC;
            return true;
        }
        return false;
    }

} // namespace

    class McpModule final : public IModule {
    public:
        McpModule()           = default;
        ~McpModule() override = default;

        bool Init(const StartArguments &args) override
        {
            McpServerConfig cfg;
            for (const auto &arg : args.values) {
                const std::string_view view(arg);
                if (view.rfind("--mcp-project-root=", 0) == 0) {
                    cfg.projectRoot = std::string(view.substr(19));
                } else if (view.rfind("--mcp-endpoint-file=", 0) == 0) {
                    cfg.endpointFilePath = std::string(view.substr(20));
                } else if (view.rfind("--mcp-endpoint=", 0) == 0) {
                    cfg.endpointAddress = std::string(view.substr(15));
                } else if (view.rfind("--mcp-tier=", 0) == 0) {
                    McpPermissionTier parsed = cfg.maxPermissionTier;
                    if (!ParseTierName(view.substr(11), parsed)) {
                        LOG_E(TAG, "invalid --mcp-tier value: %s", arg.c_str());
                        return false;
                    }
                    cfg.maxPermissionTier = parsed;
                }
            }

            const auto status = server.Start(cfg);
            if (!status) {
                LOG_E(TAG, "McpServer::Start failed: %s", status.message.c_str());
                return false;
            }
            return true;
        }

        void Tick(float) override
        {
            server.Pump();
        }

        void Shutdown() override
        {
            server.Shutdown();
        }

    private:
        McpServer server;
    };

} // namespace sky::mcp

REGISTER_MODULE_TAGGED(sky::mcp::McpModule)
