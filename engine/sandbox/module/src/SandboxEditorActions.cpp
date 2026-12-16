//
// Created on 2026/12/06.
//

#include <editor/sandbox/SandboxModule.h>

#include <content/editor/WorldEditorState.h>
#include <core/logger/Logger.h>
#include <editor/core/EditorCore.h>
#include <editor/core/asset/AssetCookService.h>
#include <editor/core/asset/AssetMutationService.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <editor/core/extension/ComponentEditorRegistry.h>
#include <editor/core/extension/EditorActionRegistry.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/platform/PlatformBase.h>
#include <framework/world/ComponentFactory.h>

#include <algorithm>
#include <vector>

namespace sky::editor {
    namespace {
        constexpr const char *TAG = "SandboxModule";
    }

    void SandboxModule::RegisterEditorActions()
    {
        EditorActionRegistry *actions = EditorActionRegistry::Get();
        const auto hasCreatableScene = []() {
            auto *reg = SceneDocumentBackendRegistry::Get();
            if (reg->CanCreate(".world")) {
                return true;
            }
            for (const auto &ext : reg->GetExtensions()) {
                if (reg->CanCreate(ext)) {
                    return true;
                }
            }
            return false;
        };
        actions->Add({.id      = "file.new",
                      .label   = "New Scene...",
                      .menu    = EditorMenu::File,
                      .order   = 0,
                      .enabled = hasCreatableScene,
                      .invoke  = [this]() { QueueSceneAction(SceneActionKind::NEW_DIALOG); }});
        actions->Add({.id      = "file.importWorld",
                      .label   = "Upgrade Legacy World...",
                      .menu    = EditorMenu::File,
                      .order   = 4,
                      .enabled = hasCreatableScene,
                      .invoke  = [this]() { QueueSceneAction(SceneActionKind::IMPORT_DIALOG); }});
        actions->Add({.id    = "file.reloadLayers",
                      .label = "Reload External Layers",
                      .menu  = EditorMenu::File,
                      .order = 5,
                      .enabled =
                          [this]() {
                              return worldDocument && !worldDocument->GetLayerPaths().empty() && playSession.GetState() == PlayState::Editing &&
                                     (!viewportController || !viewportController->HasGesture());
                          },
                      .invoke = [this]() { QueueSceneAction(SceneActionKind::RELOAD_LAYERS); }});
        actions->Add({.id     = "file.open",
                      .label  = "Open Scene...",
                      .icon   = "open",
                      .group  = EditorGroup::File,
                      .menu   = EditorMenu::File,
                      .order  = 1,
                      .invoke = [this]() { QueueSceneAction(SceneActionKind::OPEN_DIALOG); }});
        actions->Add({.id          = "file.save",
                      .label       = "Save Scene",
                      .icon        = "save",
                      .group       = EditorGroup::File,
                      .menu        = EditorMenu::File,
                      .order       = 2,
                      .enabled     = [this]() { return worldDocument && !worldDocument->IsReadOnly(); },
                      .invoke      = [this]() { QueueSceneAction(SceneActionKind::SAVE); },
                      .accelerator = "Ctrl+S"});
        actions->Add({.id      = "file.saveActiveLayer",
                      .label   = "Save Active Layer",
                      .menu    = EditorMenu::File,
                      .submenu = "Scene Layers",
                      .order   = 0,
                      .enabled =
                          [this]() {
                              return worldDocument && !worldDocument->IsReadOnly() && !worldDocument->GetActiveEditLayer().empty();
                          },
                      .invoke  = [this]() { QueueSceneAction(SceneActionKind::SAVE_ACTIVE_LAYER); }});
        actions->Add({.id      = "file.addSubLayer",
                      .label   = "New Work Sublayer",
                      .menu    = EditorMenu::File,
                      .submenu = "Scene Layers",
                      .order   = 1,
                      .enabled =
                          [this]() {
                              return worldDocument && !worldDocument->IsReadOnly() && !worldDocument->GetLayerPaths().empty() &&
                                     playSession.GetState() == PlayState::Editing && (!viewportController || !viewportController->HasGesture());
                          },
                      .invoke  = [this]() { QueueSceneAction(SceneActionKind::ADD_SUBLAYER); }});
        actions->Add({.id      = "file.toggleMuteLayer",
                      .label   = "Toggle Mute Active Sublayer",
                      .menu    = EditorMenu::File,
                      .submenu = "Scene Layers",
                      .order   = 2,
                      .enabled =
                          [this]() {
                              if (!worldDocument || worldDocument->IsReadOnly() || playSession.GetState() != PlayState::Editing) {
                                  return false;
                              }
                              const auto layers = worldDocument->GetLayerPaths();
                              return layers.size() > 1 && worldDocument->GetActiveEditLayer() != layers.front();
                          },
                      .invoke  = [this]() { QueueSceneAction(SceneActionKind::TOGGLE_MUTE_LAYER, worldDocument ? worldDocument->GetActiveEditLayer() : ""); }});
        actions->Add({.id      = "file.savePrefab",
                      .label   = "Save Selection as Prefab",
                      .menu    = EditorMenu::File,
                      .submenu = "Prefabs",
                      .order   = 0,
                      .enabled =
                          [this]() {
                              return worldDocument && !worldDocument->IsReadOnly() && playSession.GetState() == PlayState::Editing &&
                                     selection.GetSelection().size() == 1 && selection.GetSelection().front().type == SelectionType::ENTITY;
                          },
                      .invoke  = [this]() { QueueSceneAction(SceneActionKind::SAVE_PREFAB); }});
        actions->Add({.id      = "file.instantiatePrefab",
                      .label   = "Instantiate Prefab...",
                      .menu    = EditorMenu::File,
                      .submenu = "Prefabs",
                      .order   = 1,
                      .enabled =
                          [this]() {
                              return worldDocument && !worldDocument->IsReadOnly() && playSession.GetState() == PlayState::Editing;
                          },
                      .invoke  = [this]() {
                          FileBrowserRequest request;
                          request.mode      = FileBrowserMode::OPEN_FILE;
                          request.title     = "Instantiate Prefab";
                          request.directory = WorldBasePath();
                          request.filters   = {{"Prefab (*.prefab.world)", {"world"}}};
                          const auto expectedProject  = project.Dir();
                          const auto expectedDocument = worldDocument;
                          shell.OpenFileBrowser(request, [this, expectedProject, expectedDocument](const FileBrowserResult &result) {
                              if (result.accepted && project.Dir() == expectedProject && worldDocument == expectedDocument) {
                                  QueueSceneAction(SceneActionKind::INSTANTIATE_PREFAB, result.path);
                              }
                          });
                      }});
        actions->Add({.id          = "file.close",
                      .label       = "Close Scene",
                      .menu        = EditorMenu::File,
                      .order       = 3,
                      .enabled     = [this]() { return worldDocument != nullptr; },
                      .invoke      = [this]() { QueueSceneAction(SceneActionKind::CLOSE); },
                      .accelerator = "Ctrl+W"});
        actions->Add({.id = "file.quit", .label = "Quit", .menu = EditorMenu::File, .order = 9, .invoke = [this]() { Quit(); }});
        RefreshActorCreationActions();
        RefreshLayerActions();
        struct ComponentMenuItem {
            Uuid        type;
            std::string category;
            int32_t     order = 0;
            std::string label;
            bool        allowAdd    = true;
            bool        allowRemove = true;
        };
        std::vector<ComponentMenuItem> componentItems;
        auto                          *editorRegistry = ComponentEditorRegistry::Get();
        for (const auto &[typeId, component] : ComponentFactory::Get()->GetAll()) {
            const auto       *editorDesc = editorRegistry->Find(typeId);
            ComponentMenuItem item;
            item.type        = typeId;
            item.category    = (editorDesc && !editorDesc->menuCategory.empty()) ? editorDesc->menuCategory : component.defaultGroup;
            item.order       = editorDesc ? editorDesc->menuOrder : 0;
            item.label       = (editorDesc && !editorDesc->displayName.empty()) ? editorDesc->displayName : std::string(component.name);
            item.allowAdd    = editorRegistry->AllowsEditorAdd(typeId);
            item.allowRemove = editorRegistry->AllowsEditorRemove(typeId);
            componentItems.push_back(std::move(item));
        }
        std::sort(componentItems.begin(), componentItems.end(), [](const ComponentMenuItem &a, const ComponentMenuItem &b) {
            if (a.category != b.category)
                return a.category < b.category;
            if (a.order != b.order)
                return a.order < b.order;
            return a.label < b.label;
        });
        for (const auto &item : componentItems) {
            const auto type = item.type;
            if (item.allowAdd) {
                actions->Add(
                    {.id      = "scene.component.add." + type.ToString(),
                     .label   = item.label,
                     .menu    = EditorMenu::Edit,
                     .submenu = "Add Component",
                     .order   = 29,
                     .enabled = [this, type]() { return playSession.GetState() == PlayState::Editing && worldEditor->CanAddComponent(type); },
                     .invoke  = [this, type]() { worldEditor->RequestAddComponent(type); }});
            }
            if (item.allowRemove) {
                actions->Add(
                    {.id      = "scene.component.remove." + type.ToString(),
                     .label   = item.label,
                     .menu    = EditorMenu::Edit,
                     .submenu = "Remove Component",
                     .order   = 29,
                     .enabled = [this, type]() { return playSession.GetState() == PlayState::Editing && worldEditor->CanRemoveComponent(type); },
                     .invoke  = [this, type]() { worldEditor->RequestRemoveComponent(type); }});
            }
        }
        actions->Add({.id    = "scene.delete",
                      .label = "Delete Scene Object",
                      .menu  = EditorMenu::Edit,
                      .order = 30,
                      .enabled =
                          [this]() {
                              return worldDocument && worldDocument->AllowsStructuralEditing() && !selection.IsEmpty() &&
                                     selection.GetSelection().front().type == SelectionType::ENTITY && playSession.GetState() == PlayState::Editing;
                          },
                      .invoke =
                          [this]() {
                              viewportController->Cancel();
                              worldEditor->DeleteSelection();
                          },
                      .accelerator = "Delete"});
        const auto structureEnabled = [this]() {
            return worldDocument && worldDocument->SupportsStructureCommands() && worldDocument->AllowsStructuralEditing() &&
                   playSession.GetState() == PlayState::Editing && selection.GetSelection().size() == 1 &&
                   selection.GetSelection().front().type == SelectionType::ENTITY;
        };
        actions->Add({.id          = "scene.duplicate",
                      .label       = "Duplicate Subtree",
                      .menu        = EditorMenu::Edit,
                      .order       = 31,
                      .enabled     = structureEnabled,
                      .invoke      = [this]() { worldEditor->RequestStructure(SceneStructureOperation::DUPLICATE_SUBTREE); },
                      .accelerator = "Ctrl+D"});
        actions->Add({.id      = "scene.structure.edit",
                      .label   = "Object Structure...",
                      .menu    = EditorMenu::Edit,
                      .order   = 32,
                      .enabled = structureEnabled,
                      .invoke  = [this]() { QueueStructureSettings(); }});
        actions->Add({.id      = "scene.parent.select",
                      .label   = "Use Selected Object as Parent",
                      .menu    = EditorMenu::Edit,
                      .submenu = "Object Structure",
                      .order   = 33,
                      .enabled = structureEnabled,
                      .invoke  = [this]() {
                          PropertyModel model(PropertyObject{&structureSettings, GetTypeNode(TypeInfo<SceneStructureSettings>::RegisteredId())});
                          for (const auto &field : model.GetDescriptors()) {
                              if (field.GetName() == "parent" &&
                                  model.Edit(field, Any(selection.GetSelection().front().id.ToString()), structureSettingsCommands))
                                  EditorCore::GetPropertyChanges().Notify();
                          }
                      }});
        const auto applyStructureEnabled = [this]() {
            return worldDocument && structureSettingsDocument.lock() == worldDocument && worldDocument->AllowsStructuralEditing() &&
                   structureSettingsExpected.revision == worldDocument->GetEditRevision() && playSession.GetState() == PlayState::Editing;
        };
        actions->Add({.id      = "scene.rename.apply",
                      .label   = "Apply Object Name",
                      .menu    = EditorMenu::Edit,
                      .submenu = "Object Structure",
                      .order   = 34,
                      .enabled = applyStructureEnabled,
                      .invoke  = [this]() { ApplyStructureSettings(SceneStructureOperation::RENAME); }});
        actions->Add({.id      = "scene.reparent.apply",
                      .label   = "Apply Parent (Keep World Transform)",
                      .menu    = EditorMenu::Edit,
                      .submenu = "Object Structure",
                      .order   = 35,
                      .enabled = applyStructureEnabled,
                      .invoke  = [this]() { ApplyStructureSettings(SceneStructureOperation::REPARENT); }});
        const auto addClearTransform = [this, actions](const char *id, const char *label, SceneTransformOperation operation, int order) {
            actions->Add({.id    = id,
                          .label = label,
                          .menu  = EditorMenu::Edit,
                          .order = order,
                          .enabled =
                              [this, operation]() {
                                  return worldDocument && playSession.GetState() == PlayState::Editing && selection.GetSelection().size() == 1 &&
                                         selection.GetSelection().front().type == SelectionType::ENTITY &&
                                         worldDocument->CanEditTransform(selection.GetSelection().front().id, operation);
                              },
                          .invoke =
                              [this, operation]() {
                                  viewportController->Cancel();
                                  SceneTransformState state;
                                  if (worldDocument && selection.GetSelection().size() == 1 &&
                                      worldDocument->ReadTransform(selection.GetSelection().front().id, state)) {
                                      auto       command   = worldDocument->MakeClearTransformCommand(state, operation);
                                      const auto submitted = EditorCore::GetCommandService().RequestExecute(std::move(command));
                                      if (submitted == CommandSubmission::REJECTED)
                                          LOG_E(TAG, "Cannot clear transform override: %s", worldDocument->GetLastError().c_str());
                                  }
                              },
                          .visible = [this]() { return worldDocument && worldDocument->GetPropertySource(); }});
        };
        addClearTransform("scene.translation.clear", "Clear Position Override", SceneTransformOperation::TRANSLATE, 36);
        addClearTransform("scene.rotation.clear", "Clear Rotation Override", SceneTransformOperation::ROTATE, 37);
        addClearTransform("scene.scale.clear", "Clear Scale Override", SceneTransformOperation::SCALE, 38);
        actions->Add({.id      = "scene.history.clear",
                      .label   = "Clear Scene History",
                      .menu    = EditorMenu::Edit,
                      .order   = 39,
                      .enabled = [this]() { return worldDocument && playSession.GetState() == PlayState::Editing; },
                      .invoke  = [this]() { QueueHistory(SceneActionKind::CLEAR_HISTORY); }});
        actions->Add({.id          = "edit.undo",
                      .label       = "Undo",
                      .icon        = "undo",
                      .group       = EditorGroup::History,
                      .menu        = EditorMenu::Edit,
                      .order       = 0,
                      .enabled     = [this]() { return shell.ActiveCommands().CanUndo() || viewportController->HasGesture(); },
                      .invoke      = [this]() { shell.ActiveCommands().RequestUndo(); },
                      .accelerator = "Ctrl+Z"});
        actions->Add({.id          = "edit.redo",
                      .label       = "Redo",
                      .icon        = "redo",
                      .group       = EditorGroup::History,
                      .menu        = EditorMenu::Edit,
                      .order       = 1,
                      .enabled     = [this]() { return shell.ActiveCommands().CanRedo() || viewportController->HasGesture(); },
                      .invoke      = [this]() { shell.ActiveCommands().RequestRedo(); },
                      .accelerator = "Ctrl+Y, Ctrl+Shift+Z"});
        actions->Add({.id = "view.profiler", .label = "FrameGraph Profiler", .menu = EditorMenu::View, .order = 3, .invoke = [this]() {
                          shell.SetPanelVisible("profiler", true);
                      }});
        actions->Add({.id        = "view.profiler_overlay",
                      .label     = "Profiler Overlay",
                      .menu      = EditorMenu::View,
                      .submenu   = "Viewport",
                      .order     = 30,
                      .invoke    = [this]() { viewportController->ToggleOverlay(ViewportOverlayFlagBit::PROFILER); },
                      .checkable = true,
                      .checked   = [this]() { return viewportController->HasOverlay(ViewportOverlayFlagBit::PROFILER); }});
        actions->Add(
            {.id = "view.reset", .label = "Reset Layout", .menu = EditorMenu::View, .order = 5, .invoke = [this]() { shell.ResetLayout(); }});
        actions->Add({.id = "view.assets", .label = "Assets", .menu = EditorMenu::View, .order = 4, .invoke = [this]() {
                          shell.SetPanelVisible("assets", true);
                      }});
        actions->Add({.id = "help.demo", .label = "Demo", .menu = EditorMenu::Help, .order = 0, .invoke = [this]() {
                          shell.SetPanelVisible("refldemo", true);
                      }});
        actions->Add(
            {.id = "help.about", .label = "About", .menu = EditorMenu::Help, .order = 1, .invoke = []() { LOG_I(TAG, "SkyEngine Editor"); }});

        // Asset browser actions. Enablement is driven by the current asset selection + mount
        // writability, so the toolbar, menus, shortcuts, and the panel context menu agree.
        {
            EditorAssetCatalog *assetCatalog  = EditorAssetCatalog::Get();
            auto                selectedAsset = [this]() -> sky::Uuid {
                for (const auto &item : selection.GetSelection()) {
                    if (item.type == SelectionType::ASSET) {
                        return item.id;
                    }
                }
                return {};
            };
            auto selectedWritable = [this, assetCatalog]() -> bool {
                for (const auto &item : selection.GetSelection()) {
                    if (item.type != SelectionType::ASSET) {
                        continue;
                    }
                    EditorAssetItem entry;
                    if (assetCatalog != nullptr && assetCatalog->Find(item.id, entry)) {
                        return entry.writable;
                    }
                }
                return false;
            };
            auto selectedItem = [this, assetCatalog]() -> EditorAssetItem {
                for (const auto &item : selection.GetSelection()) {
                    if (item.type != SelectionType::ASSET) {
                        continue;
                    }
                    EditorAssetItem entry;
                    if (assetCatalog != nullptr && assetCatalog->Find(item.id, entry)) {
                        return entry;
                    }
                }
                return {};
            };

            // Global Assets menu: only collection-scoped operations (no current selection needed).
            actions->Add({.id = "asset.refresh", .label = "Refresh", .menu = EditorMenu::Assets, .order = 0, .invoke = [assetCatalog]() {
                              if (assetCatalog != nullptr) {
                                  assetCatalog->Refresh();
                              }
                          }});
            actions->Add({.id = "asset.new", .label = "New Asset", .menu = EditorMenu::Assets, .order = 1, .invoke = []() {
                              LOG_I(TAG, "New Asset (not implemented)");
                          }});
            actions->Add({.id = "asset.import", .label = "Import...", .menu = EditorMenu::Assets, .order = 2, .invoke = [this, assetCatalog]() {
                              FileBrowserRequest request;
                              request.mode      = FileBrowserMode::OPEN_FILE;
                              request.title     = "Import Asset";
                              request.directory = project.Dir();
                              shell.OpenFileBrowser(request, [assetCatalog](const FileBrowserResult &result) {
                                  if (!result.accepted || assetCatalog == nullptr) {
                                      return;
                                  }
                                  const std::filesystem::path source(result.path);
                                  const std::string           dest = "Project/" + source.filename().string();
                                  AssetMutationService::Get()->Import(result.path, dest, true);
                              });
                          }});
            actions->Add({.id = "asset.cookAll", .label = "Cook All Sources", .menu = EditorMenu::Assets, .order = 3, .invoke = []() {
                              AssetCookService::Get()->RequestCookAll();
                          }});

            // Menu-less actions are scoped to the Asset Browser selection.
            actions->Add({.id      = "asset.open",
                          .label   = "Open",
                          .enabled = [selectedAsset]() { return static_cast<bool>(selectedAsset()); },
                          .invoke  = [this, selectedAsset]() { QueueSceneAction(SceneActionKind::OPEN_ASSET, {}, {}, selectedAsset()); }});
            actions->Add({.id      = "asset.cook",
                          .label   = "Cook",
                          .enabled = [selectedAsset]() { return static_cast<bool>(selectedAsset()); },
                          .invoke =
                              [assetCatalog, selectedAsset]() {
                                  if (assetCatalog != nullptr) {
                                      AssetCookService::Get()->RequestCook(selectedAsset());
                                  }
                              }});
            actions->Add({.id      = "asset.copyReference",
                          .label   = "Copy Reference",
                          .enabled = [selectedAsset]() { return static_cast<bool>(selectedAsset()); },
                          .invoke  = [selectedAsset]() { LOG_I(TAG, "asset reference: %s", selectedAsset().ToString().c_str()); }});
            actions->Add({.id      = "asset.showInExplorer",
                          .label   = "Show in Explorer",
                          .enabled = [selectedAsset]() { return static_cast<bool>(selectedAsset()); },
                          .invoke =
                              [selectedAsset]() {
                                  std::string absolute;
                                  if (auto *db = sky::AssetDataBase::Get(); db != nullptr && db->GetAbsoluteSourcePath(selectedAsset(), absolute)) {
                                      sky::Platform::Get()->RevealInFileExplorer(absolute);
                                  }
                              }});
            actions->Add({.id      = "asset.findReferences",
                          .label   = "Find References",
                          .enabled = [selectedAsset]() { return static_cast<bool>(selectedAsset()); },
                          .invoke  = []() { LOG_I(TAG, "Find References (not implemented)"); }});
            actions->Add({.id = "asset.rename", .label = "Rename", .enabled = selectedWritable, .invoke = [this]() { shell.BeginAssetRename(); }});
            actions->Add({.id = "asset.move", .label = "Move", .enabled = selectedWritable, .invoke = [this]() {
                              shell.BeginAssetRename(); // the inline editor accepts a full path
                          }});
            actions->Add({.id = "asset.duplicate", .label = "Duplicate", .enabled = selectedWritable, .invoke = [assetCatalog, selectedItem]() {
                              const EditorAssetItem item = selectedItem();
                              if (assetCatalog == nullptr || item.path.empty()) {
                                  return;
                              }
                              const auto        dot    = item.path.rfind('.');
                              const auto        slash  = item.path.rfind('/');
                              const bool        hasExt = dot != std::string::npos && (slash == std::string::npos || dot > slash);
                              const std::string base   = hasExt ? item.path.substr(0, dot) : item.path;
                              const std::string ext    = hasExt ? item.path.substr(dot) : std::string{};
                              AssetMutationService::Get()->Duplicate(item.path, base + "_copy" + ext);
                          }});
            actions->Add({.id = "asset.delete", .label = "Delete", .enabled = selectedWritable, .invoke = [selectedAsset]() {
                              if (const auto status = AssetMutationService::Get()->Delete(selectedAsset()); !status)
                                  LOG_E(TAG, "Asset deletion failed: %s", status.Describe().c_str());
                          }});
        }
        actions->Add({.id      = "play.play",
                      .label   = "Play",
                      .icon    = "play",
                      .group   = EditorGroup::Play,
                      .order   = 0,
                      .enabled = [this]() { return worldDocument && playSession.GetState() != PlayState::Playing; },
                      .invoke  = [this]() { QueueSceneAction(SceneActionKind::PLAY); }});
        actions->Add({.id      = "play.pause",
                      .label   = "Pause",
                      .icon    = "pause",
                      .group   = EditorGroup::Play,
                      .order   = 1,
                      .enabled = [this]() { return playSession.GetState() == PlayState::Playing; },
                      .invoke  = [this]() { QueueSceneAction(SceneActionKind::PAUSE); }});
        actions->Add({.id      = "play.stop",
                      .label   = "Stop",
                      .icon    = "stop",
                      .group   = EditorGroup::Play,
                      .order   = 2,
                      .enabled = [this]() { return playSession.GetState() != PlayState::Editing; },
                      .invoke  = [this]() { QueueSceneAction(SceneActionKind::STOP); }});
    }
} // namespace sky::editor
