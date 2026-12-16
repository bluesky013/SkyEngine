//
// Created on 2026/12/06.
//

#include <editor/sandbox/SandboxModule.h>

#include <content/editor/WorldEditorState.h>
#include <algorithm>
#include <cctype>
#include <core/logger/Logger.h>
#include <editor/core/EditorCore.h>
#include <filesystem>

namespace {
    constexpr const char *TAG = "SandboxModule";

    std::string SanitizeLayerStem(const std::string &name)
    {
        std::string result;
        result.reserve(name.size() + 1);
        for (const unsigned char c : name) {
            result.push_back((std::isalnum(c) || c == '_') ? static_cast<char>(c) : '_');
        }
        if (result.empty() || std::isdigit(static_cast<unsigned char>(result.front()))) {
            result.insert(result.begin(), '_');
        }
        return result;
    }
} // namespace

namespace sky::editor {

    void SandboxModule::SceneFailure(std::string message)
    {
        sceneStatus = std::move(message);
        LOG_E(TAG, "%s", sceneStatus.c_str());
    }

    void SandboxModule::QueueSceneAction(SceneActionKind kind, std::string path, std::string legacyPath, Uuid assetId)
    {
        if (pendingSceneActions.size() >= 32) {
            SceneFailure("Too many pending scene actions; wait for the current operation to finish");
            return;
        }
        pendingSceneActions.push_back({kind, std::move(path), std::move(legacyPath), project.Dir(), assetId, worldDocument});
    }

    bool SandboxModule::QueueDocumentAction(PendingSceneAction request)
    {
        if (!worldDocument || playSession.GetState() != PlayState::Editing || pendingSceneActions.size() >= 32)
            return false;
        request.projectDirectory = project.Dir();
        request.document         = worldDocument;
        request.commands         = &EditorCore::GetCommandService();
        request.commandRevision  = request.commands->GetRevision();
        request.documentRevision = worldDocument->GetEditRevision();
        pendingSceneActions.push_back(std::move(request));
        return true;
    }

    bool SandboxModule::QueueHistory(SceneActionKind kind)
    {
        return QueueDocumentAction({kind});
    }

    bool SandboxModule::QueuePropertyCommand(UndoCommandPtr command, CommandService::CompletionCallback completion)
    {
        if (!command || command->GetExecutionMode() != CommandExecutionMode::HOST_SAFE_TICK)
            return false;
        PendingSceneAction request{SceneActionKind::PROPERTY_COMMAND};
        request.command    = std::move(command);
        request.completion = std::move(completion);
        return QueueDocumentAction(std::move(request));
    }

    void SandboxModule::CancelSceneActions()
    {
        auto cancelled = std::move(pendingSceneActions);
        pendingSceneActions.clear();
        for (auto &request : cancelled)
            if (request.completion)
                request.completion(CommandCompletion::CANCELLED);
    }

    bool SandboxModule::QueueStructure(const SceneStructureRequest &structure)
    {
        PendingSceneAction request{SceneActionKind::STRUCTURE};
        request.structure = structure;
        return QueueDocumentAction(std::move(request));
    }

    void SandboxModule::DrainSceneActions()
    {
        if (viewportController && viewportController->HasPendingRelease()) {
            const auto queued = pendingSceneActions.size();
            viewportController->Tick(0);
            // The released gesture precedes actions queued after pointer release, including Save/Play.
            if (pendingSceneActions.size() > queued)
                std::rotate(pendingSceneActions.begin(), pendingSceneActions.begin() + queued, pendingSceneActions.end());
        }
        // Input callbacks only enqueue; loading/cooking and document teardown run after dispatch.
        auto requests = std::move(pendingSceneActions);
        pendingSceneActions.clear();
        const SceneDocument *historyDocument         = nullptr;
        uint64_t             historyCapturedCommands = 0, historyCapturedDocument = 0;
        uint64_t             historyCompletedCommands = 0, historyCompletedDocument = 0;
        for (auto &request : requests) {
            const bool history = request.kind == SceneActionKind::UNDO || request.kind == SceneActionKind::REDO;
            if (!history)
                historyDocument = nullptr;
            if (request.projectDirectory != project.Dir() || request.document != worldDocument) {
                LOG_W(TAG, "Discarded scene action because its project or document changed");
                if (request.completion)
                    request.completion(CommandCompletion::CANCELLED);
                continue;
            }
            switch (request.kind) {
            case SceneActionKind::NEW_DIALOG: NewWorld(); break;
            case SceneActionKind::OPEN_DIALOG: OpenWorld(); break;
            case SceneActionKind::IMPORT_DIALOG: ImportWorld(); break;
            case SceneActionKind::IMPORT_DESTINATION: ChooseSceneDestination(request.path); break;
            case SceneActionKind::OPEN: OpenWorldPath(request.path); break;
            case SceneActionKind::OPEN_ASSET: OpenAssetById(request.assetId); break;
            case SceneActionKind::CREATE: CreateScene(request.path); break;
            case SceneActionKind::IMPORT: CreateScene(request.path, request.legacyPath); break;
            case SceneActionKind::SAVE: SaveWorld(); break;
            case SceneActionKind::SAVE_ACTIVE_LAYER: SaveActiveLayer(); break;
            case SceneActionKind::ADD_SUBLAYER:
                if (worldDocument && !worldDocument->IsReadOnly()) {
                    const std::filesystem::path rootPath(worldDocument->GetPath());
                    const std::string           stem = SanitizeLayerStem(rootPath.stem().string());
                    const std::string           ext  = worldDocument->GetDefaultSubLayerExtension();
                    std::string                 relPath;
                    for (uint32_t idx = 1; idx < 10000; ++idx) {
                        const std::string candidate = "layers/" + stem + "/work_" + std::to_string(idx) + ext;
                        std::error_code   ec;
                        if (!std::filesystem::exists(rootPath.parent_path() / candidate, ec)) {
                            relPath = candidate;
                            break;
                        }
                    }
                    if (relPath.empty() || !worldDocument->AddSubLayer(relPath) || !worldDocument->SetActiveEditLayer(relPath)) {
                        SceneFailure("Cannot create work sublayer: " + worldDocument->GetLastError());
                    } else {
                        opinionDocument.reset();
                        RefreshLayerActions();
                        RefreshOpinionActions();
                        RefreshDocumentInfo();
                        LOG_I(TAG, "created and activated work sublayer '%s'", relPath.c_str());
                    }
                }
                break;
            case SceneActionKind::SET_EDIT_LAYER:
                if (worldDocument && !request.path.empty()) {
                    if (!worldDocument->SetActiveEditLayer(request.path)) {
                        SceneFailure("Cannot switch edit layer: " + worldDocument->GetLastError());
                    } else {
                        opinionDocument.reset();
                        RefreshLayerActions();
                        RefreshOpinionActions();
                        RefreshDocumentInfo();
                        EditorCore::GetPropertyChanges().Notify();
                    }
                }
                break;
            case SceneActionKind::TOGGLE_MUTE_LAYER:
                if (worldDocument && !request.path.empty()) {
                    const bool currentlyMuted = worldDocument->IsLayerMuted(request.path);
                    if (!worldDocument->SetLayerMuted(request.path, !currentlyMuted)) {
                        SceneFailure("Cannot toggle layer mute: " + worldDocument->GetLastError());
                    } else {
                        BindWorldEditor(worldDocument.get());
                        opinionDocument.reset();
                        RefreshLayerActions();
                        RefreshOpinionActions();
                        RefreshDocumentInfo();
                        EditorCore::GetPropertyChanges().Notify();
                    }
                }
                break;
            case SceneActionKind::REMOVE_SUBLAYER:
                if (worldDocument && !request.path.empty()) {
                    if (!worldDocument->RemoveSubLayer(request.path)) {
                        SceneFailure("Cannot remove sublayer: " + worldDocument->GetLastError());
                    } else {
                        BindWorldEditor(worldDocument.get());
                        opinionDocument.reset();
                        RefreshLayerActions();
                        RefreshOpinionActions();
                        RefreshDocumentInfo();
                        EditorCore::GetPropertyChanges().Notify();
                    }
                }
                break;
            case SceneActionKind::SAVE_PREFAB:
                if (worldDocument && !worldDocument->IsReadOnly() && selection.GetSelection().size() == 1 &&
                    selection.GetSelection().front().type == SelectionType::ENTITY) {
                    const Uuid  entity = selection.GetSelection().front().id;
                    const auto *actor  = worldDocument->GetWorld() ? worldDocument->GetWorld()->GetActorByUuid(entity) : nullptr;
                    const std::string stem = SanitizeLayerStem(actor && !actor->GetName().empty() ? actor->GetName() : "Prefab");
                    const std::filesystem::path prefabsDir = std::filesystem::path(WorldBasePath()) / "prefabs";
                    std::filesystem::path       dest       = prefabsDir / (stem + ".prefab.world");
                    for (uint32_t idx = 1; idx < 1000 && std::filesystem::exists(dest); ++idx) {
                        dest = prefabsDir / (stem + "_" + std::to_string(idx) + ".prefab.world");
                    }
                    if (!worldDocument->SaveSelectionAsPrefab(entity, dest.string(), true)) {
                        SceneFailure("Cannot save Prefab: " + worldDocument->GetLastError());
                    } else {
                        BindWorldEditor(worldDocument.get());
                        RefreshDocumentInfo();
                        LOG_I(TAG, "saved Prefab '%s'", dest.string().c_str());
                    }
                }
                break;
            case SceneActionKind::INSTANTIATE_PREFAB:
                if (worldDocument && !worldDocument->IsReadOnly() && !request.path.empty()) {
                    std::error_code             ec;
                    const std::filesystem::path editLayerDir = std::filesystem::path(worldDocument->GetActiveEditLayer()).parent_path();
                    const std::filesystem::path rel          = std::filesystem::relative(request.path, editLayerDir, ec);
                    const std::string           relPath      = (!ec && !rel.empty()) ? rel.generic_string() : request.path;
                    const Uuid                  parent =
                        (selection.GetSelection().size() == 1 && selection.GetSelection().front().type == SelectionType::ENTITY)
                            ? selection.GetSelection().front().id
                            : Uuid{};
                    if (!worldDocument->InstantiatePrefab(relPath, parent)) {
                        SceneFailure("Cannot instantiate Prefab: " + worldDocument->GetLastError());
                    } else {
                        BindWorldEditor(worldDocument.get());
                        RefreshDocumentInfo();
                    }
                }
                break;
            case SceneActionKind::RELOAD_LAYERS:
                if (worldDocument && !worldDocument->ReloadExternalChanges())
                    SceneFailure("Reload failed: " + worldDocument->GetLastError());
                else if (worldDocument) {
                    BindWorldEditor(worldDocument.get());
                    RefreshLayerActions();
                    RefreshDocumentInfo();
                    EditorCore::GetPropertyChanges().Notify();
                }
                break;
            case SceneActionKind::CLOSE: CloseWorld(); break;
            case SceneActionKind::PLAY:
                if (viewportController && viewportController->HasGesture()) {
                    SceneFailure("Finish or cancel the viewport interaction before starting Play");
                    break;
                }
                if (worldDocument && playSession.Play())
                    LOG_I(TAG, "PIE play");
                else if (worldDocument)
                    SceneFailure("Cannot start Play: " + worldDocument->GetLastError());
                shell.SetPlayState(playSession.GetState());
                break;
            case SceneActionKind::PAUSE:
                playSession.Pause();
                shell.SetPlayState(playSession.GetState());
                break;
            case SceneActionKind::STOP: StopPlay(); break;
            case SceneActionKind::QUIT: PerformQuit(); break;
            case SceneActionKind::STRUCTURE_SETTINGS: OpenStructureSettings(request.structure.expected); break;
            case SceneActionKind::STRUCTURE:
            case SceneActionKind::PROPERTY_COMMAND:
            case SceneActionKind::UNDO:
            case SceneActionKind::REDO:
            case SceneActionKind::CLEAR_HISTORY: {
                auto      &commands = EditorCore::GetCommandService();
                const bool exact    = worldDocument && request.commandRevision == commands.GetRevision() &&
                                   request.documentRevision == worldDocument->GetEditRevision();
                const bool ownHistory = history && worldDocument && historyDocument == worldDocument.get() &&
                                        request.commandRevision == historyCapturedCommands && request.documentRevision == historyCapturedDocument &&
                                        commands.GetRevision() == historyCompletedCommands &&
                                        worldDocument->GetEditRevision() == historyCompletedDocument;
                if (!worldDocument || playSession.GetState() != PlayState::Editing || request.commands != &commands || (!exact && !ownHistory)) {
                    SceneFailure("Scene edit was cancelled because its document or history changed");
                    if (request.completion)
                        request.completion(CommandCompletion::CANCELLED);
                    break;
                }
                viewportController->Cancel();
                if (request.kind == SceneActionKind::CLEAR_HISTORY) {
                    commands.Clear();
                    break;
                }
                const bool hadHistory        = request.kind == SceneActionKind::UNDO ? commands.CanUndo() : commands.CanRedo();
                const auto beforeCommands    = commands.GetRevision();
                const auto beforeDocument    = worldDocument->GetEditRevision();
                const bool applied           = request.kind == SceneActionKind::PROPERTY_COMMAND ? commands.Execute(std::move(request.command))
                                               : request.kind == SceneActionKind::STRUCTURE      ? worldEditor->ExecuteStructure(request.structure)
                                               : request.kind == SceneActionKind::UNDO           ? commands.Undo()
                                                                                                 : commands.Redo();
                const auto completedDocument = request.document->GetEditRevision();
                if (worldDocument != request.document || project.Dir() != request.projectDirectory) {
                    historyDocument = nullptr;
                    if (request.completion)
                        request.completion(applied ? CommandCompletion::SUCCEEDED : CommandCompletion::FAILED);
                    break;
                }
                BindWorldEditor(worldDocument.get());
                if (!applied && (request.kind == SceneActionKind::STRUCTURE || request.kind == SceneActionKind::PROPERTY_COMMAND))
                    SceneFailure("Cannot edit scene: " + worldDocument->GetLastError());
                else if (!applied && hadHistory)
                    SceneFailure("Cannot apply scene history: " + worldDocument->GetLastError());
                if (request.completion)
                    request.completion(applied ? CommandCompletion::SUCCEEDED : CommandCompletion::FAILED);
                // Only this traversal may advance the captured context; callback edits break the chain.
                if ((history || request.kind == SceneActionKind::PROPERTY_COMMAND) && applied && worldDocument == request.document &&
                    commands.GetRevision() == beforeCommands + 1 && worldDocument && worldDocument->GetEditRevision() == completedDocument &&
                    completedDocument >= beforeDocument && completedDocument - beforeDocument <= 1) {
                    historyDocument          = worldDocument.get();
                    historyCapturedCommands  = request.commandRevision;
                    historyCapturedDocument  = request.documentRevision;
                    historyCompletedCommands = commands.GetRevision();
                    historyCompletedDocument = completedDocument;
                } else {
                    historyDocument = nullptr;
                }
                break;
            }
            case SceneActionKind::END: break;
            }
        }
    }

} // namespace sky::editor
