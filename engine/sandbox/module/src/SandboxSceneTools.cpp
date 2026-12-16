//
// Created on 2026/12/06.
//

#include <editor/sandbox/SandboxModule.h>

#include <content/editor/WorldEditorState.h>
#include <core/logger/Logger.h>
#include <editor/core/EditorCore.h>
#include <editor/core/actor/EditorActorCreation.h>
#include <editor/core/extension/EditorActionRegistry.h>
#include <editor/core/property/EditorPropertySource.h>
#include <filesystem>
#include <framework/world/ComponentFactory.h>
#include <optional>

namespace {
    constexpr const char *TAG = "SandboxModule";
}

namespace sky::editor {

    void SandboxModule::QueueStructureSettings()
    {
        if (!worldDocument || !worldDocument->SupportsStructureCommands() || pendingSceneActions.size() >= 32 ||
            selection.GetSelection().size() != 1 || selection.GetSelection().front().type != SelectionType::ENTITY)
            return;
        PendingSceneAction request{SceneActionKind::STRUCTURE_SETTINGS, {}, {}, project.Dir(), {}, worldDocument};
        if (!worldDocument->ReadTransform(selection.GetSelection().front().id, request.structure.expected))
            return;
        pendingSceneActions.push_back(std::move(request));
    }

    void SandboxModule::OpenStructureSettings(const SceneTransformState &expected)
    {
        if (viewportController)
            viewportController->Cancel();
        SceneTransformState current;
        if (!worldDocument || !worldDocument->ReadTransform(expected.entity, current) || current.revision != expected.revision ||
            current.incarnation != expected.incarnation) {
            SceneFailure("Object Structure was cancelled because its target changed");
            return;
        }
        structureSettingsExpected = current;
        structureSettingsDocument = worldDocument;
        structureSettingsCommands.Clear();
        structureSettings.target = structureSettingsExpected.entity.ToString();
        structureSettings.parent = structureSettingsExpected.parent ? structureSettingsExpected.parent.ToString() : std::string{};
        const auto *actor        = worldDocument->GetWorld()->GetActorByUuid(structureSettingsExpected.entity);
        structureSettings.name   = actor ? actor->GetName() : std::string{};
        EditorCore::GetPropertyChanges().Notify();
        shell.SetPanelVisible("scene.structure", true);
    }

    void SandboxModule::ApplyStructureSettings(SceneStructureOperation operation)
    {
        if (!worldDocument || structureSettingsDocument.lock() != worldDocument ||
            structureSettingsExpected.revision != worldDocument->GetEditRevision()) {
            SceneFailure("Reopen Object Structure because its document or revision changed");
            return;
        }
        SceneStructureRequest request;
        request.operation = operation;
        request.expected  = structureSettingsExpected;
        request.name      = structureSettings.name;
        if (operation == SceneStructureOperation::REPARENT && !structureSettings.parent.empty()) {
            const auto &text = structureSettings.parent;
            if (text.size() != 36 || text[8] != '-' || text[13] != '-' || text[18] != '-' || text[23] != '-' ||
                !(request.parent = Uuid::CreateFromString(text))) {
                SceneFailure("Parent must be an existing object UUID, or empty for the scene root");
                return;
            }
            SceneTransformState parent;
            if (!worldDocument->ReadTransform(request.parent, parent)) {
                SceneFailure("Parent object no longer exists");
                return;
            }
            request.parentIncarnation = parent.incarnation;
        }
        if (!worldDocument->CanStructure(request) || !QueueStructure(request))
            SceneFailure("This object structure change is unavailable: " + worldDocument->GetLastError());
    }

    void SandboxModule::BindWorldEditor(SceneDocument *document)
    {
        if (viewportController)
            viewportController->Bind(document);
        if (worldEditor)
            worldEditor->Bind(document);
        shell.SetWorldDocument(document);
        if (document)
            document->ReleaseRetiredProjection();
    }

    void SandboxModule::SetGizmoVisualProvider(std::shared_ptr<const IGizmoVisualProvider> provider)
    {
        gizmoVisualProvider = std::move(provider);
        if (viewportController)
            viewportController->SetVisualProvider(gizmoVisualProvider);
    }

    void SandboxModule::RefreshViewportSpeedAction()
    {
        viewportController->settings.Normalize();
        displayedViewportSpeed = viewportController->settings.speed;
        EditorAction action;
        action.id     = "viewport.settings";
        action.label  = "Camera speed: " + std::to_string(viewportController->settings.speed) + " units/s - Controls";
        action.icon   = "camera-speed";
        action.group  = EditorGroup::Navigation;
        action.menu   = EditorMenu::View;
        action.order  = 41;
        action.invoke = [this]() {
            viewportController->Cancel();
            shell.SetPanelVisible("viewport.controls", true);
        };
        EditorActionRegistry::Get()->Add(std::move(action));
    }

    void SandboxModule::RegisterViewportActions()
    {
        const auto eligible = [this]() {
            return viewportController->IsEditing() && shell.IsPanelInputActive("viewport") &&
                   (!viewportController->HasGesture() || viewportController->HasPendingPick());
        };
        const auto add = [this, eligible](const char *id, const char *label, const char *icon, const char *key, int order,
                                          std::function<void()> invoke, std::function<bool()> checked = {}) {
            EditorAction action;
            action.id                  = id;
            action.label               = label;
            action.icon                = icon;
            action.group               = EditorGroup::Viewport;
            action.menu                = EditorMenu::View;
            action.submenu             = "Viewport";
            action.order               = order;
            action.enabled             = [this]() { return viewportController->IsEditing(); };
            action.invoke              = std::move(invoke);
            action.accelerator         = key;
            action.checkable           = static_cast<bool>(checked);
            action.checked             = std::move(checked);
            action.acceleratorEligible = eligible;
            EditorActionRegistry::Get()->Add(std::move(action));
        };
        struct ToolAction {
            const char *id, *label, *icon, *key;
            GizmoTool   tool;
        };
        for (const auto &entry : {ToolAction{"viewport.select", "Select (Q)", "select", "Q", GizmoTool::SELECT},
                                  ToolAction{"viewport.translate", "Translate (W)", "translate", "W", GizmoTool::TRANSLATE},
                                  ToolAction{"viewport.rotate", "Rotate (E)", "rotate", "E", GizmoTool::ROTATE},
                                  ToolAction{"viewport.scale", "Scale (R)", "scale", "R", GizmoTool::SCALE}}) {
            const auto tool = entry.tool;
            add(
                entry.id, entry.label, entry.icon, entry.key, 20 + static_cast<int>(tool), [this, tool]() { viewportController->SetTool(tool); },
                [this, tool]() { return viewportController->GetTool() == tool; });
            auto action    = *EditorActionRegistry::Get()->Find(entry.id);
            action.enabled = [this, tool]() {
                return viewportController->IsEditing() &&
                       (tool == GizmoTool::SELECT || !worldDocument || !worldDocument->GetPropertySource() || viewportController->CanTransform(tool));
            };
            EditorActionRegistry::Get()->Add(std::move(action));
        }
        add(
            "viewport.space", "Local coordinates (X)", "coordinates", "X", 25, [this]() { viewportController->ToggleSpace(); },
            [this]() { return viewportController->IsLocal(); });
        auto space    = *EditorActionRegistry::Get()->Find("viewport.space");
        space.enabled = [this]() { return viewportController->IsEditing() && viewportController->GetTool() != GizmoTool::SCALE; };
        EditorActionRegistry::Get()->Add(std::move(space));
        add(
            "viewport.snap", "Snap (G)", "snap", "G", 26, [this]() { viewportController->ToggleSnap(); },
            [this]() { return viewportController->IsSnapping(); });
        EditorAction focus;
        focus.id                  = "viewport.focus";
        focus.label               = "Focus selection (F)";
        focus.icon                = "focus";
        focus.group               = EditorGroup::Viewport;
        focus.order               = 27;
        focus.enabled             = [this]() { return viewportController->CanTransform(); };
        focus.invoke              = [this]() { viewportController->FocusSelection(); };
        focus.accelerator         = "F";
        focus.acceleratorEligible = eligible;
        EditorActionRegistry::Get()->Add(std::move(focus));
        EditorAction cancel;
        cancel.id                  = "viewport.cancel";
        cancel.label               = "Cancel viewport gesture";
        cancel.enabled             = [this]() { return viewportController->HasGesture(); };
        cancel.invoke              = [this]() { viewportController->Cancel(); };
        cancel.accelerator         = "Esc";
        cancel.acceleratorEligible = [this]() { return shell.IsPanelInputActive("viewport") && viewportController->HasGesture(); };
        EditorActionRegistry::Get()->Add(std::move(cancel));
        for (const bool faster : {false, true}) {
            EditorAction speed;
            speed.id     = faster ? "viewport.faster" : "viewport.slower";
            speed.label  = faster ? "Increase camera speed" : "Decrease camera speed";
            speed.icon   = faster ? "speed-up" : "speed-down";
            speed.group  = EditorGroup::Navigation;
            speed.order  = faster ? 42 : 40;
            speed.invoke = [this, faster]() {
                const float   value = std::clamp(viewportController->settings.speed * (faster ? 2.f : .5f), .01f, 1000.f);
                PropertyModel model(PropertyObject{&viewportController->settings, GetTypeNode(TypeInfo<ViewportControlSettings>::RegisteredId())});
                for (const auto &property : model.GetDescriptors()) {
                    if (property.GetName() == "speed") {
                        viewportSettingsCommands.Execute(property.MakeEditCommand(Any(value)));
                        break;
                    }
                }
                RefreshViewportSpeedAction();
                EditorCore::GetPropertyChanges().Notify();
            };
            EditorActionRegistry::Get()->Add(std::move(speed));
        }
        RefreshViewportSpeedAction();
    }

    bool SandboxModule::CanClearOpinion(const Uuid &entity, const Uuid &type, const std::string &member) const
    {
        PropertyDescriptor property;
        return ResolveClearOpinion(entity, type, member, property);
    }

    bool SandboxModule::ResolveClearOpinion(const Uuid &entity, const Uuid &type, const std::string &member, PropertyDescriptor &property) const
    {
        if (!worldDocument || !worldEditor || playSession.GetState() != PlayState::Editing)
            return false;
        for (const auto &object : worldEditor->Resolve(entity)) {
            if (!object.type || !object.type->info || object.type->info->registeredId != type)
                continue;
            for (const auto &candidate : PropertyModel::BuildDescriptors(object.object, object.type)) {
                if (candidate.GetName() == member) {
                    if (!worldEditor->CanClearOpinion(entity, candidate))
                        return false;
                    property = candidate;
                    return true;
                }
            }
        }
        return false;
    }

    UndoCommandPtr SandboxModule::MakeOpinionCommand(const Uuid &entity, const Uuid &type, const std::string &member)
    {
        PropertyDescriptor property;
        return ResolveClearOpinion(entity, type, member, property) ? worldEditor->MakeClearOpinionCommand(entity, property) : UndoCommandPtr{};
    }

    void SandboxModule::RefreshOpinionActions()
    {
        const Uuid entity   = selection.GetSelection().size() == 1 && selection.GetSelection().front().type == SelectionType::ENTITY
                                  ? selection.GetSelection().front().id
                                  : Uuid{};
        const auto revision = worldDocument ? worldDocument->GetEditRevision() : 0;
        if (opinionDocument.lock() == worldDocument && opinionEntity == entity && opinionRevision == revision)
            return;
        auto *actions = EditorActionRegistry::Get();
        for (const auto &id : opinionActions)
            actions->Remove("global", id);
        opinionActions.clear();
        opinionDocument = worldDocument;
        opinionEntity   = entity;
        opinionRevision = revision;
        if (!worldDocument)
            return;
        const auto configNames = worldDocument->AllowsWorldConfiguration() && !worldDocument->AllowsDirectWorldEditing()
                                     ? worldDocument->GetSubSystemNames()
                                     : std::vector<std::string>{};
        for (const auto &name : configNames) {
            auto       *config = worldDocument->EnsureSubSystemConfig(name);
            const auto *node   = config ? GetTypeNode(*config) : nullptr;
            if (!node)
                continue;
            for (const auto &property : PropertyModel::BuildDescriptors(config->Data(), node)) {
                if (!worldDocument->CanClearConfigOpinion(name, property))
                    continue;
                const auto member   = property.GetName();
                const auto actionId = "scene.config.clear." + name + "." + member;
                const auto resolve  = [this, expected = std::weak_ptr<SceneDocument>(worldDocument), name, member,
                                      revision]() -> std::optional<PropertyDescriptor> {
                    if (expected.lock() != worldDocument || !worldDocument || worldDocument->GetEditRevision() != revision ||
                        playSession.GetState() != PlayState::Editing)
                        return {};
                    auto       *value = worldDocument->EnsureSubSystemConfig(name);
                    const auto *type  = value ? GetTypeNode(*value) : nullptr;
                    if (!type)
                        return {};
                    for (const auto &field : PropertyModel::BuildDescriptors(value->Data(), type))
                        if (field.GetName() == member && worldDocument->CanClearConfigOpinion(name, field))
                            return field;
                    return {};
                };
                actions->Add({.id      = actionId,
                              .label   = name + ": " + property.GetDisplayName(),
                              .menu    = EditorMenu::Edit,
                              .submenu = "Clear Authored Opinion",
                              .order   = 41,
                              .enabled = [resolve]() { return resolve().has_value(); },
                              .invoke =
                                  [this, name, resolve]() {
                                      const auto field    = resolve();
                                      const auto document = worldDocument;
                                      if (field && document &&
                                          EditorCore::GetCommandService().RequestExecute(document->MakeClearConfigOpinionCommand(name, *field)) ==
                                              CommandSubmission::REJECTED)
                                          SceneFailure("Cannot clear World configuration opinion: " + document->GetLastError());
                                  }});
                opinionActions.push_back(actionId);
            }
            bool enabled = false;
            if (!worldDocument->AllowsDirectWorldEditing() && worldDocument->CanEditWorldConfiguration(name) &&
                worldDocument->IsSubSystemEnabled(name, enabled)) {
                const auto actionId = "scene.config.remove." + name;
                const auto current  = [this, expected = std::weak_ptr<SceneDocument>(worldDocument), name, revision]() {
                    bool active = false;
                    return expected.lock() == worldDocument && worldDocument && worldDocument->GetEditRevision() == revision &&
                           playSession.GetState() == PlayState::Editing && worldDocument->CanEditWorldConfiguration(name) &&
                           worldDocument->IsSubSystemEnabled(name, active);
                };
                actions->Add({.id      = actionId,
                              .label   = "Remove " + name + " configuration",
                              .menu    = EditorMenu::Edit,
                              .submenu = "World Configuration",
                              .order   = 42,
                              .enabled = current,
                              .invoke  = [this, name, current]() {
                                  if (!current())
                                      return;
                                  const auto document = worldDocument;
                                  if (EditorCore::GetCommandService().RequestExecute(document->MakeRemoveSubSystemCommand(name)) ==
                                      CommandSubmission::REJECTED)
                                      SceneFailure("Cannot remove World configuration: " + document->GetLastError());
                              }});
                opinionActions.push_back(actionId);
            }
        }
        if (!worldDocument->GetPropertySource() || !entity)
            return;
        for (const auto &object : worldEditor->Resolve(entity)) {
            if (!object.type || !object.type->info)
                continue;
            const auto type = object.type->info->registeredId;
            for (const auto &property : PropertyModel::BuildDescriptors(object.object, object.type)) {
                if (!worldEditor->CanClearOpinion(entity, property))
                    continue;
                const auto member   = property.GetName();
                const auto actionId = "scene.opinion.clear." + type.ToString() + "." + member;
                actions->Add({.id      = actionId,
                              .label   = std::string(object.type->info->name) + ": " + property.GetDisplayName(),
                              .menu    = EditorMenu::Edit,
                              .submenu = "Clear Authored Opinion",
                              .order   = 40,
                              .enabled =
                                  [this, expected = std::weak_ptr<SceneDocument>(worldDocument), entity, type, member, revision]() {
                                      return expected.lock() == worldDocument && worldDocument && worldDocument->GetEditRevision() == revision &&
                                             selection.GetSelection().size() == 1 && selection.GetSelection().front().id == entity &&
                                             CanClearOpinion(entity, type, member);
                                  },
                              .invoke =
                                  [this, expected = std::weak_ptr<SceneDocument>(worldDocument), entity, type, member, revision]() {
                                      if (expected.lock() != worldDocument || !worldDocument || worldDocument->GetEditRevision() != revision)
                                          return;
                                      const auto submitted = EditorCore::GetCommandService().RequestExecute(MakeOpinionCommand(entity, type, member));
                                      if (submitted == CommandSubmission::REJECTED)
                                          SceneFailure("Cannot clear authored opinion: " + worldDocument->GetLastError());
                                  }});
                opinionActions.push_back(actionId);
            }
        }
    }

    void SandboxModule::RefreshActorCreationActions()
    {
        auto *creators = EditorActorCreation::Get();
        if (creationRevision == creators->GetRevision() && creationDocument.lock() == worldDocument)
            return;
        auto *actions = EditorActionRegistry::Get();
        for (const auto &id : creationActions)
            actions->Remove("global", id);
        creationActions.clear();
        creationDocument = worldDocument;
        creationRevision = creators->GetRevision();
        if (worldDocument && worldDocument->SupportsStructureCommands()) {
            for (const auto &creator : worldDocument->GetCreationTypes()) {
                const auto id       = creator.id;
                const auto actionId = "scene.create." + id;
                actions->Add({.id      = actionId,
                              .label   = creator.label,
                              .menu    = EditorMenu::Edit,
                              .submenu = "Create",
                              .order   = 20 + creator.order,
                              .enabled =
                                  [this, expected = std::weak_ptr<SceneDocument>(worldDocument)]() {
                                      return expected.lock() == worldDocument && worldDocument && worldDocument->AllowsStructuralEditing() &&
                                             playSession.GetState() == PlayState::Editing;
                                  },
                              .invoke =
                                  [this, id, expected = std::weak_ptr<SceneDocument>(worldDocument)]() {
                                      if (expected.lock() == worldDocument && worldDocument)
                                          worldEditor->Create(id);
                                  }});
                creationActions.push_back(actionId);
            }
            return;
        }
        for (const auto &[id, creator] : creators->GetTools()) {
            const auto actionId = "scene.create." + id;
            actions->Add({.id      = actionId,
                          .label   = creator->label,
                          .menu    = EditorMenu::Edit,
                          .submenu = "Create",
                          .order   = 20 + creator->order,
                          .enabled =
                              [this, id, identity = std::weak_ptr<const ActorCreation>(creator)]() {
                                  const auto current = identity.lock();
                                  return current && worldDocument && worldDocument->AllowsStructuralEditing() &&
                                         playSession.GetState() == PlayState::Editing && current == EditorActorCreation::Get()->Find(id);
                              },
                          .invoke =
                              [this, id, identity = std::weak_ptr<const ActorCreation>(creator)]() {
                                  const auto current = identity.lock();
                                  if (current && current == EditorActorCreation::Get()->Find(id))
                                      worldEditor->Create(id);
                              }});
            creationActions.push_back(actionId);
        }
        creationRevision = creators->GetRevision();
    }

    void SandboxModule::RefreshLayerActions()
    {
        auto *actions = EditorActionRegistry::Get();
        for (const auto &id : layerActions)
            actions->Remove("global", id);
        layerActions.clear();
        if (!worldDocument)
            return;
        const auto layers = worldDocument->GetLayerPaths();
        if (layers.empty())
            return;
        for (size_t i = 0; i < layers.size(); ++i) {
            const std::string &layerPath = layers[i];
            std::string        label     = std::filesystem::path(layerPath).filename().string();
            if (i == 0 && layers.size() > 1) {
                label += " (Assembly Root)";
            } else if (i == layers.size() - 1 && layers.size() > 1) {
                label += " (Base)";
            }
            if (worldDocument->IsLayerMuted(layerPath)) {
                label += " [Muted]";
            }
            const std::string actionId = "file.layer.select." + std::to_string(i);
            actions->Add({.id        = actionId,
                          .label     = label,
                          .menu      = EditorMenu::File,
                          .submenu   = "Scene Layers",
                          .order     = 10 + static_cast<int>(i),
                          .enabled   = [this, expected = std::weak_ptr<SceneDocument>(worldDocument)]() {
                              return expected.lock() == worldDocument && worldDocument && !worldDocument->IsReadOnly() &&
                                     playSession.GetState() == PlayState::Editing;
                          },
                          .invoke    = [this, layerPath, expected = std::weak_ptr<SceneDocument>(worldDocument)]() {
                              if (expected.lock() == worldDocument && worldDocument)
                                  QueueSceneAction(SceneActionKind::SET_EDIT_LAYER, layerPath);
                          },
                          .checkable = true,
                          .checked   = [this, layerPath, expected = std::weak_ptr<SceneDocument>(worldDocument)]() {
                              return expected.lock() == worldDocument && worldDocument && worldDocument->GetActiveEditLayer() == layerPath;
                          }});
            layerActions.push_back(actionId);
        }
    }

} // namespace sky::editor
