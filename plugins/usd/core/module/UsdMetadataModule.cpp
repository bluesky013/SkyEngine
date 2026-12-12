#include "UsdSdkManifest.generated.h"
#include <usd/UsdTypes.h>

#include <core/logger/Logger.h>
#include <filesystem>
#include <framework/interface/IModule.h>
#include <framework/platform/PlatformBase.h>
#include <fstream>
#include <string>

namespace sky::usd {

    namespace {
        bool MatchesSdkManifest(const std::filesystem::path &path)
        {
            std::ifstream file(path, std::ios::binary);
            if (!file.is_open()) {
                return false;
            }
            for (const auto expected : detail::SDK_MANIFEST) {
                char value = 0;
                if (!file.get(value) || static_cast<unsigned char>(value) != expected) {
                    return false;
                }
            }
            char extra = 0;
            file.get(extra);
            return file.eof() && !file.bad();
        }
    } // namespace

    class UsdMetadataModule final : public IModule {
    public:
        void RegisterMeta() override
        {
        }

        bool Init(const StartArguments &) override
        {
            const auto *platform = Platform::Get();
            if (!platform->GetImpl()) {
                LOG_E("SkyUsd.Metadata", "USD resources require an initialized host platform");
                return false;
            }
            const auto root = platform->GetBundlePath();
            if (root.empty()) {
                LOG_E("SkyUsd.Metadata", "USD resources require a host bundle directory");
                return false;
            }
            const auto resources = (std::filesystem::path(root) / SKY_USD_RESOURCE_SUBDIR).string();
            const auto manifest  = std::filesystem::path(resources).parent_path().parent_path() / "sdk-manifest.json";
            if (!MatchesSdkManifest(manifest)) {
                LOG_E("SkyUsd.Metadata", "USD SDK manifest does not match the compiled tool configuration");
                return false;
            }
            const auto result = InitializeSdkResources(Environment::Get(), resources);
            if (!result) {
                LOG_E("SkyUsd.Metadata", "USD SDK resources failed: %s (%s)", result.message.c_str(), result.path.c_str());
                return false;
            }
            return true;
        }
    };

} // namespace sky::usd

REGISTER_MODULE_TAGGED(sky::usd::UsdMetadataModule)
