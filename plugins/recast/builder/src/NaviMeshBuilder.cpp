//
// Created on 2026/09/21.
//

#include <builder/navigation/NaviMeshBuilder.h>

#include <navigation/INavigationSystem.h>
#include <navigation/NaviMeshAsset.h>
#include <navigation/NaviMeshFactory.h>
#include <navigation/NaviMeshGenerator.h>
#include <navigation/NaviMeshSource.h>
#include <recast/NavigationSubSystemConfig.h>

#include <content/assets/WorldAsset.h>
#include <content/assets/WorldSource.h>
#include <core/async/Task.h>
#include <core/file/FileSystem.h>
#include <core/name/Name.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/world/Actor.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/World.h>
#include <framework/world/WorldDesc.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace sky::builder {

    namespace {
        std::string LowerExtension(const std::string &path)
        {
            std::string ext = std::filesystem::path(path).extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return ext;
        }

        bool SanitizeNavigationConfig(Any &configAny, std::string &error)
        {
            ai::NavigationSubSystemConfig config;
            if (configAny) {
                const auto *authored = configAny.GetAsConst<ai::NavigationSubSystemConfig>();
                if (!authored) {
                    error = "Unexpected navigation config type in the source world";
                    return false;
                }
                config = *authored;
            }
            config.navMeshAsset = {};
            config.streaming    = false;
            configAny           = Any(std::in_place_type<ai::NavigationSubSystemConfig>, config);
            return true;
        }

        // Instantiate only runtime-available components and subsystems (e.g. Transform, Physics, Navigation)
        // so headless AssetTool can bake scenes containing render/audio metadata-only components without Aurora.Render.
        bool InstantiateNavigationBuildWorld(const WorldAssetData &cookedData, WorldPtr &outWorld, std::string &error)
        {
            WorldCookInput decoded;
            if (!DecodeWorldData(cookedData, decoded, error)) {
                return false;
            }

            const auto *factory = ComponentFactory::Get();
            for (auto &actor : decoded.actors) {
                std::erase_if(actor.components, [&](const WorldCookComponent &comp) { return factory->Find(comp.componentType) == nullptr; });
            }

            auto             &registry = WorldSubSystemRegistry::Get();
            const std::string navName(ai::INavigationSystem::NAME.data());
            std::erase_if(decoded.subSystems, [&](const WorldCookSubSystem &entry) {
                return entry.name != navName && !registry.IsRegistered(Name(entry.name.c_str()));
            });

            auto found = std::find_if(decoded.subSystems.begin(), decoded.subSystems.end(),
                                      [&](const WorldCookSubSystem &entry) { return entry.name == navName; });
            if (found == decoded.subSystems.end()) {
                decoded.subSystems.push_back(
                    {navName, true, Any(std::in_place_type<ai::NavigationSubSystemConfig>, ai::NavigationSubSystemConfig{})});
            } else {
                found->enabled = true;
                if (!SanitizeNavigationConfig(found->config, error)) {
                    return false;
                }
            }

            WorldAssetData sanitized;
            if (!CookWorldData(decoded, sanitized, error)) {
                return false;
            }
            return InstantiateWorldAsset(sanitized, outWorld, error);
        }

        bool LoadWorldFromCookedProduct(const std::string        &sceneRel,
                                        const AssetBuildRequest  &request,
                                        WorldPtr                 &outWorld,
                                        std::string              &error)
        {
            auto *db      = AssetDataBase::Get();
            auto *manager = AssetManager::Get();

            Uuid           sceneUuid;
            AssetSourcePtr sceneInfo = db->FindAsset(FilePath(sceneRel));
            if (sceneInfo && sceneInfo->uuid) {
                sceneUuid = sceneInfo->uuid;
            } else {
                sceneUuid = manager->ResolveAssetPath(sceneRel, AssetLoadPolicy::ProductsOnly);
            }
            if (!sceneUuid) {
                error = "Referenced non-.world scene must be registered or cooked as a World asset";
                return false;
            }

            const ProductBundleKey bundleKey = request.bundle.empty() ? request.target : request.bundle;
            AssetProductInspection inspection;
            const auto             inspectStatus = manager->InspectProduct(sceneUuid, bundleKey, inspection);
            if (!inspectStatus) {
                error = "Referenced World scene product is unavailable: " + inspectStatus.Describe();
                return false;
            }
            if (inspection.type != AssetTraits<World>::ASSET_TYPE || !inspection.payload) {
                error = "Referenced scene asset is not a cooked World product";
                return false;
            }

            WorldAssetData cookedData;
            {
                BinaryInputArchive bin(*inspection.payload);
                cookedData.Load(bin);
                if (!cookedData.IsLoadValid()) {
                    error = "Failed to decode cooked World scene: " + cookedData.GetLoadError();
                    return false;
                }
            }

            return InstantiateNavigationBuildWorld(cookedData, outWorld, error);
        }

        bool ResolveScenePathInWorkspace(const FilePath &workspaceRoot, const std::string &sceneRel, FilePath &outPath, std::string &error)
        {
            if (sceneRel.empty()) {
                error = "Navigation source requires a non-empty scene path";
                return false;
            }
            const std::filesystem::path rel(sceneRel);
            if (rel.is_absolute() || rel.has_root_name() || rel.has_root_directory()) {
                error = "Navigation scene path must be workspace-relative";
                return false;
            }
            std::error_code ec;
            const auto      base = std::filesystem::weakly_canonical(std::filesystem::path(workspaceRoot.GetStr()), ec);
            if (ec) {
                error = "Failed to canonicalize workspace root";
                return false;
            }
            const auto candidate = std::filesystem::weakly_canonical(base / rel, ec);
            if (ec) {
                error = "Failed to canonicalize navigation scene path";
                return false;
            }
            const auto relativeBack = std::filesystem::relative(candidate, base, ec);
            if (ec || relativeBack.empty() || relativeBack.is_absolute() || *relativeBack.begin() == "..") {
                error = "Navigation scene path escapes the workspace root";
                return false;
            }
            outPath = FilePath(candidate.string());
            return true;
        }
    } // namespace

    std::string_view NaviMeshBuilder::QueryType(const std::string &) const
    {
        return AssetTraits<ai::NaviMesh>::ASSET_TYPE;
    }

    bool NaviMeshBuilder::CollectAdditionalInputFiles(const FileSystemPtr &fs, const FilePath &path, std::vector<std::string> &outAbsolutePaths) const
    {
        if (!fs) {
            return false;
        }
        auto file = fs->OpenFile(path);
        if (!file) {
            return false;
        }
        auto archive = file->ReadAsArchive();
        if (!archive || !archive->IsOpen()) {
            return false;
        }
        ai::NaviMeshSourceData source;
        JsonInputArchive       json(*archive);
        json.LoadValueObject(source);
        if (!json.GetError().empty() || source.scene.empty()) {
            return false;
        }
        FilePath    scenePath;
        std::string error;
        if (!ResolveScenePathInWorkspace(fs->GetPath(), source.scene, scenePath, error)) {
            return false;
        }
        outAbsolutePaths.push_back(scenePath.GetStr());
        return true;
    }

    void NaviMeshBuilder::Request(const AssetBuildRequest &request, AssetBuildResult &result)
    {
        result.retCode = AssetBuildRetCode::FAILED;
        result.error.clear();
        if (!request.assetInfo || !request.file) {
            result.error = "Navigation cook requires an identified source file";
            return;
        }
        ai::NaviMeshSourceData source;
        {
            auto archive = request.file->ReadAsArchive();
            if (!archive || !archive->IsOpen()) {
                result.error = "Failed to open navigation source file";
                return;
            }
            JsonInputArchive json(*archive);
            json.LoadValueObject(source);
            if (!json.GetError().empty()) {
                result.error = json.GetError();
                return;
            }
        }

        if (source.exportMode >= static_cast<uint32_t>(ai::NaviMeshExportMode::END)) {
            result.error = "Invalid navigation exportMode";
            return;
        }
        if (source.maxTiles == 0 || source.maxTiles > (1U << 20)) {
            result.error = "Invalid navigation maxTiles";
            return;
        }

        const auto workspaceFs = AssetDataBase::Get()->GetWorkSpaceFs();
        if (!workspaceFs) {
            result.error = "Workspace filesystem is unavailable";
            return;
        }

        FilePath scenePath;
        if (!ResolveScenePathInWorkspace(workspaceFs->GetPath(), source.scene, scenePath, result.error)) {
            return;
        }
        std::string normalizedScene;
        if (!NormalizeLogicalPath(source.scene, normalizedScene)) {
            result.error = "Invalid navigation source scene path";
            return;
        }

        auto &registry = WorldSubSystemRegistry::Get();
        if (!registry.IsRegistered(Name(ai::INavigationSystem::NAME.data()))) {
            result.error = "Navigation runtime backend is unavailable";
            return;
        }

        WorldPtr          world;
        const std::string sceneExt = LowerExtension(normalizedScene);
        if (sceneExt == ".world") {
            const auto sceneFile    = workspaceFs->OpenFile(FilePath(normalizedScene));
            auto       sceneArchive = sceneFile ? sceneFile->ReadAsArchive() : IStreamArchivePtr{};
            if (!sceneArchive || !sceneArchive->IsOpen()) {
                result.error = "Referenced navigation scene could not be opened: " + normalizedScene;
                return;
            }
            WorldAssetData cookedData;
            if (!CookWorldJson(*sceneArchive, cookedData, result.error)) {
                return;
            }
            if (!InstantiateNavigationBuildWorld(cookedData, world, result.error)) {
                return;
            }
        } else {
            if (!LoadWorldFromCookedProduct(normalizedScene, request, world, result.error)) {
                return;
            }
        }

        bool prepared = false;
        for (uint32_t stage = 0; stage < 64; ++stage) {
            bool pending = false;
            for (const auto &actor : world->GetActors()) {
                for (const auto &[type, component] : actor->GetComponents()) {
                    std::string error;
                    const auto  state = component->PollWorldPreparation(error);
                    if (state == ComponentPreparation::Failed) {
                        result.error = "Actor '" + actor->GetName() + "', component " + type.ToString() + ": " + error;
                        return;
                    }
                    pending |= state == ComponentPreparation::Preparing;
                }
            }
            if (!pending) {
                prepared = true;
                break;
            }
            // Cooking runs on the cook pool; waiting for that pool here would wait on this request itself.
            AssetExecutor::Get()->WaitForLoads();
        }
        if (!prepared) {
            result.error = "Navigation world exceeded 64 asynchronous attachment stages";
            return;
        }

        auto *navSys = static_cast<ai::INavigationSystem *>(world->GetSubSystem(Name(ai::INavigationSystem::NAME.data())));
        if (navSys == nullptr) {
            result.error = "Navigation world subsystem is unavailable";
            return;
        }

        auto navMesh = navSys->GetNaviMesh();
        if (navMesh == nullptr) {
            result.error = "Navigation mesh is unavailable";
            return;
        }

        ai::NaviAgentConfig agent;
        agent.height   = source.agentHeight;
        agent.radius   = source.agentRadius;
        agent.maxSlope = source.agentMaxSlope;
        agent.maxClimb = source.agentMaxClimb;

        ai::NaviMeshResolution resolution;
        resolution.cellSize   = source.cellSize;
        resolution.cellHeight = source.cellHeight;
        resolution.tileSize   = source.tileSize;

        AABB bounds;
        bounds.min = Vector3(source.boundsMinX, source.boundsMinY, source.boundsMinZ);
        bounds.max = Vector3(source.boundsMaxX, source.boundsMaxY, source.boundsMaxZ);

        navMesh->SetAgentConfig(agent);
        navMesh->SetResolution(resolution);
        navMesh->SetBounds(bounds);
        navMesh->SetMaxSimplificationError(source.maxSimplificationError);
        navMesh->SetMaxTiles(source.maxTiles);

        auto generator = ai::NaviMeshFactory::Get()->CreateGenerator();
        if (generator == nullptr) {
            result.error = "Navigation generator is unavailable";
            return;
        }

        generator->SetExportMode(static_cast<ai::NaviMeshExportMode>(source.exportMode));
        generator->Setup(world);
        generator->StartAsync();
        generator->Wait();
        if (!generator->HasSucceeded()) {
            result.error = std::string(generator->GetError());
            return;
        }

        ai::NaviMeshData data;
        generator->CollectTiles(data);

        auto      *manager = AssetManager::Get();
        const auto asset   = std::static_pointer_cast<Asset<ai::NaviMesh>>(
            manager->CreateBuildAsset(request.assetInfo->uuid, Name(AssetTraits<ai::NaviMesh>::ASSET_TYPE.data())));
        if (!asset) {
            result.error = "Navigation asset handler is unavailable";
            return;
        }
        asset->Data() = std::move(data);
        // Track the source world only as a build-time dependency (not a runtime product dep) to avoid scene <-> navmesh runtime cycles.
        if (const auto sceneAsset = AssetDataBase::Get()->FindAsset("workspace", FilePath(normalizedScene));
            sceneAsset && sceneAsset->uuid != request.assetInfo->uuid) {
            auto &deps = request.assetInfo->dependencies;
            if (std::find(deps.begin(), deps.end(), sceneAsset->uuid) == deps.end()) {
                deps.push_back(sceneAsset->uuid);
            }
        }
        if (const auto saved = manager->SaveAsset(asset, request.bundle.empty() ? request.target : request.bundle, request.publication); !saved) {
            result.error = saved.Describe();
            return;
        }

        result.retCode = AssetBuildRetCode::SUCCESS;
    }

} // namespace sky::builder
