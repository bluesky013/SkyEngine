//
// Created by blues on 2026/10/3.
//

#include "ProductAudit.h"
#include <content/scene/SceneInterchange.h>
#include <content/scene/SceneStage.h>
#include <core/cmdline/CmdParser.h>
#include <core/file/FileIO.h>
#include <core/hash/Sha256.h>
#include <core/file/MultiFileSystem.h>
#include <core/logger/Logger.h>
#include <framework/application/Application.h>
#include <framework/application/ModuleManifest.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetDependencyProvider.h>
#include <framework/asset/AssetExecutor.h>
#include <framework/asset/AssetManager.h>
#include <framework/asset/CookCache.h>
#include <framework/asset/JsonLines.h>
#include <framework/asset/ProductIndex.h>
#include <framework/asset/SourceGroup.h>
#include <framework/platform/PlatformBase.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace sky;

namespace {

    const char *TAG = "AssetTool";

    void PrintUsage(FILE *stream)
    {
        std::fprintf(stream,
                     "Usage: AssetTool <mode> [options]\n"
                     "\n"
                     "Modes (specify one):\n"
                     "  --cook-all                     Cook all project sources in topological waves (incremental + orphan GC)\n"
                     "  --cook-ids <uuid1,uuid2,...>   Cook specific source UUIDs\n"
                     "  --export-scene <scene.world>   Export a native layered scene via registered export plugin\n"
                     "  --audit-products <manifest>    Verify a staged package asset-roots.json without source access\n"
                     "  --dump-index <product.idx>     Inspect a binary SPDI v1 product.idx file\n"
                     "  -m, --migrate                  Seed legacy (bundle, path) UUIDs into source manifests\n"
                     "  -h, --help                     Print this help message\n"
                     "\n"
                     "Options:\n"
                     "  -p, --project <dir>            Project workspace directory\n"
                     "  -e, --engine <dir>             Engine root directory\n"
                     "  -i, --intermediate <dir>       Intermediate directory (default: <project>/Intermediate)\n"
                     "  --target <name>                Target platform / quality tier (alias: --platform)\n"
                     "  --bundles <b1,b2,...>          Restrict cooking to the listed product bundles\n"
                     "  --ddc-dir <dir>                Shared DDC root directory (default: $SKY_DDC_PATH)\n"
                     "  --ddc-max-mb <MB>              Local DDC LRU size quota in MiB (0 = unlimited)\n"
                     "  --cook-profile <file.json>     Write JSON cook timing & cache telemetry report\n"
                     "  --format <id>                  Export format ID (default: usd)\n"
                     "  --output <path>                Destination path for --export-scene\n"
                     "  --flatten                      Export a single flattened file instead of preserving layers\n"
                     "  --no-meshes                    Skip standard geometry export during --export-scene\n"
                     "  --no-materials                 Skip standard material export during --export-scene\n"
                     "  --include-custom-components    Also emit engine sky:comp:* attributes during --export-scene\n");
    }

    std::vector<std::string> SplitCsv(const std::string &csv)
    {
        std::vector<std::string> out;
        std::stringstream        ss(csv);
        std::string              item;
        while (std::getline(ss, item, ',')) {
            while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) {
                item.erase(item.begin());
            }
            while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) {
                item.pop_back();
            }
            if (!item.empty()) {
                out.push_back(std::move(item));
            }
        }
        return out;
    }

    int DumpProductIndexFile(const std::string &pathStr)
    {
        std::vector<uint8_t> bytes;
        if (!ReadBin(FilePath(pathStr), bytes)) {
            std::fprintf(stderr, "AssetTool: failed to read product index '%s'\n", pathStr.c_str());
            return 1;
        }
        ProductIndex index;
        if (!index.Parse(bytes)) {
            std::fprintf(stderr, "AssetTool: invalid SPDI v1 product index '%s'\n", pathStr.c_str());
            return 1;
        }
        const auto records = index.ToRecords();
        std::printf("SPDI v1 index '%s': %zu entries\n", pathStr.c_str(), records.size());
        for (const auto &rec : records) {
            std::printf("  %s  %s\n", rec.uuid.ToString().c_str(), rec.path.c_str());
        }
        return 0;
    }

    class AssetToolApplication : public Application {
    public:
        bool MigrateRequested() const
        {
            return migrate;
        }
        bool CookAllRequested() const
        {
            return cookAll;
        }
        const std::vector<std::string> &CookIds() const
        {
            return cookIds;
        }
        const std::string &CookTargetName() const
        {
            return targetName;
        }
        const std::unordered_set<std::string> &BundleFilter() const
        {
            return bundleFilter;
        }
        const std::string &AuditManifest() const
        {
            return auditManifest;
        }
        const std::string &ProjectPath() const
        {
            return projectPath;
        }
        const std::string &ExportScenePath() const
        {
            return exportScenePath;
        }
        const std::string &ExportFormat() const
        {
            return exportFormat;
        }
        const std::string &ExportOutput() const
        {
            return exportOutput;
        }
        bool ExportFlatten() const
        {
            return exportFlatten;
        }
        bool ExportMeshes() const
        {
            return !exportNoMeshes;
        }
        bool ExportMaterials() const
        {
            return !exportNoMaterials;
        }
        bool ExportCustomComponents() const
        {
            return exportIncludeCustomComponents;
        }
        const std::string &StatisticsOutput() const
        {
            return statisticsOutput;
        }
        const std::string &SourcePrefix() const
        {
            return sourcePrefix;
        }
        const std::string &SharedDdcDir() const
        {
            return sharedDdcDir;
        }
        uint64_t LocalDdcMaxMb() const
        {
            return localDdcMaxMb;
        }
        const std::string &CookProfileOutput() const
        {
            return cookProfileOutput;
        }

    protected:
        void ParseStartArgs() override
        {
            CmdOptions options("AssetTool", "SkyEngine stateless batch asset cook & audit CLI");
            options.allow_unrecognised_options();
            options.add_options()("audit-products", "Verify a staged package asset-roots.json without source access or cook", CmdValue<std::string>())(
                "dump-index", "Inspect a binary SPDI v1 product.idx file", CmdValue<std::string>())(
                "mesh-statistics", "Export producer-owned statistics after successful cook", CmdValue<std::string>())(
                "source-prefix", "Restrict cook-all to a logical source directory", CmdValue<std::string>())(
                "p,project", "Project Directory", CmdValue<std::string>())("e,engine", "Engine Directory", CmdValue<std::string>())(
                "i,intermediate", "Intermediate Directory", CmdValue<std::string>())(
                "m,migrate", "Seed legacy (bundle, path) UUIDs into every source manifest")("cook-all", "Cook all project sources for --target/--platform")(
                "cook-ids", "Comma-separated source UUIDs to cook", CmdValue<std::string>())("target", "Target name / platform", CmdValue<std::string>())(
                "platform", "Target platform alias for --target", CmdValue<std::string>())("bundles", "Comma-separated product bundles to cook",
                                                                                           CmdValue<std::string>())(
                "ddc-dir", "Shared DDC root directory (default: $SKY_DDC_PATH)", CmdValue<std::string>())(
                "ddc-max-mb", "Local DDC LRU size quota in MiB", CmdValue<std::string>())(
                "cook-profile", "Output JSON cook timing and cache telemetry report", CmdValue<std::string>())(
                "export-scene", "Native layered .world scene to export", CmdValue<std::string>())(
                "format", "Export format ID (e.g. usd)", CmdValue<std::string>())("output", "Output path for scene export",
                                                                                  CmdValue<std::string>())(
                "flatten", "Export flattened single-file scene")("no-meshes", "Skip mesh geometry export")(
                "no-materials", "Skip material export")("include-custom-components", "Include custom sky:comp:* attributes")("h,help", "Print usage");

            std::vector<const char *> argv(arguments.args.begin(), arguments.args.end());
            if (argv.empty() || (argv.front() != nullptr && argv.front()[0] == '-')) {
                argv.insert(argv.begin(), "AssetTool");
            }
            auto result = options.parse(static_cast<int32_t>(argv.size()), argv.data());
            if (result.count("project") != 0u) {
                projectPath = result["project"].as<std::string>();
            }
            if (result.count("engine") != 0u) {
                enginePath = result["engine"].as<std::string>();
            }
            if (result.count("intermediate") != 0u) {
                intermediatePath = result["intermediate"].as<std::string>();
            }
            if (result.count("target") != 0u) {
                targetName = result["target"].as<std::string>();
            } else if (result.count("platform") != 0u) {
                targetName = result["platform"].as<std::string>();
            }
            if (result.count("bundles") != 0u) {
                for (auto &b : SplitCsv(result["bundles"].as<std::string>())) {
                    bundleFilter.insert(std::move(b));
                }
            }
            if (result.count("cook-ids") != 0u) {
                cookIds = SplitCsv(result["cook-ids"].as<std::string>());
            }
            migrate = result.count("migrate") != 0u;
            cookAll = result.count("cook-all") != 0u;
            if (result.count("audit-products") != 0u) {
                auditManifest = result["audit-products"].as<std::string>();
            }
            if (result.count("export-scene") != 0u) {
                exportScenePath = result["export-scene"].as<std::string>();
            }
            if (result.count("format") != 0u) {
                exportFormat = result["format"].as<std::string>();
            }
            if (result.count("output") != 0u) {
                exportOutput = result["output"].as<std::string>();
            }
            exportFlatten                 = result.count("flatten") != 0u;
            exportNoMeshes                = result.count("no-meshes") != 0u;
            exportNoMaterials             = result.count("no-materials") != 0u;
            exportIncludeCustomComponents = result.count("include-custom-components") != 0u;
            if (result.count("mesh-statistics") != 0u) {
                statisticsOutput = result["mesh-statistics"].as<std::string>();
            }
            if (result.count("source-prefix") != 0u) {
                sourcePrefix = result["source-prefix"].as<std::string>();
            }
            if (result.count("ddc-dir") != 0u) {
                sharedDdcDir = result["ddc-dir"].as<std::string>();
            } else if (const char *envDdc = std::getenv("SKY_DDC_PATH"); envDdc != nullptr && envDdc[0] != '\0') {
                sharedDdcDir = envDdc;
            }
            if (result.count("ddc-max-mb") != 0u) {
                const std::string raw = result["ddc-max-mb"].as<std::string>();
                char             *end = nullptr;
                const auto        val = std::strtoull(raw.c_str(), &end, 10);
                if (end != raw.c_str() && *end == '\0') {
                    localDdcMaxMb = static_cast<uint64_t>(val);
                }
            }
            if (result.count("cook-profile") != 0u) {
                cookProfileOutput = result["cook-profile"].as<std::string>();
            }
        }

        bool LoadConfigs() override
        {
            const bool audit = !auditManifest.empty();
#if !SKY_DEVELOP
            if (!audit) {
                LOG_E(TAG, "This AssetTool build supports product audit only; cook requires SKY_DEVELOP");
                return false;
            }
#endif
            const std::string root = audit ? Platform::Get()->GetBundlePath() : enginePath;
            const std::string path = root + (audit ? "/configs/modules_asset_audit.json" : "/configs/modules_asset_tool.json");
            std::string       json;
            if (root.empty() || !ReadString(path, json)) {
                LOG_E(TAG, "Cannot read module manifest: %s", path.c_str());
                return false;
            }
            auto selection = ParseModuleManifest(json);
            if (const auto *error = std::get_if<std::string>(&selection)) {
                LOG_E(TAG, "Invalid module manifest %s: %s", path.c_str(), error->c_str());
                return false;
            }
            for (const auto &module : std::get<std::vector<ModuleInfo>>(selection)) {
                if (!moduleManager->RegisterModule(module)) {
                    return false;
                }
            }
            return true;
        }

        bool PreInit() override
        {
            if (!auditManifest.empty()) {
                return true;
            }
            if (projectPath.empty() || enginePath.empty()) {
                LOG_E(TAG, "AssetTool requires --project and --engine");
                return false;
            }

            const std::string intermediate = intermediatePath.empty() ? (projectPath + "/Intermediate") : intermediatePath;

            const NativeFileSystemPtr workFs   = new NativeFileSystem(projectPath);
            const NativeFileSystemPtr engineFs = new NativeFileSystem(enginePath);

            AssetManager::Get()->SetWorkFileSystem(workFs);
            AssetDataBase::Get()->SetEngineFs(engineFs);
            AssetDataBase::Get()->SetWorkSpaceFs(workFs->CreateSubSystem("assets", true));
            AssetManager::Get()->SetSourceCatalog(AssetDataBase::Get());

            // Configure engine and intermediate roots BEFORE SetWorkSpaceFs parses cook presets.
            AssetBuilderManager::Get()->SetEngineFs(engineFs);
            AssetBuilderManager::Get()->SetInterMediateFs(new NativeFileSystem(intermediate));
            if (!AssetBuilderManager::Get()->SetWorkSpaceFs(workFs)) {
                LOG_E(TAG, "Failed to read asset cook configuration");
                return false;
            }
            return true;
        }

        void PostInit() override
        {
            if (!auditManifest.empty()) {
                return;
            }
            auto                       *builders = AssetBuilderManager::Get();
            CounterPtr<MultiFileSystem> configs  = new MultiFileSystem();
            configs->AddFileSystem(builders->GetWorkSpaceFs()->CreateSubSystem("configs", false));
            configs->AddFileSystem(builders->GetEngineFs()->CreateSubSystem("configs", false));
            builders->LoadBuildConfigs(configs);
        }

    private:
        std::string                     projectPath;
        std::string                     enginePath;
        std::string                     intermediatePath;
        std::string                     targetName;
        std::unordered_set<std::string> bundleFilter;
        std::vector<std::string>        cookIds;
        std::string                     auditManifest;
        std::string                     exportScenePath;
        std::string                     exportFormat;
        std::string                     exportOutput;
        std::string                     statisticsOutput;
        std::string                     sourcePrefix;
        std::string                     sharedDdcDir;
        std::string                     cookProfileOutput;
        uint64_t                        localDdcMaxMb                 = 0;
        bool                            migrate                       = false;
        bool                            cookAll                       = false;
        bool                            exportFlatten                 = false;
        bool                            exportNoMeshes                = false;
        bool                            exportNoMaterials             = false;
        bool                            exportIncludeCustomComponents = false;
    };

    std::vector<Uuid> CollectProductsForSource(AssetDataBase *db, const Uuid &ownerId)
    {
        std::vector<Uuid> products{ownerId};
        db->ForEachGenerated([&](const GeneratedAssetRecord &rec) {
            if (rec.active && rec.owner == ownerId && rec.uuid) {
                products.push_back(rec.uuid);
            }
        });
        return products;
    }

    int RunBatchCook(const AssetToolApplication &app, bool isSubset)
    {
        auto *db         = AssetDataBase::Get();
        auto *builderMgr = AssetBuilderManager::Get();
        auto *am         = AssetManager::Get();

        auto cookConfig = builderMgr->GetCookConfig();
        if (!app.CookTargetName().empty()) {
            cookConfig.SetActivePlatform(app.CookTargetName());
        }
        builderMgr->SetCookConfig(std::move(cookConfig));
        const auto        effectiveCfg   = builderMgr->GetCookConfig();
        const std::string activePlatform = effectiveCfg.GetActivePlatform();

        // Determine source subset (all sources or explicit --cook-ids).
        const auto               allSources = db->GetSources();
        std::unordered_set<Uuid> selectedSources;
        if (isSubset) {
            for (const auto &rawId : app.CookIds()) {
                const Uuid id = Uuid::CreateFromString(rawId);
                if (!id) {
                    LOG_E(TAG, "cook-ids: invalid UUID '%s'", rawId.c_str());
                    return 1;
                }
                Uuid owner;
                if (!db->GetOwner(id, owner)) {
                    LOG_E(TAG, "cook-ids: unknown source UUID '%s'", rawId.c_str());
                    return 1;
                }
                selectedSources.insert(owner);
            }
        } else {
            for (const auto &[id, src] : allSources) {
                if (!app.SourcePrefix().empty() && src) {
                    auto logical = src->path.GetStr();
                    std::replace(logical.begin(), logical.end(), '\\', '/');
                    if (!logical.starts_with(app.SourcePrefix())) {
                        continue;
                    }
                }
                selectedSources.insert(id);
            }
        }

        AssetDependencyGraph graph;
        db->BuildDependencyGraph(graph);
        std::vector<std::vector<Uuid>> waves;
        std::vector<Uuid>              cycleNodes;
        if (!graph.TopologicalWaves(waves, cycleNodes)) {
            std::string list;
            for (const auto &c : cycleNodes) {
                if (!list.empty()) {
                    list += ", ";
                }
                list += c.ToString();
            }
            LOG_E(TAG, "cook aborted: circular source dependencies detected (%s)", list.c_str());
            return 1;
        }

        const auto batchStartTime = std::chrono::steady_clock::now();

        NativeFileSystemPtr workspaceFs = new NativeFileSystem(app.ProjectPath());
        NativeFileSystemPtr sharedDdcFs;
        if (!app.SharedDdcDir().empty()) {
            std::error_code ddcEc;
            std::filesystem::create_directories(app.SharedDdcDir(), ddcEc);
            if (!ddcEc) {
                sharedDdcFs = new NativeFileSystem(app.SharedDdcDir());
            } else {
                LOG_W(TAG, "shared DDC directory '%s' unavailable: %s", app.SharedDdcDir().c_str(), ddcEc.message().c_str());
            }
        }
        CookCache cookCache(workspaceFs, sharedDdcFs);

        std::unordered_set<std::string>                            loadedStates;
        std::map<std::pair<std::string, std::string>, bool>        dirtyStates;
        std::unordered_map<std::string, std::unordered_set<Uuid>>  activeProductsByBundle;
        const bool                                                 hasSubsetFilter = isSubset || !app.SourcePrefix().empty();
        if (!hasSubsetFilter) {
            // Seed all bundles targeted by this run so bundles whose sources were all deleted are still GC'd.
            for (const auto &target : effectiveCfg.GetTargets("", activePlatform)) {
                const std::string bundle = effectiveCfg.ResolveBundleForTarget(target);
                if (app.BundleFilter().empty() || app.BundleFilter().contains(bundle)) {
                    activeProductsByBundle[bundle];
                }
            }
        }
        std::unordered_map<std::string, std::unordered_map<Uuid, std::string>> computedCookKeys; // target -> (sourceUuid -> cookKey)

        const auto ensureStateLoaded = [&](const std::string &target, const std::string &bundle) {
            std::string key = target;
            key.push_back('\0');
            key.append(bundle);
            if (loadedStates.insert(key).second) {
                cookCache.LoadState(target, bundle);
            }
        };

        struct CookProfileEntry {
            std::string uuid;
            std::string path;
            std::string target;
            std::string bundle;
            std::string outcome; // "skip" | "local-ddc" | "shared-ddc" | "cooked" | "failed"
            double      durationMs = 0.0;
        };

        // Build selected-source DAG for ready-queue scheduling (eliminates wave-tail barriers).
        std::unordered_map<Uuid, uint32_t>          inDegree;
        std::unordered_map<Uuid, uint32_t>          initialInDegree;
        std::unordered_map<Uuid, std::vector<Uuid>> dependents;
        for (const auto &uuid : selectedSources) {
            inDegree[uuid] = 0;
        }
        for (const auto &uuid : selectedSources) {
            std::unordered_set<Uuid> uniqueDeps;
            for (const auto &rawDep : graph.Dependencies(uuid)) {
                Uuid depOwner = rawDep;
                db->GetOwner(rawDep, depOwner);
                if (depOwner != uuid && selectedSources.contains(depOwner) && uniqueDeps.insert(depOwner).second) {
                    ++inDegree[uuid];
                    dependents[depOwner].push_back(uuid);
                }
            }
            initialInDegree[uuid] = inDegree[uuid];
        }

        std::vector<Uuid> initialReady;
        for (const auto &[uuid, deg] : inDegree) {
            if (deg == 0) {
                initialReady.push_back(uuid);
            }
        }
        std::sort(initialReady.begin(), initialReady.end(), [](const Uuid &a, const Uuid &b) { return a.ToString() < b.ToString(); });

        std::mutex                                                                    schedMutex;
        std::condition_variable                                                       schedCv;
        std::deque<Uuid>                                                              readyQueue(initialReady.begin(), initialReady.end());
        std::unordered_map<Uuid, uint32_t>                                            remainingTargets;
        std::unordered_map<std::string, std::vector<std::pair<std::string, Uuid>>>    deferredIndexByBundle;
        std::vector<CookProfileEntry>                                                 profileEntries;
        size_t                                                                        inFlightJobs     = 0;
        uint32_t                                                                      cookedCount      = 0;
        uint32_t                                                                      skippedCount     = 0;
        uint32_t                                                                      localReusedCount = 0;
        uint32_t                                                                      sharedReusedCount = 0;
        uint32_t                                                                      failedCount      = 0;
        uint32_t                                                                      resolvedJobs     = 0;

        const auto flushDeferredIndices = [&]() {
            std::unordered_map<std::string, std::vector<std::pair<std::string, Uuid>>> batches;
            {
                std::lock_guard<std::mutex> lock(schedMutex);
                batches.swap(deferredIndexByBundle);
            }
            bool anyCommitted = false;
            for (const auto &[bundle, entries] : batches) {
                if (entries.empty()) {
                    continue;
                }
                if (const auto bundleFs = am->GetBundleFileSystem(bundle)) {
                    if (CookCache::CommitIndexBatch(bundleFs, entries)) {
                        anyCommitted = true;
                    } else {
                        LOG_E(TAG, "cook: failed to commit batched product.idx for bundle '%s'", bundle.c_str());
                        std::lock_guard<std::mutex> lock(schedMutex);
                        ++failedCount;
                    }
                }
            }
            if (anyCommitted) {
                am->RefreshProductIndex();
            }
        };

        const auto markSourceDoneLocked = [&](const Uuid &doneId) {
            if (const auto it = dependents.find(doneId); it != dependents.end()) {
                for (const auto &dep : it->second) {
                    auto degIt = inDegree.find(dep);
                    if (degIt != inDegree.end() && degIt->second > 0) {
                        --degIt->second;
                        if (degIt->second == 0) {
                            readyQueue.push_back(dep);
                        }
                    }
                }
            }
            schedCv.notify_one();
        };

        struct PendingJob {
            AssetSourcePtr src;
            std::string    target;
            std::string    bundle;
            std::string    cookKey;
            bool           isPlatformDependent = false;
            FileSystemPtr  bundleFs;
        };

        for (;;) {
            Uuid uuid;
            {
                std::unique_lock<std::mutex> lock(schedMutex);
                schedCv.wait(lock, [&]() { return !readyQueue.empty() || inFlightJobs == 0; });
                if (readyQueue.empty() && inFlightJobs == 0) {
                    break;
                }
                uuid = readyQueue.front();
                readyQueue.pop_front();
            }

            const auto srcIt = allSources.find(uuid);
            if (srcIt == allSources.end() || !srcIt->second) {
                std::lock_guard<std::mutex> lock(schedMutex);
                markSourceDoneLocked(uuid);
                continue;
            }

            // Ensure any batched product.idx entries from upstream DDC hits are visible before cooking a dependent source.
            if (initialInDegree[uuid] > 0) {
                flushDeferredIndices();
            }

            const auto              &src      = srcIt->second;
            const auto              *builder  = builderMgr->QueryBuilder(src->ext);
            const auto               cookJson = db->GetCookJson(uuid);
            const auto               targets  = effectiveCfg.GetTargets(cookJson, activePlatform);
            std::vector<PendingJob>  toBuild;

            for (const auto &target : targets) {
                const std::string bundle = effectiveCfg.ResolveBundleForTarget(target);
                if (!app.BundleFilter().empty() && !app.BundleFilter().contains(bundle)) {
                    continue;
                }
                {
                    std::lock_guard<std::mutex> lock(schedMutex);
                    ++resolvedJobs;
                    ensureStateLoaded(target, bundle);
                }

                const auto bundleFs = am->GetBundleFileSystem(bundle);
                if (!bundleFs) {
                    LOG_E(TAG, "cook: product bundle '%s' (target '%s') is not registered", bundle.c_str(), target.c_str());
                    std::lock_guard<std::mutex> lock(schedMutex);
                    ++failedCount;
                    profileEntries.push_back({uuid.ToString(), src->path.GetStr(), target, bundle, "failed", 0.0});
                    continue;
                }

                const auto  t0                = std::chrono::steady_clock::now();
                std::string cookKey;
                const bool  platformDependent = builder ? builder->IsPlatformDependent() : false;
                if (builder != nullptr) {
                    const auto           snapshot = db->CaptureSource(uuid);
                    std::vector<uint8_t> sourceBytes;
                    if (snapshot.filesystem && snapshot.source) {
                        if (const auto f = snapshot.filesystem->OpenFile(snapshot.source->path)) {
                            f->ReadBin(sourceBytes);
                        }
                    }
                    CookKeyInput keyIn;
                    keyIn.sourceUuid          = uuid;
                    keyIn.builderId           = src->ext;
                    keyIn.builderVersion      = builder->GetVersion();
                    keyIn.isPlatformDependent = platformDependent;
                    keyIn.target              = target;
                    const std::string domain           = std::string(builder->QueryType(src->ext));
                    const auto        overrideSettings = effectiveCfg.GetEffectiveTargetSettings(cookJson, target, domain);
                    for (const auto &[k, v] : builderMgr->GetBuilderSettings(src->ext, bundle, overrideSettings)) {
                        keyIn.effectiveSettings[k] = v;
                    }
                    for (const auto &[k, v] : overrideSettings) {
                        keyIn.effectiveSettings[k] = v;
                    }
                    keyIn.sourceBytes        = sourceBytes;
                    bool extraInputsComplete = true;
                    if (snapshot.filesystem && snapshot.source) {
                        std::vector<std::string> extraFiles;
                        if (builder->CollectAdditionalInputFiles(snapshot.filesystem, snapshot.source->path, extraFiles)) {
                            for (const auto &ef : extraFiles) {
                                std::vector<uint8_t> extraBytes;
                                if (ReadBin(FilePath(ef), extraBytes)) {
                                    keyIn.extraInputSha256.emplace_back(ef, CookCache::Sha256Hex(extraBytes));
                                } else {
                                    extraInputsComplete = false;
                                    break;
                                }
                            }
                        } else {
                            extraInputsComplete = false;
                        }
                    }
                    {
                        std::lock_guard<std::mutex> lock(schedMutex);
                        const auto                 &keyMap = computedCookKeys[target];
                        for (const auto &depId : src->dependencies) {
                            Uuid depOwner = depId;
                            db->GetOwner(depId, depOwner);
                            const auto kIt = keyMap.find(depOwner);
                            keyIn.directDepCookKeys.emplace_back(depId, kIt != keyMap.end() ? kIt->second : std::string{});
                        }
                    }
                    if (extraInputsComplete) {
                        cookKey = CookCache::ComputeCookKey(keyIn);
                    }
                }

                // 1. Incremental cache hit check (fast 64B SPRD v2 header check).
                if (!cookKey.empty() && cookCache.CanSkip(target, bundle, uuid, cookKey, bundleFs)) {
                    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                    std::lock_guard<std::mutex> lock(schedMutex);
                    CookStateEntry              entry;
                    if (cookCache.GetEntry(target, bundle, uuid, entry)) {
                        for (const auto &pid : entry.productUuids) {
                            activeProductsByBundle[bundle].insert(pid);
                        }
                    }
                    computedCookKeys[target][uuid] = cookKey;
                    ++skippedCount;
                    profileEntries.push_back({uuid.ToString(), src->path.GetStr(), target, bundle, "skip", ms});
                    continue;
                }

                // 2. Tiered DDC reuse (local workspace -> shared DDC; supports both portable and platform-dependent products).
                if (!cookKey.empty()) {
                    std::vector<Uuid>                         reusedProducts;
                    CookCacheHitTier                          hitTier = CookCacheHitTier::NONE;
                    std::vector<std::pair<std::string, Uuid>> localIndexBatch;
                    if (cookCache.TryReuseObjects(cookKey, bundleFs, reusedProducts, src->path.GetStr(), uuid, &hitTier, &localIndexBatch)) {
                        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                        std::lock_guard<std::mutex> lock(schedMutex);
                        auto                       &bundleBatch = deferredIndexByBundle[bundle];
                        bundleBatch.insert(bundleBatch.end(), localIndexBatch.begin(), localIndexBatch.end());
                        cookCache.PutEntry(target, bundle, {uuid, cookKey, reusedProducts});
                        dirtyStates[{target, bundle}] = true;
                        for (const auto &pid : reusedProducts) {
                            activeProductsByBundle[bundle].insert(pid);
                        }
                        computedCookKeys[target][uuid] = cookKey;
                        if (hitTier == CookCacheHitTier::SHARED) {
                            ++sharedReusedCount;
                        } else {
                            ++localReusedCount;
                        }
                        ++skippedCount;
                        profileEntries.push_back({uuid.ToString(), src->path.GetStr(), target, bundle,
                                                  hitTier == CookCacheHitTier::SHARED ? "shared-ddc" : "local-ddc", ms});
                        continue;
                    }
                }

                toBuild.push_back({src, target, bundle, cookKey, platformDependent, bundleFs});
            }

            if (toBuild.empty()) {
                std::lock_guard<std::mutex> lock(schedMutex);
                markSourceDoneLocked(uuid);
                continue;
            }

            {
                std::lock_guard<std::mutex> lock(schedMutex);
                remainingTargets[uuid] = static_cast<uint32_t>(toBuild.size());
                inFlightJobs += toBuild.size();
            }

            for (auto &job : toBuild) {
                const auto jobStart = std::chrono::steady_clock::now();
                builderMgr->BuildRequest(job.src->uuid, job.target, [&, job, uuid, jobStart](const AssetBuildResult &res) {
                    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - jobStart).count();
                    const bool   ok = (res.retCode == AssetBuildRetCode::SUCCESS || res.retCode == AssetBuildRetCode::SKIPPED);
                    std::vector<Uuid> products;
                    if (ok) {
                        products = CollectProductsForSource(db, job.src->uuid);
                        if (!job.cookKey.empty()) {
                            cookCache.StoreObjects(job.cookKey, products, job.bundleFs);
                        }
                    } else {
                        LOG_E(TAG, "cook-all: failed '%s' target '%s': %s", job.src->path.GetStr().c_str(), job.target.c_str(), res.error.c_str());
                    }

                    std::lock_guard<std::mutex> lock(schedMutex);
                    if (ok) {
                        for (const auto &pid : products) {
                            activeProductsByBundle[job.bundle].insert(pid);
                        }
                        if (!job.cookKey.empty()) {
                            cookCache.PutEntry(job.target, job.bundle, {job.src->uuid, job.cookKey, products});
                            dirtyStates[{job.target, job.bundle}]       = true;
                            computedCookKeys[job.target][job.src->uuid] = job.cookKey;
                        }
                        ++cookedCount;
                        profileEntries.push_back({uuid.ToString(), job.src->path.GetStr(), job.target, job.bundle, "cooked", ms});
                    } else {
                        ++failedCount;
                        profileEntries.push_back({uuid.ToString(), job.src->path.GetStr(), job.target, job.bundle, "failed", ms});
                    }
                    --inFlightJobs;
                    auto remIt = remainingTargets.find(uuid);
                    if (remIt != remainingTargets.end() && remIt->second > 0) {
                        --remIt->second;
                        if (remIt->second == 0) {
                            markSourceDoneLocked(uuid);
                        }
                    } else {
                        schedCv.notify_one();
                    }
                });
            }
        }

        AssetExecutor::Get()->WaitForAll();
        flushDeferredIndices();
        const uint32_t reusedCount = localReusedCount + sharedReusedCount;

        for (const auto &[tb, dirty] : dirtyStates) {
            if (dirty) {
                cookCache.SaveState(tb.first, tb.second);
            }
        }

        if (app.LocalDdcMaxMb() > 0) {
            const auto prune = cookCache.PruneLocalCacheLru(app.LocalDdcMaxMb() * 1024ull * 1024ull);
            if (prune.removedEntries > 0) {
                LOG_I(TAG, "ddc-lru: evicted %u entries (%.2f MiB reclaimed, %.2f MiB remaining)", prune.removedEntries,
                      static_cast<double>(prune.reclaimedBytes) / (1024.0 * 1024.0),
                      static_cast<double>(prune.remainingBytes) / (1024.0 * 1024.0));
            }
        }

        if (!app.CookProfileOutput().empty()) {
            const double totalWallMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - batchStartTime).count();
            std::sort(profileEntries.begin(), profileEntries.end(),
                      [](const CookProfileEntry &a, const CookProfileEntry &b) { return a.durationMs > b.durationMs; });
            rapidjson::StringBuffer                    sb;
            rapidjson::Writer<rapidjson::StringBuffer> w(sb);
            w.StartObject();
            w.Key("platform");
            w.String(activePlatform.c_str(), static_cast<rapidjson::SizeType>(activePlatform.size()));
            w.Key("totalWallMs");
            w.Double(totalWallMs);
            w.Key("counts");
            w.StartObject();
            w.Key("cooked");
            w.Uint(cookedCount);
            w.Key("skipped");
            w.Uint(skippedCount);
            w.Key("localDdcHit");
            w.Uint(localReusedCount);
            w.Key("sharedDdcHit");
            w.Uint(sharedReusedCount);
            w.Key("failed");
            w.Uint(failedCount);
            w.EndObject();
            w.Key("entries");
            w.StartArray();
            for (const auto &e : profileEntries) {
                w.StartObject();
                w.Key("uuid");
                w.String(e.uuid.c_str(), static_cast<rapidjson::SizeType>(e.uuid.size()));
                w.Key("path");
                w.String(e.path.c_str(), static_cast<rapidjson::SizeType>(e.path.size()));
                w.Key("target");
                w.String(e.target.c_str(), static_cast<rapidjson::SizeType>(e.target.size()));
                w.Key("bundle");
                w.String(e.bundle.c_str(), static_cast<rapidjson::SizeType>(e.bundle.size()));
                w.Key("outcome");
                w.String(e.outcome.c_str(), static_cast<rapidjson::SizeType>(e.outcome.size()));
                w.Key("durationMs");
                w.Double(e.durationMs);
                w.EndObject();
            }
            w.EndArray();
            w.EndObject();

            const std::filesystem::path profilePath(app.CookProfileOutput());
            std::error_code             profEc;
            const auto parent = profilePath.parent_path().empty() ? std::filesystem::current_path(profEc) : profilePath.parent_path();
            if (!profEc && !profilePath.parent_path().empty()) {
                std::filesystem::create_directories(parent, profEc);
            }
            if (!profEc && !profilePath.filename().empty()) {
                FileSystemPtr profileFs = new NativeFileSystem(FilePath(parent));
                if (const auto written = SaveAtomic(profileFs, FilePath(profilePath.filename()), std::string(sb.GetString(), sb.GetSize()));
                    !written) {
                    LOG_W(TAG, "cook-profile: failed to write '%s': %s", app.CookProfileOutput().c_str(), written.status.message.c_str());
                }
            }
        }

        if (!isSubset && !selectedSources.empty() && resolvedJobs == 0) {
            LOG_E(TAG, "cook-all: %zu source(s) found but 0 cook targets resolved for target/platform '%s'", selectedSources.size(),
                  activePlatform.c_str());
            return 1;
        }

        uint32_t reclaimedFiles = 0;
        uint32_t reclaimedIdx   = 0;
        if (!hasSubsetFilter && failedCount == 0) {
            for (const auto &[bundle, activeIds] : activeProductsByBundle) {
                if (const auto bundleFs = am->GetBundleFileSystem(bundle)) {
                    const auto gc = CookCache::ReclaimOrphanProducts(bundleFs, activeIds);
                    reclaimedFiles += gc.removedProductFiles;
                    reclaimedIdx += gc.removedIndexEntries;
                    if (gc.removedIndexEntries > 0) {
                        am->RefreshProductIndex();
                    }
                }
            }
        }

        if (!app.StatisticsOutput().empty() && failedCount == 0) {
            rapidjson::Document statistics(rapidjson::kArrayType);
            for (const auto &uuid : selectedSources) {
                const auto srcIt = allSources.find(uuid);
                if (srcIt == allSources.end() || !srcIt->second)
                    continue;
                const auto &src      = srcIt->second;
                const auto *builder  = builderMgr->QueryBuilder(src->ext);
                const auto  cookJson = db->GetCookJson(uuid);
                for (const auto &target : effectiveCfg.GetTargets(cookJson, activePlatform)) {
                    AssetBuildRequest captured;
                    if (const auto status = builderMgr->PrepareRequest(uuid, target, captured); !status) {
                        LOG_E(TAG, "statistics: preparation failed: %s", status.Describe().c_str());
                        ++failedCount;
                        continue;
                    }
                    std::string report;
                    const auto  status = builder ? builder->InspectProductStatistics(captured, report) : ProductStatus{ProductError::Unsupported, {}};
                    if (status.error == ProductError::Unsupported)
                        continue;
                    if (!status) {
                        LOG_E(TAG, "statistics: %s", status.Describe().c_str());
                        ++failedCount;
                        continue;
                    }
                    rapidjson::Document value;
                    value.Parse(report.data(), report.size());
                    if (value.HasParseError() || !value.IsObject()) {
                        LOG_E(TAG, "statistics: invalid producer report");
                        ++failedCount;
                        continue;
                    }
                    auto            &allocator = value.GetAllocator();
                    rapidjson::Value configurations(rapidjson::kArrayType);
                    bool             valid = true;
                    for (const auto &relative : builder->ConfigurationFiles()) {
                        const auto           filePath = FilePath("configs") / relative;
                        const bool           project  = builderMgr->GetWorkSpaceFs()->FileExist(filePath);
                        const auto           root     = project ? builderMgr->GetWorkSpaceFs() : builderMgr->GetEngineFs();
                        const auto           file     = root ? root->OpenFile(filePath) : FilePtr{};
                        std::vector<uint8_t> bytes;
                        if (!file || !file->ReadBin(bytes)) {
                            valid = false;
                            break;
                        }
                        const auto  digest = Sha256(bytes);
                        std::string hash;
                        for (const auto byte : digest) {
                            hash += "0123456789abcdef"[byte >> 4];
                            hash += "0123456789abcdef"[byte & 15];
                        }
                        rapidjson::Value configuration(rapidjson::kObjectType);
                        const auto       path = (project ? std::string{} : std::string("@engine/")) + filePath.GetStr();
                        configuration.AddMember("path", rapidjson::Value(path.c_str(), allocator), allocator);
                        configuration.AddMember("sha256", rapidjson::Value(hash.c_str(), allocator), allocator);
                        configurations.PushBack(configuration, allocator);
                    }
                    if (!valid) {
                        LOG_E(TAG, "statistics: configuration snapshot failed");
                        ++failedCount;
                        continue;
                    }
                    std::unique_ptr<AssetPublicationScope> statisticsScope;
                    if (const auto pubStatus = captured.publication->Acquire(statisticsScope); !pubStatus) {
                        LOG_E(TAG, "statistics: %s", pubStatus.Describe().c_str());
                        ++failedCount;
                        continue;
                    }
                    value.AddMember("configurationFiles", configurations, allocator);
                    rapidjson::Value copied;
                    copied.CopyFrom(value, statistics.GetAllocator());
                    statistics.PushBack(copied, statistics.GetAllocator());
                }
            }
            if (statistics.Empty()) {
                LOG_E(TAG, "statistics: no supported mesh products matched the request");
                ++failedCount;
            } else if (failedCount == 0) {
                rapidjson::StringBuffer                    buffer;
                rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
                statistics.Accept(writer);
                const std::filesystem::path path(app.StatisticsOutput());
                std::error_code             error;
                const auto                  parent = path.parent_path().empty() ? std::filesystem::current_path(error) : path.parent_path();
                if (!error && !path.parent_path().empty())
                    std::filesystem::create_directories(parent, error);
                if (error || path.filename().empty()) {
                    LOG_E(TAG, "statistics: invalid output path");
                    ++failedCount;
                } else {
                    FileSystemPtr outputFs = new NativeFileSystem(FilePath(parent));
                    const auto    written  = SaveAtomic(outputFs, FilePath(path.filename()), std::string(buffer.GetString(), buffer.GetSize()));
                    if (!written) {
                        LOG_E(TAG, "statistics: output write failed: %s", written.status.message.c_str());
                        ++failedCount;
                    }
                }
            }
        }

        LOG_I(TAG,
              "cook-all: %u product(s), %u failed for platform '%s' (%u skipped, %u portable reused, %u orphan file(s) / %u index entry(ies) reclaimed)",
              cookedCount, failedCount, activePlatform.c_str(), skippedCount, reusedCount, reclaimedFiles, reclaimedIdx);
        return failedCount == 0 ? 0 : 1;
    }

    int RunSceneExport(const AssetToolApplication &app)
    {
        const std::string format = app.ExportFormat().empty() ? std::string("usd") : app.ExportFormat();
        const auto        exporter = scene::SceneInterchangeRegistry::Get()->FindExporter(format);
        if (!exporter) {
            LOG_E(TAG, "export-scene: no scene exporter registered for format '%s' (ensure its export module is enabled)", format.c_str());
            return 1;
        }
        if (app.ExportOutput().empty()) {
            LOG_E(TAG, "export-scene requires --output <path>");
            return 1;
        }
        std::unique_ptr<scene::SceneStage> stage;
        if (const auto status = scene::SceneStage::Open(app.ExportScenePath(), stage); !status) {
            LOG_E(TAG, "export-scene: failed to open '%s': %s", app.ExportScenePath().c_str(), status.message.c_str());
            return 1;
        }
        scene::SceneExportOptions options;
        options.outputPath             = app.ExportOutput();
        options.mode                   = app.ExportFlatten() ? scene::SceneExportMode::FLATTENED : scene::SceneExportMode::LAYERED;
        options.exportMeshes           = app.ExportMeshes();
        options.exportMaterials        = app.ExportMaterials();
        options.exportCustomComponents = app.ExportCustomComponents();
        options.projectDirectory       = app.ProjectPath();

        const auto result = exporter->ExportStage(*stage, options);
        for (const auto &warn : result.warnings) {
            LOG_W(TAG, "export-scene warning: %s", warn.c_str());
        }
        if (!result.ok) {
            LOG_E(TAG, "export-scene failed: %s", result.error.c_str());
            return 1;
        }
        LOG_I(TAG, "export-scene: exported %zu file(s) to '%s'", result.writtenFiles.size(), options.outputPath.c_str());
        return 0;
    }

} // namespace

int main(int argc, char **argv)
{
    // Handle zero-init CLI inspection/help modes before platform or module initialization.
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-h") == 0 || std::strcmp(argv[i], "--help") == 0) {
            PrintUsage(stdout);
            return 0;
        }
        if (std::strcmp(argv[i], "--dump-index") == 0) {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "AssetTool: --dump-index requires a file path\n");
                return 1;
            }
            return DumpProductIndexFile(argv[i + 1]);
        }
    }

    Logger::SetOutputStream(stderr);
    if (argc >= 2 && (std::string_view(argv[1]) == "--publish-source-group" || std::string_view(argv[1]) == "--recover-source-group")) {
        if (argc != 3) {
            LOG_E(TAG, "Source group operation requires exactly one path");
            return 1;
        }
        const auto result = std::string_view(argv[1]) == "--publish-source-group"
                                ? PublishSourceGroupRequest(FilePath(argv[2]))
                                : RecoverSourceGroup(FileSystemPtr(new NativeFileSystem(FilePath(argv[2]))));
        if (!result)
            LOG_E(TAG, "%s", result.Describe().c_str());
        else
            LOG_I(TAG, "Source group operation completed");
        return result ? 0 : 1;
    }

    Platform *platform = Platform::Get();
    if (!platform->Init({})) {
        return 1;
    }

    AssetToolApplication app;
    if (!app.Init(argc, argv)) {
        return 1;
    }

    if (!app.AuditManifest().empty()) {
        const auto status = AuditPackagedProducts(app.AuditManifest());
        if (!status) {
            LOG_E(TAG, "package audit failed: %s", status.message.c_str());
        } else {
            LOG_I(TAG, "package dependency closure verified without source access");
        }
        return status ? 0 : 1;
    }

    const bool hasMode = app.MigrateRequested() || app.CookAllRequested() || !app.CookIds().empty() || !app.ExportScenePath().empty();
    if (!hasMode) {
        PrintUsage(stderr);
        return 1;
    }

    if (const auto error = AssetDataBase::Get()->Load(); !error.Complete()) {
        if (!error.errors.empty())
            LOG_E(TAG, "asset scan failed at '%s': %s", error.errors.front().path.GetStr().c_str(), error.errors.front().code.message().c_str());
        else
            LOG_E(TAG, "asset scan skipped %zu blocked directories; resolve pending publication before cook", error.blockedDirs.size());
        return 1;
    }

    if (!app.ExportScenePath().empty()) {
        return RunSceneExport(app);
    }

    if (app.MigrateRequested()) {
        if (const auto report = AssetDataBase::Get()->MigrateLegacyIdentity(); !report.Complete()) {
            if (!report.errors.empty()) {
                LOG_E(TAG, "identity migration scan failed at '%s': %s", report.errors.front().path.GetStr().c_str(),
                      report.errors.front().code.message().c_str());
            } else {
                LOG_E(TAG, "identity migration skipped %zu blocked directories", report.blockedDirs.size());
            }
            return 1;
        }
        LOG_I(TAG, "legacy identity migration complete");
        return 0;
    }

    if (app.CookAllRequested()) {
        return RunBatchCook(app, false);
    }

    if (!app.CookIds().empty()) {
        return RunBatchCook(app, true);
    }

    PrintUsage(stderr);
    return 1;
}
