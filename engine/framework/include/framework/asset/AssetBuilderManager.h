//
// Created by blues on 2024/6/21.
//

#pragma once

#include <core/environment/Singleton.h>
#include <framework/asset/AssetBuilder.h>
#include <framework/asset/AssetCommon.h>
#include <framework/asset/AssetExecutor.h>
#include <framework/asset/AssetProduct.h>
#include <framework/asset/CookConfig.h>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

namespace sky {

    class AssetDataBase;

    class AssetBuilderManager : public Singleton<AssetBuilderManager> {
    public:
        AssetBuilderManager() = default;
        ~AssetBuilderManager() override;

        [[nodiscard]] bool SetWorkSpaceFs(const NativeFileSystemPtr &fs);
        void               SetEngineFs(const NativeFileSystemPtr &fs);
        void               SetInterMediateFs(const NativeFileSystemPtr &fs);

        const NativeFileSystemPtr &GetEngineFs() const
        {
            return engineFs;
        }
        const NativeFileSystemPtr &GetWorkSpaceFs() const
        {
            return workSpaceFs;
        }

        void RegisterBuilder(AssetBuilder *builder);
        void UnRegisterBuilder(AssetBuilder *builder);

        void LoadBuildConfigs(const FileSystemPtr &fs);

        // onFinished (optional) runs on the cook-pool thread after the result is broadcast.
        using BuildCompletion = std::function<void(const AssetBuildResult &result)>;

        ProductStatus PrepareRequest(const Uuid &uuid, const std::string &target, AssetBuildRequest &out, AssetDataBase *database = nullptr);
        void          BuildRequest(const AssetBuildRequest &request, BuildCompletion onFinished = {});
        void          BuildRequest(const Uuid &uuid, const std::string &target, BuildCompletion onFinished = {});

        // Single async entry point for cooking one (uuid, target) on the cook pool.
        void RequestCook(const Uuid &uuid, const std::string &target, BuildCompletion onFinished = {});

        // Unified cook/build configuration (targets, bundles, presets, distributions).
        CookConfig GetCookConfig() const
        {
            std::lock_guard<std::mutex> lock(*configMutex);
            return config;
        }
        void SetCookConfig(CookConfig c)
        {
            std::lock_guard<std::mutex> lock(*configMutex);
            config = std::move(c);
            configRevision->fetch_add(1, std::memory_order_acq_rel);
        }

        AssetBuilder            *QueryBuilder(const std::string &ext) const;
        std::vector<std::string> GetExtensions() const;
        bool                     HasBuilder(const std::string &ext) const;

        std::vector<std::pair<std::string, std::string>> GetBuilderSettings(const std::string &ext, const ProductBundleKey &bundle) const;
        std::vector<std::pair<std::string, std::string>>
        GetBuilderSettings(const std::string &ext, const ProductBundleKey &bundle, const BuildSettingsOverride &override) const;

        const TypeInfoRT     *GetBuilderSettingsType(const std::string &ext) const;
        Any                   MakeBuilderSettings(const std::string &ext, const ProductBundleKey &bundle, const BuildSettingsOverride &override) const;
        BuildSettingsOverride DiffBuilderSettings(const std::string &ext, const ProductBundleKey &bundle, const Any &edited) const;

    private:
        mutable std::shared_mutex                       builderMutex;
        std::vector<std::unique_ptr<AssetBuilder>>      assetBuilders;
        std::unordered_map<std::string, AssetBuilder *> assetBuilderMap;

        NativeFileSystemPtr                                           engineFs;
        NativeFileSystemPtr                                           workSpaceFs;
        NativeFileSystemPtr                                           intermediateFs;
        std::shared_ptr<std::atomic<uint64_t>>                        configRevision = std::make_shared<std::atomic<uint64_t>>(1);
        std::vector<FilePath>                                         configInputs{FilePath("asset_cook.jsonc"), FilePath("asset_build_presets.json")};
        std::string                                                   loadedConfigFingerprint;
        bool                                                          loadedConfigFilesValid = true;
        CookConfig                                                    config;
        std::shared_ptr<std::mutex>                                   configMutex = std::make_shared<std::mutex>();
        std::mutex                                                    pendingMutex;
        std::unordered_map<std::string, std::vector<BuildCompletion>> pendingBuilds;
    };

} // namespace sky
