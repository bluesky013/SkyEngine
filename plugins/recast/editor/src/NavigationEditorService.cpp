//
// Created on 2026/10/30.
//

#include <recast/editor/NavigationEditorService.h>

#include <aurora/adaptor/assets/SceneAssets.h>
#include <core/file/FileSystem.h>
#include <core/logger/Logger.h>
#include <core/profile/Profiler.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/extension/EditorActionRegistry.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/world/WorldDesc.h>
#include <navigation/INavigationSystem.h>
#include <navigation/NaviMeshAsset.h>
#include <navigation/NaviMeshFactory.h>
#include <navigation/NaviMeshSource.h>
#include <recast/NavigationSubSystemConfig.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace sky::ai {
    namespace {
        constexpr const char *BUILD_ACTION      = "navigation.build";
        constexpr const char *SAVE_ACTION       = "navigation.save";
        constexpr const char *CLEAR_ACTION      = "navigation.clear";
        constexpr const char *DEBUG_ACTION      = "navigation.debug";
        constexpr const char *OVERLAY_ID        = "navigation.mesh";
        constexpr const char *OBSTACLE_OVERLAY  = "navigation.obstacles";
        constexpr const char *LINK_OVERLAY      = "navigation.links";
        constexpr const char *AGENT_OVERLAY     = "navigation.agents";
        constexpr float       PI_F              = 3.14159265358979323846f;

        INavigationSystem *Navigation(World *world)
        {
            return world ? static_cast<INavigationSystem *>(world->GetSubSystem(Name(INavigationSystem::NAME.data()))) : nullptr;
        }

        uint64_t EncodeOptionsMask(const NaviDebugDrawOptions &opts)
        {
            return (opts.showNavMesh ? 1ull : 0ull) | (opts.showObstacles ? 2ull : 0ull) | (opts.showOffMeshLinks ? 4ull : 0ull) |
                   (opts.showCrowdAgents ? 8ull : 0ull);
        }

        void AppendAgentCylinder(NaviDebugGeometry &out, const Vector3 &base, float radius, float height, const Vector4 &color)
        {
            constexpr uint32_t segments = 10;
            const Vector3      top      = base + Vector3(0.f, height, 0.f);
            for (uint32_t i = 0; i < segments; ++i) {
                const float   a0 = 2.f * PI_F * static_cast<float>(i) / static_cast<float>(segments);
                const float   a1 = 2.f * PI_F * static_cast<float>(i + 1) / static_cast<float>(segments);
                const Vector3 b0 = base + Vector3(radius * std::cos(a0), 0.f, radius * std::sin(a0));
                const Vector3 b1 = base + Vector3(radius * std::cos(a1), 0.f, radius * std::sin(a1));
                const Vector3 t0 = b0 + Vector3(0.f, height, 0.f);
                const Vector3 t1 = b1 + Vector3(0.f, height, 0.f);
                out.vertices.push_back({b0, color});
                out.vertices.push_back({b1, color});
                out.vertices.push_back({t1, color});
                out.vertices.push_back({b0, color});
                out.vertices.push_back({t1, color});
                out.vertices.push_back({t0, color});
                out.vertices.push_back({top, color});
                out.vertices.push_back({t1, color});
                out.vertices.push_back({t0, color});
            }
        }

        class LayerOverlayAdapter final : public editor::ISceneOverlay {
        public:
            LayerOverlayAdapter(std::shared_ptr<NavigationEditorService> inOwner, NavigationEditorService::OverlayLayer inLayer)
                : owner(std::move(inOwner)), layer(inLayer)
            {
            }
            void Append(aurora::FramePacket &packet, const editor::SceneOverlayContext &context) override
            {
                owner->AppendLayer(layer, packet, context);
            }
            void Retire(aurora::FramePacket &packet) override
            {
                owner->RetireLayer(layer, packet);
            }
            void OnEvent(const aurora::RendererEvent &event) override
            {
                owner->OnLayerEvent(layer, event);
            }
            void OnRendererStopped() override
            {
                owner->OnLayerRendererStopped(layer);
            }

        private:
            std::shared_ptr<NavigationEditorService> owner;
            NavigationEditorService::OverlayLayer    layer;
        };

        bool ValidateRelativeSavePath(const std::string &relPath, std::string &error)
        {
            if (relPath.empty()) {
                error = "Navigation source save path cannot be empty";
                return false;
            }
            const std::filesystem::path p(relPath);
            if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) {
                error = "Navigation source save path must be workspace-relative";
                return false;
            }
            for (const auto &part : p) {
                if (part == "..") {
                    error = "Navigation source save path cannot escape workspace";
                    return false;
                }
            }
            return true;
        }

        bool ResolveWorkspaceRelativeScenePath(const FilePath &workspaceRoot, const std::string &scenePath, std::string &outRel, std::string &error)
        {
            if (scenePath.empty()) {
                error = "Active world has no workspace scene path; save the scene first";
                return false;
            }
            std::error_code             ec;
            const std::filesystem::path base = std::filesystem::weakly_canonical(std::filesystem::path(workspaceRoot.GetStr()), ec);
            if (ec) {
                error = "Failed to canonicalize workspace root";
                return false;
            }
            const std::filesystem::path input(scenePath);
            const std::filesystem::path full =
                input.is_absolute() ? std::filesystem::weakly_canonical(input, ec) : std::filesystem::weakly_canonical(base / input, ec);
            if (ec) {
                error = "Failed to canonicalize active world scene path";
                return false;
            }
            const std::filesystem::path rel = std::filesystem::relative(full, base, ec);
            if (ec || rel.empty() || rel.is_absolute() || *rel.begin() == "..") {
                error = "Active world scene path lies outside the workspace root";
                return false;
            }
            outRel = rel.generic_string();
            return true;
        }

        // Sync authored WorldDesc navigation settings into the live NaviMesh before baking so panel edits take effect immediately.
        bool SyncWorldConfigToMesh(World *world, INavigationSystem *navigation, std::string &outError)
        {
            if (!world || !navigation || !navigation->GetNaviMesh()) {
                return true;
            }
            const WorldDesc *desc = world->GetWorldDesc();
            if (!desc) {
                return true;
            }
            const Name navName(INavigationSystem::NAME.data());
            for (const auto &entry : desc->subSystems) {
                if (entry.name != navName || !entry.config) {
                    continue;
                }
                const auto *cfg = entry.config.GetAsConst<NavigationSubSystemConfig>();
                if (!cfg) {
                    outError = "Unexpected Navigation subsystem config type in active world";
                    return false;
                }
                NaviAgentConfig    agent;
                NaviMeshResolution resolution;
                uint32_t           maxTiles = NaviDefaults::MAX_TILES;
                if (!cfg->MakeSettings(agent, resolution, maxTiles, outError)) {
                    return false;
                }
                auto mesh = navigation->GetNaviMesh();
                mesh->SetAgentConfig(agent);
                mesh->SetResolution(resolution);
                mesh->SetBounds(cfg->GetBuildBounds());
                mesh->SetMaxTiles(maxTiles);
                mesh->SetMaxSimplificationError(cfg->maxSimplificationError);
                return true;
            }
            return true;
        }
    } // namespace

    NavigationEditorService::NavigationEditorService()
    {
        render.SetTint({0.10f, 0.85f, 0.25f, 0.60f});
        obstacleRender.SetTint({0.95f, 0.25f, 0.20f, 0.55f});
        linkRender.SetTint({0.15f, 0.85f, 0.95f, 0.80f});
        agentRender.SetTint({0.25f, 0.55f, 1.00f, 0.75f});
    }

    bool NavigationEditorService::Register()
    {
        const auto self = weak_from_this().lock();
        if (!active || registered || !self || !editor::SceneOverlayRegistry::Get()->Add(OVERLAY_ID, self))
            return false;

        auto *overlays = editor::SceneOverlayRegistry::Get();
        overlays->Add(OBSTACLE_OVERLAY, std::make_shared<LayerOverlayAdapter>(self, OverlayLayer::Obstacles));
        overlays->Add(LINK_OVERLAY, std::make_shared<LayerOverlayAdapter>(self, OverlayLayer::OffMeshLinks));
        overlays->Add(AGENT_OVERLAY, std::make_shared<LayerOverlayAdapter>(self, OverlayLayer::CrowdAgents));

        const auto           weak = weak_from_this();
        editor::EditorAction build;
        build.id      = BUILD_ACTION;
        build.label   = "Build Navigation";
        build.icon    = "navigation-build";
        build.group   = editor::EditorGroup::Navigation;
        build.menu    = editor::EditorMenu::Edit;
        build.submenu = "Navigation";
        build.order   = 0;
        build.enabled = [weak] {
            const auto service = weak.lock();
            return service && service->CanBuild();
        };
        build.invoke = [weak] {
            if (const auto service = weak.lock())
                service->RequestBuild();
        };
        editor::EditorActionRegistry::Get()->Add(std::move(build));

        editor::EditorAction save;
        save.id      = SAVE_ACTION;
        save.label   = "Build & Save Navigation Mesh";
        save.icon    = "save";
        save.group   = editor::EditorGroup::Navigation;
        save.menu    = editor::EditorMenu::Edit;
        save.submenu = "Navigation";
        save.order   = 1;
        save.enabled = [weak] {
            const auto service = weak.lock();
            return service && service->CanBuild();
        };
        save.invoke = [weak] {
            if (const auto service = weak.lock()) {
                service->RequestBuildAndSave(service->saveSourcePath, service->saveExportMode);
            }
        };
        editor::EditorActionRegistry::Get()->Add(std::move(save));

        editor::EditorAction clear;
        clear.id      = CLEAR_ACTION;
        clear.label   = "Clear Navigation Mesh";
        clear.icon    = "delete";
        clear.group   = editor::EditorGroup::Navigation;
        clear.menu    = editor::EditorMenu::Edit;
        clear.submenu = "Navigation";
        clear.order   = 2;
        clear.enabled = [weak] {
            const auto service = weak.lock();
            return service && service->CanBuild();
        };
        clear.invoke = [weak] {
            if (const auto service = weak.lock()) {
                service->ClearNavigation();
            }
        };
        editor::EditorActionRegistry::Get()->Add(std::move(clear));

        editor::EditorAction debug;
        debug.id        = DEBUG_ACTION;
        debug.label     = "Show Navigation Mesh";
        debug.icon      = "navigation-mesh";
        debug.group     = editor::EditorGroup::Navigation;
        debug.menu      = editor::EditorMenu::View;
        debug.submenu   = "Navigation";
        debug.order     = 3;
        debug.checkable = true;
        debug.checked   = [weak] {
            const auto service = weak.lock();
            return service && service->debugVisible;
        };
        debug.enabled = [] { return Navigation(editor::EditorWorldContext::Get()->GetWorld()) != nullptr; };
        debug.invoke  = [weak] {
            if (const auto service = weak.lock())
                service->SetDebugVisible(!service->debugVisible);
        };
        editor::EditorActionRegistry::Get()->Add(std::move(debug));
        if (const char *env = std::getenv("SKY_NAV_DEBUG_OVERLAY"); env != nullptr && std::strcmp(env, "1") == 0) {
            debugVisible = true;
        }
        registered = true;
        return true;
    }

    void NavigationEditorService::Unregister()
    {
        if (!registered)
            return;
        editor::EditorActionRegistry::Get()->Remove("global", BUILD_ACTION);
        editor::EditorActionRegistry::Get()->Remove("global", SAVE_ACTION);
        editor::EditorActionRegistry::Get()->Remove("global", CLEAR_ACTION);
        editor::EditorActionRegistry::Get()->Remove("global", DEBUG_ACTION);
        auto *overlays = editor::SceneOverlayRegistry::Get();
        overlays->Remove(OVERLAY_ID);
        overlays->Remove(OBSTACLE_OVERLAY);
        overlays->Remove(LINK_OVERLAY);
        overlays->Remove(AGENT_OVERLAY);
        requestedWorld = nullptr;
        saveAfterBuild = false;
        InvalidateDebugCache();
        registered = debugVisible = false;
    }

    void NavigationEditorService::Deactivate()
    {
        Unregister();
        if (generator && generator->IsWorking()) {
            generator->Wait();
        }
        generator  = nullptr;
        buildWorld = nullptr;
        active     = false;
    }

    void NavigationEditorService::SetDebugVisible(bool visible)
    {
        if (debugVisible != visible) {
            debugVisible = visible;
            InvalidateDebugCache();
        }
    }

    void NavigationEditorService::SetDebugOptions(const NaviDebugDrawOptions &options)
    {
        if (EncodeOptionsMask(debugOptions) != EncodeOptionsMask(options)) {
            debugOptions = options;
            InvalidateDebugCache();
        }
    }

    void NavigationEditorService::InvalidateDebugCache()
    {
        debugCacheValid      = false;
        cachedWorldId        = {};
        cachedMeshGeneration = ~uint64_t{0};
        cachedRevision       = ~uint64_t{0};
        cachedOptionsMask    = ~uint64_t{0};
        cachedGeometry       = {};
    }

    bool NavigationEditorService::CanBuild() const
    {
        const auto *context    = editor::EditorWorldContext::Get();
        const auto *navigation = Navigation(context->GetWorld());
        return registered && context->IsEditable() && navigation && navigation->GetNaviMesh() && !requestedWorld && !generator;
    }

    void NavigationEditorService::RequestBuild()
    {
        if (CanBuild()) {
            error.clear();
            status         = "Build queued";
            saveAfterBuild = false;
            requestedWorld = editor::EditorWorldContext::Get()->GetWorld();
        }
    }

    bool NavigationEditorService::RequestBuildAndSave(const std::string &relativeSourcePath, NaviMeshExportMode exportMode)
    {
        if (!CanBuild()) {
            return false;
        }
        if (static_cast<uint32_t>(exportMode) >= static_cast<uint32_t>(NaviMeshExportMode::END)) {
            error = "Invalid navigation export mode";
            return false;
        }
        if (!ValidateRelativeSavePath(relativeSourcePath, error)) {
            return false;
        }
        saveSourcePath        = relativeSourcePath;
        saveExportMode        = exportMode;
        pendingSaveSourcePath = relativeSourcePath;
        pendingSaveExportMode = exportMode;
        saveAfterBuild        = true;
        error.clear();
        status         = "Build & save queued";
        requestedWorld = editor::EditorWorldContext::Get()->GetWorld();
        return true;
    }

    bool NavigationEditorService::SaveBuiltNavMesh(const std::string &relativeSourcePath, NaviMeshExportMode exportMode, std::string &outError)
    {
        outError.clear();
        if (static_cast<uint32_t>(exportMode) >= static_cast<uint32_t>(NaviMeshExportMode::END)) {
            outError = "Invalid navigation export mode";
            return false;
        }
        if (!ValidateRelativeSavePath(relativeSourcePath, outError)) {
            return false;
        }
        const auto *context    = editor::EditorWorldContext::Get();
        auto       *world      = context ? context->GetWorld() : nullptr;
        auto       *navigation = Navigation(world);
        if (!navigation || !navigation->GetNaviMesh()) {
            outError = "No active navigation mesh to save";
            return false;
        }
        const auto workspaceFs = AssetDataBase::Get()->GetWorkSpaceFs();
        if (!workspaceFs) {
            outError = "Workspace filesystem is unavailable";
            return false;
        }

        std::string sceneRel;
        if (!ResolveWorkspaceRelativeScenePath(workspaceFs->GetPath(), context->GetSourcePath(), sceneRel, outError)) {
            return false;
        }
        const std::string normalizedSaveRel = std::filesystem::path(relativeSourcePath).lexically_normal().generic_string();
        if (normalizedSaveRel == sceneRel) {
            outError = "Navigation source path cannot overwrite the active scene file";
            return false;
        }
        std::error_code             pathEc;
        const std::filesystem::path canonicalRoot = std::filesystem::weakly_canonical(std::filesystem::path(workspaceFs->GetPath().GetStr()), pathEc);
        if (pathEc) {
            outError = "Failed to canonicalize workspace root";
            return false;
        }
        const std::filesystem::path fullSourcePath = std::filesystem::weakly_canonical(canonicalRoot / normalizedSaveRel, pathEc);
        if (pathEc) {
            outError = "Failed to canonicalize navigation source path";
            return false;
        }
        const std::filesystem::path relCheck = std::filesystem::relative(fullSourcePath, canonicalRoot, pathEc);
        if (pathEc || relCheck.empty() || relCheck.is_absolute() || *relCheck.begin() == "..") {
            outError = "Navigation source save path cannot escape workspace";
            return false;
        }

        const bool hasMatchingBuild = hasLastBuiltData && builtWorldId == world->GetRuntimeId();
        if (hasMatchingBuild && lastBuiltData.mode != exportMode) {
            outError = "Built navigation data export mode does not match requested export mode; rebuild first";
            return false;
        }

        const auto         mesh = navigation->GetNaviMesh();
        NaviMeshSourceData source;
        source.scene                  = sceneRel;
        source.agentHeight            = mesh->GetAgentConfig().height;
        source.agentRadius            = mesh->GetAgentConfig().radius;
        source.agentMaxSlope          = mesh->GetAgentConfig().maxSlope;
        source.agentMaxClimb          = mesh->GetAgentConfig().maxClimb;
        source.cellSize               = mesh->GetResolution().cellSize;
        source.cellHeight             = mesh->GetResolution().cellHeight;
        source.tileSize               = mesh->GetResolution().tileSize;
        source.maxSimplificationError = mesh->GetMaxSimplificationError();
        source.maxTiles               = mesh->GetMaxTiles();
        source.boundsMinX             = mesh->GetBounds().min.x;
        source.boundsMinY             = mesh->GetBounds().min.y;
        source.boundsMinZ             = mesh->GetBounds().min.z;
        source.boundsMaxX             = mesh->GetBounds().max.x;
        source.boundsMaxY             = mesh->GetBounds().max.y;
        source.boundsMaxZ             = mesh->GetBounds().max.z;
        source.exportMode             = static_cast<uint32_t>(exportMode);

        if (fullSourcePath.has_parent_path()) {
            std::error_code dirEc;
            std::filesystem::create_directories(fullSourcePath.parent_path(), dirEc);
            if (dirEc) {
                outError = "Failed to create navigation source directory: " + dirEc.message();
                return false;
            }
        }

        auto file = workspaceFs->CreateOrOpenFile(FilePath(normalizedSaveRel));
        if (!file) {
            outError = "Failed to open navigation source file for writing";
            return false;
        }
        {
            auto oa = file->WriteAsArchive();
            if (!oa || !oa->IsOpen()) {
                outError = "Failed to write navigation source file";
                return false;
            }
            JsonOutputArchive json(*oa);
            json.SaveValueObject(source);
        }

        auto *db         = AssetDataBase::Get();
        auto  registered = db->RegisterAsset(FilePath(normalizedSaveRel), false);
        if (!registered || !registered->uuid) {
            outError = "Failed to register navigation source asset in AssetDataBase";
            return false;
        }
        lastSavedAssetUuid = registered->uuid;

        // Publish the baked NaviMesh product directly into the active product bundle when available.
        if (hasMatchingBuild) {
            auto *manager = AssetManager::Get();
            auto  product = manager->CreateBuildAsset(registered->uuid, Name(AssetTraits<NaviMesh>::ASSET_TYPE.data()));
            if (!product) {
                outError = "Navigation asset handler is unavailable";
                return false;
            }
            std::static_pointer_cast<Asset<NaviMesh>>(product)->Data() = lastBuiltData;

            ProductBundleKey bundleKey = AssetBuilderManager::Get()->GetCookConfig().ResolveBundleForTarget({});
            ProductStatus    saved     = manager->SaveAsset(product, bundleKey);
            if (!saved && saved.error == ProductError::NotFound && !bundleKey.empty()) {
                saved = manager->SaveAsset(product, {});
            }
            if (!saved && saved.error != ProductError::NotFound) {
                outError = "Failed to publish baked navigation product: " + saved.Describe();
                return false;
            }
            if (saved) {
                manager->RefreshProductIndex();
            }
        }
        status = "Saved " + normalizedSaveRel;
        return true;
    }

    bool NavigationEditorService::ClearNavigation()
    {
        if (!CanBuild()) {
            return false;
        }
        auto *world      = editor::EditorWorldContext::Get()->GetWorld();
        auto *navigation = Navigation(world);
        if (!navigation || !navigation->GetNaviMesh()) {
            return false;
        }
        requestedWorld   = nullptr;
        saveAfterBuild   = false;
        hasLastBuiltData = false;
        builtWorldId     = {};
        lastBuiltData    = {};
        navigation->GetNaviMesh()->Clear();
        navigation->OnNavMeshChanged();
        InvalidateDebugCache();
        error.clear();
        status = "Navigation mesh cleared";
        return true;
    }

    void NavigationEditorService::Tick()
    {
        SKY_PROFILE_NAME("NavEditor::Tick")
        if (generator && !generator->IsWorking()) {
            if (generator->HasSucceeded()) {
                NaviMeshData built;
                generator->CollectTiles(built);
                lastBuiltData    = std::move(built);
                builtWorldId     = buildWorld ? buildWorld->GetRuntimeId() : Uuid{};
                hasLastBuiltData = true;
                if (auto *navigation = Navigation(buildWorld.Get()))
                    navigation->OnNavMeshChanged();
                InvalidateDebugCache();
                if (registered) {
                    debugVisible = true;
                }
                error.clear();
                status = "Navigation mesh built";
                if (saveAfterBuild) {
                    const auto *context = editor::EditorWorldContext::Get();
                    if (!registered || !context || context->GetWorld() != buildWorld.Get() ||
                        context->GetSourcePath() != buildScenePath) {
                        error  = "Active world changed during navigation build; save aborted";
                        status = "Save aborted";
                        LOG_W("NavigationEditor", "%s", error.c_str());
                    } else {
                        std::string saveErr;
                        if (!SaveBuiltNavMesh(pendingSaveSourcePath, pendingSaveExportMode, saveErr)) {
                            error  = saveErr;
                            status = "Save failed";
                            LOG_E("NavigationEditor", "Save failed: %s", error.c_str());
                        }
                    }
                    saveAfterBuild = false;
                }
            } else {
                error          = generator->GetError();
                status         = "Build failed";
                saveAfterBuild = false;
                LOG_E("NavigationEditor", "Build failed: %s", error.c_str());
            }
            generator  = nullptr;
            buildWorld = nullptr;
            buildScenePath.clear();
        }
        if (!registered || !requestedWorld)
            return;
        const auto *context = editor::EditorWorldContext::Get();
        if (!context->IsEditable() || context->GetWorld() != requestedWorld.Get()) {
            requestedWorld = nullptr;
            saveAfterBuild = false;
            return;
        }
        bool preparing = false;
        for (const auto &actor : requestedWorld->GetActors()) {
            for (const auto &[type, component] : actor->GetComponents()) {
                std::string componentError;
                const auto  state = component->PollWorldPreparation(componentError);
                if (state == ComponentPreparation::Failed) {
                    error = "Actor '" + actor->GetName() + "', component " + type.ToString() + ": " +
                            (componentError.empty() ? "World preparation failed" : componentError);
                    status = "Preparation failed";
                    LOG_E("NavigationEditor", "%s", error.c_str());
                    requestedWorld = nullptr;
                    saveAfterBuild = false;
                    return;
                }
                preparing |= state == ComponentPreparation::Preparing;
            }
        }
        if (preparing)
            return;
        std::string configError;
        if (!SyncWorldConfigToMesh(requestedWorld.Get(), Navigation(requestedWorld.Get()), configError)) {
            error          = configError;
            status         = "Invalid configuration";
            saveAfterBuild = false;
            requestedWorld = nullptr;
            LOG_E("NavigationEditor", "%s", error.c_str());
            return;
        }
        generator      = NaviMeshFactory::Get()->CreateGenerator();
        buildWorld     = std::move(requestedWorld);
        buildScenePath = context->GetSourcePath();
        if (!generator) {
            error          = "Navigation generator is unavailable";
            status         = "Backend unavailable";
            saveAfterBuild = false;
            LOG_E("NavigationEditor", "%s", error.c_str());
            buildWorld = nullptr;
            buildScenePath.clear();
            return;
        }
        generator->SetExportMode(saveAfterBuild ? pendingSaveExportMode : NaviMeshExportMode::Tiled);
        generator->Setup(buildWorld);
        generator->StartAsync();
        status = "Building navigation mesh...";
    }

    void NavigationEditorService::RefreshDebugCache(World *world)
    {
        SKY_PROFILE_NAME("NavEditor::RefreshDebugCache")
        const auto *navigation = Navigation(world);
        const auto  mesh       = navigation ? navigation->GetNaviMesh() : nullptr;
        if (!debugVisible || !world || !navigation || !mesh) {
            InvalidateDebugCache();
            return;
        }
        const Uuid     worldId     = world->GetRuntimeId();
        const uint64_t meshGen     = mesh->GetMeshGeneration();
        const uint64_t rev         = mesh->GetRevision();
        const uint64_t optionsMask = EncodeOptionsMask(debugOptions);
        const bool     needsStatic = !debugCacheValid || cachedWorldId != worldId || cachedMeshGeneration != meshGen ||
                                     cachedRevision != rev || cachedOptionsMask != optionsMask;
        if (needsStatic) {
            mesh->BuildCategorizedDebugGeometry(cachedGeometry, debugOptions);
            cachedWorldId        = worldId;
            cachedMeshGeneration = meshGen;
            cachedRevision       = rev;
            cachedOptionsMask    = optionsMask;
            debugCacheValid      = true;
            ++debugBuildCount;
        }
    }

    NavigationRenderBridge &NavigationEditorService::BridgeForLayer(OverlayLayer layer)
    {
        switch (layer) {
        case OverlayLayer::Obstacles:
            return obstacleRender;
        case OverlayLayer::OffMeshLinks:
            return linkRender;
        case OverlayLayer::CrowdAgents:
        default:
            return agentRender;
        }
    }

    void NavigationEditorService::Append(aurora::FramePacket &packet, const editor::SceneOverlayContext &context)
    {
        SKY_PROFILE_NAME("NavEditor::AppendMesh")
        const auto *navigation = Navigation(context.world);
        if (!debugVisible || !navigation || !navigation->GetNaviMesh() || !context.resources) {
            render.Clear(packet);
            return;
        }
        RefreshDebugCache(context.world);
        if (cachedGeometry.navMesh.vertices.empty()) {
            render.Clear(packet);
            return;
        }
        const auto material = AssetDataBase::Get()->FindAsset("engine", FilePath(aurora::scene_assets::UNLIT));
        if (!render.Append(packet, context.entity, context.info, cachedGeometry.navMesh, *context.resources,
                           material ? material->uuid : Uuid{}) &&
            !render.GetError().empty() && error != render.GetError()) {
            error = render.GetError();
            LOG_W("NavigationEditor", "%s", error.c_str());
        }
    }

    void NavigationEditorService::AppendLayer(OverlayLayer layer, aurora::FramePacket &packet, const editor::SceneOverlayContext &context)
    {
        SKY_PROFILE_NAME("NavEditor::AppendLayer")
        auto       &bridge     = BridgeForLayer(layer);
        const auto *navigation = Navigation(context.world);
        if (!debugVisible || !navigation || !navigation->GetNaviMesh() || !context.resources) {
            bridge.Clear(packet);
            return;
        }
        RefreshDebugCache(context.world);
        const NaviDebugGeometry *geom = nullptr;
        switch (layer) {
        case OverlayLayer::Obstacles:
            geom = &cachedGeometry.obstacles;
            break;
        case OverlayLayer::OffMeshLinks:
            geom = &cachedGeometry.offMeshLinks;
            break;
        case OverlayLayer::CrowdAgents: {
            cachedGeometry.crowdAgents.vertices.clear();
            if (debugOptions.showCrowdAgents) {
                const auto mesh = navigation->GetNaviMesh();
                if (const auto *crowd = navigation->GetCrowd(); crowd && crowd->IsInitialized() && mesh) {
                    std::vector<NaviCrowdAgentState> agents;
                    crowd->GetAllAgentStates(agents);
                    const Vector4 color{0.25f, 0.55f, 1.0f, 0.75f};
                    const float   r = std::max(mesh->GetAgentConfig().radius, 0.25f);
                    const float   h = std::max(mesh->GetAgentConfig().height, 1.0f);
                    for (const auto &agent : agents) {
                        if (agent.active) {
                            AppendAgentCylinder(cachedGeometry.crowdAgents, agent.position, r, h, color);
                        }
                    }
                }
            }
            geom = &cachedGeometry.crowdAgents;
            break;
        }
        }
        if (!geom || geom->vertices.empty()) {
            bridge.Clear(packet);
            return;
        }
        const auto material = AssetDataBase::Get()->FindAsset("engine", FilePath(aurora::scene_assets::UNLIT));
        bridge.Append(packet, context.entity, context.info, *geom, *context.resources, material ? material->uuid : Uuid{});
    }

    void NavigationEditorService::Retire(aurora::FramePacket &packet)
    {
        render.Clear(packet);
    }

    void NavigationEditorService::RetireLayer(OverlayLayer layer, aurora::FramePacket &packet)
    {
        BridgeForLayer(layer).Clear(packet);
    }

    void NavigationEditorService::OnEvent(const aurora::RendererEvent &event)
    {
        render.OnEvent(event);
    }

    void NavigationEditorService::OnLayerEvent(OverlayLayer layer, const aurora::RendererEvent &event)
    {
        BridgeForLayer(layer).OnEvent(event);
    }

    void NavigationEditorService::OnRendererStopped()
    {
        render.OnRendererStopped();
        InvalidateDebugCache();
    }

    void NavigationEditorService::OnLayerRendererStopped(OverlayLayer layer)
    {
        BridgeForLayer(layer).OnRendererStopped();
    }

} // namespace sky::ai
