//
// Created by blues on 2024/6/21.
//

#include <framework/asset/AssetBuilderManager.h>

#include "AssetBuildGuard.h"
#include <core/file/FileIO.h>
#include <core/file/FileUtil.h>
#include <core/file/MultiFileSystem.h>
#include <core/platform/Platform.h>
#include <core/thread/ThreadDispatcher.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetEvent.h>
#include <framework/asset/AssetExecutor.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/SerializationContext.h>

#include <algorithm>

namespace sky {

    namespace {

        AssetSourcePtr MakeBuildSource(const AssetSourcePtr &source)
        {
            AssetSourcePtr copy = new AssetSourceInfo;
            copy->uuid          = source->uuid;
            copy->revision      = source->revision;
            copy->path          = source->path;
            copy->name          = source->name;
            copy->ext           = source->ext;
            copy->mount         = source->mount;
            return copy;
        }

        // Raises the build-finished event on the main thread and invokes the caller's completion directly.
        void EmitBuildResult(const AssetBuildResult &result, const AssetBuilderManager::BuildCompletion &onFinished)
        {
            ThreadDispatcher::Get()->PostToMain([result]() { AssetEvent::BroadCast(result.uuid, &IAssetEvent::OnAssetBuildFinished, result); });
            if (onFinished) {
                onFinished(result);
            }
        }

        AssetBuildResult MakeBuildFailure(const Uuid &uuid, const std::string &target, const std::string &error)
        {
            AssetBuildResult result = {};
            result.uuid             = uuid;
            result.target           = target;
            result.retCode          = AssetBuildRetCode::FAILED;
            result.error            = error;
            return result;
        }

        ProductStatus CaptureExtraInputs(const std::vector<std::string> &paths, std::string &out)
        {
            std::string fingerprint;
            for (const auto &path : paths) {
                std::vector<uint8_t> bytes;
                if (!ReadBin(FilePath(path), bytes)) {
                    return {ProductError::Stale, "Additional cook input file is missing or unreadable: " + path};
                }
                AppendBuildKey(fingerprint, path);
                AppendBuildKey(fingerprint, std::to_string(BuildInputHash(bytes)));
            }
            out = std::move(fingerprint);
            return {};
        }

    } // namespace

    AssetBuilderManager::~AssetBuilderManager() = default;

    AssetBuilder *AssetBuilderManager::QueryBuilder(const std::string &ext) const
    {
        std::shared_lock<std::shared_mutex> lock(builderMutex);
        const auto                          iter = assetBuilderMap.find(ext);
        return iter == assetBuilderMap.end() ? nullptr : iter->second;
    }

    std::vector<std::string> AssetBuilderManager::GetExtensions() const
    {
        std::shared_lock<std::shared_mutex> lock(builderMutex);
        std::vector<std::string>            extensions;
        extensions.reserve(assetBuilderMap.size());
        for (const auto &[ext, builder] : assetBuilderMap) {
            extensions.push_back(ext);
        }
        return extensions;
    }

    bool AssetBuilderManager::HasBuilder(const std::string &ext) const
    {
        return QueryBuilder(ext) != nullptr;
    }

    std::vector<std::pair<std::string, std::string>> AssetBuilderManager::GetBuilderSettings(const std::string      &ext,
                                                                                             const ProductBundleKey &bundle) const
    {
        std::lock_guard<std::mutex>         cfgLock(*configMutex);
        std::shared_lock<std::shared_mutex> lock(builderMutex);
        const auto                          iter = assetBuilderMap.find(ext);
        return iter != assetBuilderMap.end() && iter->second != nullptr ? iter->second->DescribeSettings(bundle)
                                                                        : std::vector<std::pair<std::string, std::string>>{};
    }

    std::vector<std::pair<std::string, std::string>>
    AssetBuilderManager::GetBuilderSettings(const std::string &ext, const ProductBundleKey &bundle, const BuildSettingsOverride &override) const
    {
        std::lock_guard<std::mutex>         cfgLock(*configMutex);
        std::shared_lock<std::shared_mutex> lock(builderMutex);
        const auto                          iter = assetBuilderMap.find(ext);
        return iter != assetBuilderMap.end() && iter->second != nullptr ? iter->second->DescribeSettings(bundle, override)
                                                                        : std::vector<std::pair<std::string, std::string>>{};
    }

    const TypeInfoRT *AssetBuilderManager::GetBuilderSettingsType(const std::string &ext) const
    {
        std::shared_lock<std::shared_mutex> lock(builderMutex);
        const auto                          iter = assetBuilderMap.find(ext);
        return iter != assetBuilderMap.end() && iter->second != nullptr ? iter->second->GetSettingsType() : nullptr;
    }

    Any AssetBuilderManager::MakeBuilderSettings(const std::string &ext, const ProductBundleKey &bundle, const BuildSettingsOverride &override) const
    {
        std::lock_guard<std::mutex>         cfgLock(*configMutex);
        std::shared_lock<std::shared_mutex> lock(builderMutex);
        const auto                          iter = assetBuilderMap.find(ext);
        return iter != assetBuilderMap.end() && iter->second != nullptr ? iter->second->MakeSettings(bundle, override) : Any{};
    }

    BuildSettingsOverride AssetBuilderManager::DiffBuilderSettings(const std::string &ext, const ProductBundleKey &bundle, const Any &edited) const
    {
        std::lock_guard<std::mutex>         cfgLock(*configMutex);
        std::shared_lock<std::shared_mutex> lock(builderMutex);
        const auto                          iter = assetBuilderMap.find(ext);
        return iter != assetBuilderMap.end() && iter->second != nullptr ? iter->second->DiffSettings(bundle, edited) : BuildSettingsOverride{};
    }

    void AssetBuilderManager::SetEngineFs(const NativeFileSystemPtr &fs)
    {
        std::lock_guard<std::mutex> lock(*configMutex);
        engineFs = fs;
    }

    void AssetBuilderManager::SetInterMediateFs(const NativeFileSystemPtr &fs)
    {
        std::lock_guard<std::mutex> lock(*configMutex);
        intermediateFs = fs;
    }

    bool AssetBuilderManager::SetWorkSpaceFs(const NativeFileSystemPtr &fs)
    {
        if (!fs) {
            return false;
        }
        const auto    productFs      = fs->CreateSubSystem("products", true);
        const auto    projectConfigs = fs->CreateSubSystem("configs", false);
        NativeFileSystemPtr engineRoot;
        {
            std::lock_guard<std::mutex> lock(*configMutex);
            engineRoot = engineFs;
        }
        const auto    engineConfigs = engineRoot ? engineRoot->CreateSubSystem("configs", false) : FileSystemPtr{};
        auto          configs       = new MultiFileSystem();
        FileSystemPtr configFs      = configs;
        if (projectConfigs) {
            configs->AddFileSystem(projectConfigs);
        }
        if (engineConfigs) {
            configs->AddFileSystem(engineConfigs);
        }
        const auto findCookConfig = [](const FileSystemPtr &root) -> FilePtr {
            if (!root) {
                return {};
            }
            auto file = root->OpenFile("asset_cook.jsonc");
            return file ? file : root->OpenFile("asset_build_presets.json");
        };
        auto file = findCookConfig(projectConfigs);
        if (!file) {
            file = findCookConfig(engineConfigs);
        }
        CookConfig parsed;
        if (file) {
            std::string text;
            if (!file->ReadString(text) || !parsed.Parse(text)) {
                return false;
            }
        }
        {
            std::lock_guard<std::mutex> lock(*configMutex);
            workSpaceFs = fs;
        }
        LoadBuildConfigs(configFs);
        SetCookConfig(parsed);

        auto *am      = AssetManager::Get();
        auto  bundles = parsed.GetBundles();
        if (bundles.empty()) {
            bundles.emplace_back("common");
        }
        for (const auto &bundle : bundles) {
            const auto bundleFs = productFs->CreateSubSystem(bundle, true);
            am->AddAssetProductBundle(new AssetProductBundle(bundleFs, bundle));
        }
        am->SetCookRunner(nullptr);
        return true;
    }

    void AssetBuilderManager::RegisterBuilder(AssetBuilder *builder)
    {
        if (builder == nullptr) {
            return;
        }
        std::unique_lock<std::shared_mutex> lock(builderMutex);
        assetBuilders.emplace_back(builder);
        const auto &extensions = builder->GetExtensions();
        for (const auto &ext : extensions) {
            assetBuilderMap[ext] = assetBuilders.back().get();
        }
    }

    void AssetBuilderManager::LoadBuildConfigs(const FileSystemPtr &fs)
    {
        AssetExecutor::Get()->WaitForAll();
        std::lock_guard<std::mutex>         cfgLock(*configMutex);
        std::shared_lock<std::shared_mutex> bLock(builderMutex);
        configRevision->fetch_add(1, std::memory_order_acq_rel);
        configInputs = {FilePath("asset_cook.jsonc"), FilePath("asset_build_presets.json")};
        for (const auto &builder : assetBuilders) {
            for (const auto &file : builder->ConfigurationFiles()) {
                if (std::find(configInputs.begin(), configInputs.end(), file) == configInputs.end()) {
                    configInputs.push_back(file);
                }
            }
        }
        std::sort(configInputs.begin(), configInputs.end(), [](const auto &a, const auto &b) { return a.GetStr() < b.GetStr(); });
        const std::vector<NativeFileSystemPtr> roots{engineFs, workSpaceFs};
        std::string                            before;
        std::string                            after;
        const auto                             captured = CaptureCookConfiguration(roots, configInputs, before);
        for (auto &builder : assetBuilders) {
            builder->LoadConfig(fs);
        }
        const auto checked      = CaptureCookConfiguration(roots, configInputs, after);
        loadedConfigFilesValid  = captured && checked && before == after;
        loadedConfigFingerprint = std::move(after);
    }

    void AssetBuilderManager::UnRegisterBuilder(AssetBuilder *builder)
    {
        if (builder == nullptr) {
            return;
        }
        // Detach from lookup map first so no new cook tasks acquire this builder,
        // drain all in-flight tasks, then destroy the builder object.
        {
            std::unique_lock<std::shared_mutex> lock(builderMutex);
            for (auto iter = assetBuilderMap.begin(); iter != assetBuilderMap.end();) {
                if (iter->second == builder) {
                    iter = assetBuilderMap.erase(iter);
                } else {
                    ++iter;
                }
            }
        }
        AssetExecutor::Get()->WaitForAll();
        std::unique_lock<std::shared_mutex> lock(builderMutex);
        const auto iter = std::find_if(assetBuilders.begin(), assetBuilders.end(), [builder](const auto &val) { return builder == val.get(); });
        if (iter != assetBuilders.end()) {
            assetBuilders.erase(iter);
        }
    }

    ProductStatus AssetBuilderManager::PrepareRequest(const Uuid &uuid, const std::string &target, AssetBuildRequest &out, AssetDataBase *database)
    {
        auto             *db = database ? database : AssetDataBase::Get();
        AssetBuildRequest request;
        if (const auto status = db->PrepareBuildInput(uuid, request); !status) {
            return status;
        }
        struct ConfigGuard final : AssetPublicationGuard {
            std::shared_ptr<const AssetPublicationGuard> source;
            std::shared_ptr<std::atomic<uint64_t>>       revision;
            uint64_t                                     expected = 0;
            std::shared_ptr<std::mutex>                  mutex;
            std::vector<NativeFileSystemPtr>             roots;
            std::vector<FilePath>                        inputs;
            std::string                                  fingerprint;
            std::vector<std::string>                     extraInputs;
            std::string                                  extraFingerprint;
            ProductStatus                                CheckConfiguration() const
            {
                if (revision->load(std::memory_order_acquire) != expected) {
                    return {ProductError::Stale, "Cook configuration changed"};
                }
                std::string current;
                if (const auto status = CaptureCookConfiguration(roots, inputs, current); !status) {
                    return status;
                }
                if (current != fingerprint) {
                    return {ProductError::Stale, "Cook configuration files changed; reload presets"};
                }
                if (!extraInputs.empty()) {
                    std::string currentExtra;
                    if (const auto status = CaptureExtraInputs(extraInputs, currentExtra); !status) {
                        return status;
                    }
                    if (currentExtra != extraFingerprint) {
                        return {ProductError::Stale, "Additional cook input files changed"};
                    }
                }
                return {};
            }
            ProductStatus CheckSource(const Uuid &id, const FileSystemPtr &fs, const FilePath &path) const override
            {
                if (const auto status = CheckConfiguration(); !status) {
                    return status;
                }
                return source->CheckSource(id, fs, path);
            }
            ProductStatus Acquire(std::unique_ptr<AssetPublicationScope> &scope) const override
            {
                struct Scope final : AssetPublicationScope {
                    std::unique_lock<std::mutex>           lock;
                    std::unique_ptr<AssetPublicationScope> source;
                    explicit Scope(std::mutex &m) : lock(m)
                    {
                    }
                };
                auto held = std::make_unique<Scope>(*mutex);
                if (const auto status = CheckConfiguration(); !status) {
                    return status;
                }
                auto result = source->Acquire(held->source);
                if (result && revision->load(std::memory_order_acquire) != expected) {
                    scope.reset();
                    return {ProductError::Stale, "Cook configuration changed"};
                }
                if (result) {
                    scope = std::move(held);
                }
                return result;
            }
        };
        const auto guard = std::make_shared<ConfigGuard>();
        guard->source    = request.publication;
        guard->revision  = configRevision;
        guard->mutex     = configMutex;
        std::vector<std::pair<std::string, std::string>> settings;
        {
            std::lock_guard<std::mutex>         cfgLock(*configMutex);
            std::shared_lock<std::shared_mutex> bLock(builderMutex);
            if (!loadedConfigFilesValid) {
                return {ProductError::Stale, "Cook presets changed while loading; reload presets"};
            }
            guard->expected    = configRevision->load(std::memory_order_acquire);
            guard->roots       = {engineFs, workSpaceFs};
            guard->inputs      = configInputs;
            guard->fingerprint = loadedConfigFingerprint;
            request.target   = target;
            request.bundle   = config.ResolveBundleForTarget(target);
            const auto bIter = assetBuilderMap.find(request.assetInfo->ext);
            const std::string domain = (bIter != assetBuilderMap.end() && bIter->second != nullptr)
                                           ? std::string(bIter->second->QueryType(request.assetInfo->ext))
                                           : std::string{};
            request.settings = config.GetEffectiveTargetSettings(request.cookJson, target, domain);
            if (bIter != assetBuilderMap.end() && bIter->second != nullptr) {
                settings = bIter->second->DescribeSettings(request.bundle, request.settings);
            }
        }
        {
            std::shared_lock<std::shared_mutex> bLock(builderMutex);
            const auto                          bIter = assetBuilderMap.find(request.assetInfo->ext);
            if (bIter != assetBuilderMap.end() && bIter->second != nullptr) {
                const auto snapshot = db->CaptureSource(uuid);
                if (!snapshot.filesystem || !snapshot.source || snapshot.source->path != request.assetInfo->path) {
                    return {ProductError::Stale, "Cook source changed before additional inputs were collected"};
                }
                std::vector<std::string> extra;
                if (!bIter->second->CollectAdditionalInputFiles(snapshot.filesystem, request.assetInfo->path, extra)) {
                    return {ProductError::IOError, "Failed to collect additional cook input files"};
                }
                std::sort(extra.begin(), extra.end());
                extra.erase(std::unique(extra.begin(), extra.end()), extra.end());
                if (!extra.empty()) {
                    if (const auto status = CaptureExtraInputs(extra, guard->extraFingerprint); !status) {
                        return status;
                    }
                    guard->extraInputs = std::move(extra);
                }
            }
        }
        if (const auto status = guard->CheckConfiguration(); !status) {
            return status;
        }
        AppendBuildKey(request.inputFingerprint, guard->fingerprint);
        if (!guard->extraFingerprint.empty()) {
            AppendBuildKey(request.inputFingerprint, guard->extraFingerprint);
        }
        AppendBuildKey(request.inputFingerprint, request.target);
        AppendBuildKey(request.inputFingerprint, request.bundle);
        std::sort(settings.begin(), settings.end());
        for (const auto &[key, value] : settings) {
            AppendBuildKey(request.inputFingerprint, key);
            AppendBuildKey(request.inputFingerprint, value);
        }
        for (const auto &[key, value] : request.settings) {
            AppendBuildKey(request.inputFingerprint, key);
            AppendBuildKey(request.inputFingerprint, value);
        }
        request.publication   = guard;
        request.localRevision = std::to_string(guard->expected) + ":" + std::to_string(request.sourceRevision);
        out                   = std::move(request);
        return {};
    }

    void AssetBuilderManager::BuildRequest(const Uuid &uuid, const std::string &target, BuildCompletion onFinished)
    {
        Uuid owner;
        if (!AssetDataBase::Get()->GetOwner(uuid, owner)) {
            EmitBuildResult(MakeBuildFailure(uuid, target, "source or generated child is unavailable"), onFinished);
            return;
        }
        if (owner != uuid) {
            BuildRequest(owner, target, [this, uuid, target, onFinished = std::move(onFinished)](const AssetBuildResult &ownerResult) {
                auto result = ownerResult;
                result.uuid = uuid;
                if (result.retCode == AssetBuildRetCode::SUCCESS &&
                    (!AssetDataBase::Get()->Exists(uuid) || !AssetManager::Get()->HasProduct(uuid, GetCookConfig().ResolveBundleForTarget(target)))) {
                    result = MakeBuildFailure(uuid, target, "owner cook did not produce the requested child");
                }
                EmitBuildResult(result, onFinished);
            });
            return;
        }
        AssetBuildRequest request;
        if (const auto status = PrepareRequest(uuid, target, request); !status) {
            EmitBuildResult(MakeBuildFailure(uuid, target, status.Describe()), onFinished);
            return;
        }
        BuildRequest(request, std::move(onFinished));
    }

    void AssetBuilderManager::BuildRequest(const AssetBuildRequest &request, BuildCompletion onFinished)
    {
        if (!request.assetInfo) {
            EmitBuildResult(MakeBuildFailure({}, request.target, "cook request has no source"), onFinished);
            return;
        }

        const auto key = request.assetInfo->uuid.ToString() + "#" + request.target + "#" + request.inputFingerprint + "#" + request.localRevision;
        {
            std::lock_guard<std::mutex> lock(pendingMutex);
            const auto [entry, inserted] = pendingBuilds.try_emplace(key);
            if (onFinished) {
                entry->second.emplace_back(std::move(onFinished));
            }
            if (!inserted) {
                return;
            }
        }
        const auto executionKey = key + "#" + Uuid::Create().ToString();
        auto       build        = request;
        build.assetInfo         = MakeBuildSource(request.assetInfo);
        AssetExecutor::Get()->PushCookTask(executionKey, [this, request = std::move(build), key]() {
            AssetBuildResult result = {};
            result.uuid             = request.assetInfo->uuid;
            result.target           = request.target;
            AssetBuilder *builder   = QueryBuilder(request.assetInfo->ext);
            if (builder == nullptr) {
                result = MakeBuildFailure(request.assetInfo->uuid, request.target, "no builder for extension '" + request.assetInfo->ext + "'");
            } else {
                std::unique_ptr<AssetPublicationScope> scope;
                const auto                             status = request.publication ? request.publication->Acquire(scope) : ProductStatus{};
                scope.reset();
                if (!status) {
                    result = MakeBuildFailure(result.uuid, result.target, status.Describe());
                } else {
                    builder->Request(request, result);
                }
            }
            if (result.retCode == AssetBuildRetCode::SUCCESS && request.publication) {
                std::unique_ptr<AssetPublicationScope> scope;
                if (const auto status = request.publication->Acquire(scope); !status) {
                    result = MakeBuildFailure(result.uuid, result.target, status.Describe());
                }
            }
            if (result.retCode == AssetBuildRetCode::SUCCESS) {
                if (const bool published = AssetDataBase::Get()->SetBuildDependencies(request); request.publication && !published) {
                    result = MakeBuildFailure(result.uuid, result.target, "Cook source changed before dependency publication");
                }
            }
            std::vector<BuildCompletion> subscribers;
            {
                std::lock_guard<std::mutex> lock(pendingMutex);
                const auto                  found = pendingBuilds.find(key);
                if (found != pendingBuilds.end()) {
                    subscribers = std::move(found->second);
                    pendingBuilds.erase(found);
                }
            }
            EmitBuildResult(result, [&subscribers](const AssetBuildResult &completed) {
                for (const auto &subscriber : subscribers) {
                    subscriber(completed);
                }
            });
        });
    }

    void AssetBuilderManager::RequestCook(const Uuid &uuid, const std::string &target, BuildCompletion onFinished)
    {
        BuildRequest(uuid, target, std::move(onFinished));
    }

} // namespace sky
