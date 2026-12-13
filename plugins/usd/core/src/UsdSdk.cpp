#include <usd/UsdTypes.h>

#include <core/environment/Environment.h>
#include <core/environment/Singleton.h>

#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <pxr/base/plug/plugin.h>
#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/errorMark.h>

namespace sky::usd {
    namespace {
        namespace fs = std::filesystem;
        using namespace pxr;

        class SdkState final : public Singleton<SdkState> {
        public:
            std::mutex  mutex;
            std::string directory;
        };

        bool ContainsPath(const fs::path &root, const fs::path &path)
        {
            const auto relative = path.lexically_relative(root);
            return !relative.empty() && !relative.is_absolute() && *relative.begin() != "..";
        }

        Status ValidateRegistry(const std::string &directory)
        {
            const char *customPath = std::getenv("SKY_USD_PLUGINPATH_NAME");
            const char *legacyPath = std::getenv("PXR_PLUGINPATH_NAME");
            if ((customPath && *customPath) || (legacyPath && *legacyPath)) {
                return {Error::SDK_NOT_READY, directory, "External USD plugin search paths are not allowed"};
            }
            std::error_code ec;
            const auto      root = fs::canonical(directory, ec);
            if (ec || !fs::is_regular_file(root / "plugInfo.json", ec) || ec) {
                return {Error::SDK_NOT_READY, directory, "SDK plugInfo.json is missing"};
            }
            auto &registry = PlugRegistry::GetInstance();
            registry.RegisterPlugins(root.generic_string());
            const auto extraRoot = fs::canonical(root.parent_path().parent_path() / "plugin/usd", ec);
            if (ec) {
                return {Error::SDK_NOT_READY, directory, "SDK shader resource directory is missing"};
            }
            registry.RegisterPlugins(extraRoot.generic_string());
            const auto plugins = registry.GetAllPlugins();
            if (plugins.empty()) {
                return {Error::SDK_NOT_READY, directory, "SDK plugin registry is empty"};
            }
            for (const auto &plugin : plugins) {
                if (!plugin) {
                    return {Error::SDK_NOT_READY, directory, "Invalid SDK plugin"};
                }
                const auto resource = fs::canonical(plugin->GetResourcePath(), ec);
                if (ec || (!ContainsPath(root, resource) && !ContainsPath(extraRoot, resource))) {
                    return {Error::SDK_NOT_READY, plugin->GetName(), "Plugin resources are outside the fixed SDK deployment"};
                }
            }
            if (!registry.GetPluginWithName("usdGeom") || !registry.GetPluginWithName("usdShade") || !registry.GetPluginWithName("usdLux")) {
                return {Error::SDK_NOT_READY, directory, "Required SDK schema resources are missing"};
            }
            return {};
        }
    } // namespace

    std::string GetSdkIdentity()
    {
        return SKY_USD_SDK_ID;
    }

    Status CheckSdkReady()
    {
        if (!Environment::IsAttached()) {
            return {Error::SDK_NOT_READY, {}, "Host Environment is not attached"};
        }
        auto                       *state = SdkState::Get();
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->directory.empty()) {
            return {Error::SDK_NOT_READY, {}, "InitializeSdkResources must succeed before opening a stage"};
        }
        return {};
    }

    Status InitializeSdkResources(Environment *environment, const std::string &pluginDirectory)
    {
        if (environment == nullptr || (Environment::IsAttached() && Environment::Get() != environment)) {
            return {Error::SDK_NOT_READY, pluginDirectory, "SDK initialization requires the original host Environment owner"};
        }
        if (!Environment::IsAttached()) {
            Environment::Attach(environment);
        }
        auto                       *state = SdkState::Get();
        std::lock_guard<std::mutex> lock(state->mutex);
        TfErrorMark                 mark;
        Status                      status = ValidateRegistry(pluginDirectory);
        if (status && !mark.IsClean()) {
            status = {Error::SDK_NOT_READY, pluginDirectory, "OpenUSD reported diagnostics during plugin registration"};
        }
        mark.Clear();
        if (status) {
            state->directory = pluginDirectory;
        } else {
            state->directory.clear();
        }
        return status;
    }
} // namespace sky::usd
