//
// Created on 2026/12/06.
//

#include <editor/sandbox/SandboxModule.h>

#include <content/editor/WorldEditorState.h>
#include <core/file/FileSystem.h>
#include <core/logger/Logger.h>
#include <editor/core/EditorCore.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/asset/EditorAssetEditor.h>
#include <editor/core/document/EditorWorldContext.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <algorithm>
#include <content/editor/WorldDocument.h>
#include <filesystem>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/platform/PlatformBase.h>
#include <fstream>

namespace {
    constexpr const char *TAG = "SandboxModule";

    bool IsUsdSceneExtension(const std::string &ext)
    {
        return ext == ".usda" || ext == ".usd";
    }
} // namespace

namespace sky::editor {

    bool SandboxModule::ResolveProjectScenePath(std::string_view input, ProjectScenePath &out, std::string &outError) const
    {
        if (input.empty()) {
            outError = "scene path must be non-empty";
            return false;
        }
        if (project.Dir().empty()) {
            outError = "no active project";
            return false;
        }
        std::string normalized(input);
        std::replace(normalized.begin(), normalized.end(), '\\', '/');
        if (normalized.size() >= 8 && normalized.compare(0, 8, "Project/") == 0) {
            normalized.erase(0, 8);
        }
        if (normalized.empty()) {
            outError = "scene path must be non-empty";
            return false;
        }
        std::error_code             ec;
        const std::filesystem::path assetRoot =
            std::filesystem::weakly_canonical(std::filesystem::path(project.Dir()) / "assets", ec);
        if (ec) {
            outError = "project assets directory unavailable";
            return false;
        }
        std::filesystem::path candidate(normalized);
        if (!candidate.is_absolute()) {
            candidate = assetRoot / candidate;
        }
        const std::filesystem::path absolute = std::filesystem::weakly_canonical(candidate, ec);
        const std::filesystem::path relative = absolute.lexically_relative(assetRoot);
        if (ec || relative.empty() || relative == "." || relative.is_absolute() || *relative.begin() == "..") {
            outError = "scene path must reside inside the project's assets directory";
            return false;
        }
        out.assetRoot = assetRoot.string();
        out.absolute  = absolute.string();
        out.relative  = relative.string();
        return true;
    }

    std::string SandboxModule::WorldBasePath() const
    {
        if (!project.Dir().empty()) {
            return (std::filesystem::path(project.Dir()) / "assets").string();
        }
        const std::string cfg = Platform::Get() != nullptr ? Platform::Get()->GetUserConfigPath() : std::string{};
        return cfg.empty() ? std::string(".") : (std::filesystem::path(cfg) / "skyengine").string();
    }

    void SandboxModule::NewWorld()
    {
        ChooseSceneDestination();
    }

    void SandboxModule::ChooseSceneDestination(const std::string &legacyPath)
    {
        if (!SceneDocumentBackendRegistry::Get()->CanCreate(".usda")) {
            SceneFailure("USD scene authoring is unavailable; enable the USD editor and builder modules");
            return;
        }
        const auto name             = legacyPath.empty() ? std::string("main") : std::filesystem::path(legacyPath).stem().string();
        const auto expectedProject  = project.Dir();
        const auto expectedDocument = worldDocument;
        shell.OpenNewWorldDialog(WorldBasePath(), name, [this, legacyPath, expectedProject, expectedDocument](const std::string &path) {
            if (project.Dir() != expectedProject || worldDocument != expectedDocument) {
                SceneFailure("Scene creation was cancelled because its project or document changed");
                return;
            }
            QueueSceneAction(legacyPath.empty() ? SceneActionKind::CREATE : SceneActionKind::IMPORT, path, legacyPath);
        });
    }

    void SandboxModule::ImportWorld()
    {
        if (!SceneDocumentBackendRegistry::Get()->CanCreate(".usda")) {
            SceneFailure("USD scene authoring is unavailable; enable the USD editor and builder modules");
            return;
        }
        if (worldDocument && worldDocument->IsReadOnly() && std::filesystem::path(worldDocument->GetPath()).extension() == ".world") {
            ChooseSceneDestination(worldDocument->GetPath());
            return;
        }
        FileBrowserRequest request;
        request.mode                = FileBrowserMode::OPEN_FILE;
        request.title               = "Import World to USD";
        request.directory           = WorldBasePath();
        request.filters             = {{"Legacy World (*.world)", {"world"}}};
        const auto expectedProject  = project.Dir();
        const auto expectedDocument = worldDocument;
        shell.OpenFileBrowser(request, [this, expectedProject, expectedDocument](const FileBrowserResult &result) {
            if (result.accepted && project.Dir() == expectedProject && worldDocument == expectedDocument)
                QueueSceneAction(SceneActionKind::IMPORT_DESTINATION, result.path);
        });
    }

    bool SandboxModule::CreateScene(const std::string &path, const std::string &legacyPath, std::string *outError)
    {
        auto fail = [&](std::string msg) -> bool {
            if (outError != nullptr) {
                *outError = msg;
            }
            SceneFailure(std::move(msg));
            return false;
        };
        ProjectScenePath resolved;
        std::string      pathError;
        if (!ResolveProjectScenePath(path, resolved, pathError)) {
            return fail(pathError);
        }
        const std::filesystem::path absolute(resolved.absolute);
        const auto                  ext = absolute.extension().string();
        if (!IsUsdSceneExtension(ext)) {
            return fail("A new USD scene needs a .usda or .usd destination in the active project's assets directory");
        }
        std::error_code error;
        const bool      exists = std::filesystem::exists(absolute, error);
        if (error || exists) {
            return fail("USD scene creation does not overwrite an existing file: " + absolute.string());
        }
        SceneDocumentCreateRequest request{project.Dir(), absolute.string(), {}};
        if (!legacyPath.empty()) {
            if (std::filesystem::path(legacyPath).extension() != ".world") {
                return fail("Only legacy .world sources can be imported");
            }
            constexpr uintmax_t maxSourceBytes = 64u * 1024u * 1024u;
            const auto          size           = std::filesystem::file_size(legacyPath, error);
            if (error || size == 0 || size > maxSourceBytes) {
                return fail("Cannot read legacy source, or it exceeds the 64 MiB import limit: " + legacyPath);
            }
            std::ifstream stream(legacyPath, std::ios::binary);
            std::string   bytes(static_cast<size_t>(size), '\0');
            if (!stream.read(bytes.data(), static_cast<std::streamsize>(size)) || stream.peek() != std::char_traits<char>::eof()) {
                return fail("Legacy source could not be captured completely: " + legacyPath);
            }
            request.legacy = SceneDocumentImportSource{legacyPath, std::move(bytes)};
        }
        std::vector<std::string> report;
        std::string              failure;
        auto                     prepared = SceneDocumentBackendRegistry::Get()->Prepare(ext, request, report, failure);
        for (const auto &entry : report)
            LOG_I(TAG, "USD migration: %s", entry.c_str());
        if (!prepared) {
            return fail("Cannot prepare USD scene: " + failure);
        }
        const auto &initialSource = prepared->GetInitialSourceBytes();
        if (initialSource.empty()) {
            return fail("Scene backend did not provide initial source content");
        }
        if (viewportController)
            viewportController->Cancel();
        if (worldDocument && worldDocument->IsDirty() && !worldDocument->Save()) {
            return fail("Cannot replace scene: " + worldDocument->GetLastError());
        }
        const std::vector<uint8_t> sourceBytes(initialSource.begin(), initialSource.end());
        auto                      *database = AssetDataBase::Get();
        const auto                 created  = database->CreateAsset("workspace", FilePath(resolved.relative), sourceBytes);
        if (!created || !created.source) {
            return fail("Cannot create USD scene '" + absolute.string() + "': " + created.Describe());
        }
        SceneDocumentOpenContext       context{created.source->uuid, project.Dir(), absolute.string(), {}, prepared->GetDefaultProfile()};
        std::shared_ptr<SceneDocument> candidate;
        if (!prepared->Commit(context, candidate, failure) || !candidate) {
            return fail("USD scene creation failed: " + failure);
        }
        if (!sceneDocuments.AdoptScene(context, ext, candidate, failure)) {
            return fail("USD scene was saved but could not be activated: " + failure);
        }
        ActivateScene(std::move(candidate), std::move(context), ext);
        LOG_I(TAG, "%s USD scene '%s'", legacyPath.empty() ? "created" : "imported", absolute.string().c_str());
        return true;
    }

    void SandboxModule::OpenWorld()
    {
        FileBrowserRequest request;
        request.mode      = FileBrowserMode::OPEN_FILE;
        request.title     = "Open Scene";
        request.directory = WorldBasePath();
        request.filters   = {{"Legacy World (read-only)", {"world"}}};
        auto extensions   = SceneDocumentBackendRegistry::Get()->GetExtensions();
        for (auto &extension : extensions) {
            if (extension.starts_with('.'))
                extension.erase(extension.begin());
        }
        if (!extensions.empty())
            request.filters.push_back({"USD Scenes", extensions});

        const auto expectedProject  = project.Dir();
        const auto expectedDocument = worldDocument;
        shell.OpenFileBrowser(request, [this, expectedProject, expectedDocument](const FileBrowserResult &result) {
            if (result.accepted && project.Dir() == expectedProject && worldDocument == expectedDocument)
                QueueSceneAction(SceneActionKind::OPEN, result.path);
        });
    }

    bool SandboxModule::OpenWorldPath(const std::string &path, std::string *outError)
    {
        auto failLog = [&](const std::string &msg) -> bool {
            if (outError != nullptr) {
                *outError = msg;
            }
            LOG_E(TAG, "%s", msg.c_str());
            return false;
        };
        auto failScene = [&](std::string msg) -> bool {
            if (outError != nullptr) {
                *outError = msg;
            }
            SceneFailure(std::move(msg));
            return false;
        };
        if (viewportController)
            viewportController->Cancel();
        if (worldDocument && worldDocument->IsDirty() && !worldDocument->Save()) {
            return failLog("Cannot replace scene: " + worldDocument->GetLastError());
        }
        const auto                     type = std::filesystem::path(path).extension().string();
        std::shared_ptr<SceneDocument> document;
        SceneDocumentOpenContext       nextContext;
        std::string                    nextType;
        if (SceneDocumentBackendRegistry::Get()->Has(type)) {
            ProjectScenePath resolved;
            std::string      pathError;
            if (!ResolveProjectScenePath(path, resolved, pathError)) {
                return failLog(pathError);
            }
            std::error_code             error;
            const std::filesystem::path absolute(resolved.absolute);
            if (!std::filesystem::exists(absolute, error) || error) {
                return failLog("Scene file does not exist: " + resolved.absolute);
            }
            if (const auto *builder = AssetBuilderManager::Get()->QueryBuilder(type); builder != nullptr) {
                const FileSystemPtr assetsFs = new NativeFileSystem(FilePath(resolved.assetRoot));
                if (!builder->IsPrimarySource(assetsFs, FilePath(resolved.relative))) {
                    return failScene("Selected file is a USD sublayer; open its root assembly .usda scene instead");
                }
            }
            auto       *database = AssetDataBase::Get();
            auto        source   = database->RegisterAsset("workspace", FilePath(resolved.relative), false);
            std::string registeredPath;
            if (!source || !database->GetAbsoluteSourcePath(source->uuid, registeredPath) ||
                std::filesystem::weakly_canonical(registeredPath, error) != absolute || error) {
                return failLog("Scene source identity does not match the requested path");
            }
            const auto persisted = database->PersistSourceIdentity(source->uuid);
            if (!persisted) {
                return failLog("Cannot persist scene source identity: " + persisted.Describe());
            }
            nextContext = {source->uuid, project.Dir(), resolved.absolute, {}, SceneDocumentBackendRegistry::Get()->GetDefaultProfile(type)};
            nextType    = type;
            std::string failure;
            document = sceneDocuments.OpenScene(nextContext, type, failure);
            if (!document) {
                return failScene("Cannot open scene '" + path + "': " + failure);
            }
        } else if (type == ".world") {
            document = std::make_shared<WorldDocument>(path);
            if (!document->Load()) {
                return failLog("Cannot open world '" + path + "': " + document->GetLastError());
            }
        } else {
            return failScene(IsUsdSceneExtension(type) ? "USD scene authoring is unavailable; enable the USD editor and builder modules"
                                                       : "No scene document backend for '" + type + "'");
        }
        ActivateScene(std::move(document), std::move(nextContext), std::move(nextType));
        LOG_I(TAG, "opened scene '%s'", path.c_str());
        return true;
    }

    void SandboxModule::ActivateScene(std::shared_ptr<SceneDocument> document, SceneDocumentOpenContext context, std::string type)
    {
        if (document == worldDocument)
            return;
        StopPlay();
        renderer.SetWorld(nullptr);
        EditorWorldContext::Get()->Clear();
        shell.SetWorldDocument(nullptr);
        BindWorldEditor(nullptr);
        if (!sceneType.empty())
            sceneDocuments.CloseScene(sceneContext, sceneType);
        sceneContext  = std::move(context);
        sceneType     = std::move(type);
        worldDocument = std::move(document);
        sceneStatus.clear();
        BindWorldEditor(worldDocument.get());
        shell.SetWorldDocument(worldDocument.get());
        shell.SetPanelVisible("config", worldDocument->AllowsWorldConfiguration());
        RefreshLayerActions();
        RefreshDocumentInfo();
    }

    void SandboxModule::OpenAssetById(const sky::Uuid &id)
    {
        const auto source = AssetDataBase::Get()->FindAsset(id);
        if (source && (IsUsdSceneExtension(source->ext) || source->ext == ".world" || SceneDocumentBackendRegistry::Get()->Has(source->ext))) {
            std::string path;
            if (AssetDataBase::Get()->GetAbsoluteSourcePath(id, path))
                OpenWorldPath(path);
            else
                LOG_E(TAG, "Scene source path is unavailable: %s", id.ToString().c_str());
            return;
        }
        auto       *catalog = EditorAssetCatalog::Get();
        std::string type;
        if (catalog != nullptr && catalog->GetType(id, type)) {
            if (auto *editor = EditorAssetEditorRegistry::Get()->Find(type); editor != nullptr) {
                AssetManager::Get()->LoadAsset(id);
                editor->Open(id);
                return;
            }
        }
        shell.OpenAssetViewer(id);
    }

    void SandboxModule::SaveWorld()
    {
        if (viewportController)
            viewportController->Cancel();
        if (worldDocument == nullptr) {
            LOG_W(TAG, "save: no world open");
            return;
        }
        if (worldDocument->IsReadOnly()) {
            SceneFailure(worldDocument->GetReadOnlyReason());
            return;
        }
        if (worldDocument->Save()) {
            sceneStatus.clear();
            LOG_I(TAG, "saved scene");
            RefreshDocumentInfo();
        } else {
            LOG_W(TAG, "failed to save scene: %s", worldDocument->GetLastError().c_str());
        }
    }

    void SandboxModule::SaveActiveLayer()
    {
        if (viewportController)
            viewportController->Cancel();
        if (worldDocument == nullptr) {
            LOG_W(TAG, "save layer: no world open");
            return;
        }
        if (worldDocument->IsReadOnly()) {
            SceneFailure(worldDocument->GetReadOnlyReason());
            return;
        }
        if (worldDocument->SaveActiveLayer()) {
            sceneStatus.clear();
            LOG_I(TAG, "saved active USD layer '%s'", worldDocument->GetActiveEditLayer().c_str());
            RefreshDocumentInfo();
        } else {
            SceneFailure("Failed to save active layer: " + worldDocument->GetLastError());
        }
    }

    void SandboxModule::CloseWorld()
    {
        if (viewportController)
            viewportController->Cancel();
        if (worldDocument == nullptr) {
            LOG_W(TAG, "close: no world open");
            return;
        }
        StopPlay();
        if (worldDocument->IsDirty() && !worldDocument->Save()) {
            LOG_E(TAG, "Cannot close scene: %s", worldDocument->GetLastError().c_str());
            return;
        }
        EditorWorldContext::Get()->Clear();
        renderer.SetWorld(nullptr);
        shell.SetWorldDocument(nullptr);
        BindWorldEditor(nullptr);
        worldDocument.reset();
        sceneDocuments.CloseAll();
        sceneContext = {};
        sceneType.clear();
        sceneStatus.clear();
        RefreshLayerActions();
        RefreshDocumentInfo();
        LOG_I(TAG, "closed scene");
    }

    void SandboxModule::StopPlay()
    {
        if (pendingHostPlayStep.has_value()) {
            auto done = std::move(pendingHostPlayStep->done);
            pendingHostPlayStep.reset();
            if (done) {
                done(false, "PIE stopped before step completed");
            }
        }
        const auto stoppedWorld = playSession.GetWorld();
        if (playSession.Stop()) {
            auto *editWorld = worldDocument ? worldDocument->GetWorld() : nullptr;
            renderer.SetWorld(editWorld);
            if (worldDocument)
                worldDocument->ReleasePlayWorld(stoppedWorld.Get());
            shell.SetPlayState(playSession.GetState());
            LOG_I(TAG, "PIE stopped");
        }
    }

    void SandboxModule::RefreshDocumentInfo()
    {
        const bool        dirty       = worldDocument != nullptr && worldDocument->IsDirty();
        const bool        readOnly    = worldDocument != nullptr && worldDocument->IsReadOnly();
        const std::string activeLayer = worldDocument != nullptr ? worldDocument->GetActiveEditLayer() : std::string{};
        const bool        docChanged  = worldDocument.get() != lastDocPtr;
        if (docInfoApplied && !docChanged && dirty == lastDocDirty && readOnly == lastDocReadOnly && activeLayer == lastDocActiveLayer) {
            return;
        }
        lastDocPtr         = worldDocument.get();
        lastDocDirty       = dirty;
        lastDocReadOnly    = readOnly;
        lastDocActiveLayer = activeLayer;
        docInfoApplied     = true;

        std::string title = (worldDocument != nullptr) ? std::filesystem::path(worldDocument->GetPath()).filename().string() : std::string{};
        if (!activeLayer.empty()) {
            const std::string layerName = std::filesystem::path(activeLayer).filename().string();
            if (!layerName.empty() && layerName != title) {
                title += " [Layer: " + layerName + "]";
            }
        }
        if (readOnly)
            title += " [Read-only]";
        shell.SetDocumentInfo(title, dirty);
    }

} // namespace sky::editor
