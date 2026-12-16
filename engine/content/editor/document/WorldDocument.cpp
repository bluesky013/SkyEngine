//
// Created on 2026/10/07.
//

#include <content/editor/WorldDocument.h>

#include <cmath>
#include <core/logger/Logger.h>
#include <editor/core/EditorCore.h>
#include <editor/core/command/PropertyEditCommand.h>
#include <editor/core/property/PropertyDescriptor.h>
#include <framework/world/TransformComponent.h>

#include <content/assets/WorldSource.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/world/WorldDesc.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include <core/archive/StreamArchive.h>
#include <core/file/FileSystem.h>

#include <sstream>

namespace sky::editor {
    class WorldTransformCommand final : public UndoCommand {
    public:
        WorldTransformCommand(WorldDocument &document, SceneTransformState expected, Transform after)
            : UndoCommand("Transform object"), document(document), lifetime(document.GetEditLifetime()), expected(std::move(expected)), after(after)
        {
        }
        void Do() override
        {
            TryDo();
        }
        void Undo() override
        {
            TryUndo();
        }
        bool TryDo() override
        {
            if (!Apply(expected.local, after, first)) {
                return false;
            }
            first = false;
            return true;
        }
        bool TryUndo() override
        {
            return Apply(after, expected.local, false);
        }
        std::function<void()> TakeCommittedNotification() override
        {
            return std::move(notification);
        }

    private:
        bool Apply(const Transform &before, const Transform &value, bool initial)
        {
            SceneTransformState current;
            if (lifetime.expired() || !document.ReadTransform(expected.entity, current) || current.incarnation != expected.incarnation ||
                current.parent != expected.parent || !SameSceneTransform(current.parentWorld, expected.parentWorld) ||
                !SameSceneTransform(current.local, before) || (initial && current.revision != expected.revision)) {
                LOG_E("Viewport", "Cannot apply transform history: target %s or its editing context is unavailable",
                      expected.entity.ToString().c_str());
                return false;
            }
            auto                  updates   = std::make_shared<PreparedTransformUpdates>();
            std::function<void()> completed = [updates, alive = lifetime] {
                if (!alive.expired())
                    updates->Notify();
            };
            if (!document.ApplyTransformEdit(current, value, *updates))
                return false;
            notification = std::move(completed);
            return true;
        }
        WorldDocument        &document;
        std::weak_ptr<void>   lifetime;
        SceneTransformState   expected;
        Transform             after;
        bool                  first = true;
        std::function<void()> notification;
    };

    namespace {
        bool FiniteTransform(const Transform &value)
        {
            for (size_t i = 0; i < 3; ++i) {
                if (!std::isfinite(value.translation[i]) || !std::isfinite(value.scale[i])) {
                    return false;
                }
            }
            for (const auto component : value.rotation.v) {
                if (!std::isfinite(component)) {
                    return false;
                }
            }
            return true;
        }
    } // namespace

    bool WorldDocument::CanEditTransform(const Uuid &entity, SceneTransformOperation operation) const
    {
        if (IsReadOnly() || (operation != SceneTransformOperation::TRANSLATE && operation != SceneTransformOperation::ROTATE &&
                             operation != SceneTransformOperation::SCALE)) {
            return false;
        }
        SceneTransformState state;
        return ReadTransform(entity, state);
    }
    UndoCommandPtr WorldDocument::MakeTransformCommand(const SceneTransformState &expected, const Transform &after)
    {
        if (!RequireEditable())
            return {};
        if (!FiniteTransform(after) || !IsTransformPreviewCurrent(expected, expected.local)) {
            return {};
        }
        return std::make_unique<WorldTransformCommand>(*this, expected, after);
    }
    UndoCommandPtr WorldDocument::MakeClearTransformCommand(const SceneTransformState &expected)
    {
        return MakeClearTransformCommand(expected, SceneTransformOperation::TRANSLATE);
    }
    UndoCommandPtr WorldDocument::MakeClearTransformCommand(const SceneTransformState &, SceneTransformOperation operation)
    {
        if (!RequireEditable())
            return {};
        switch (operation) {
        case SceneTransformOperation::TRANSLATE:
        case SceneTransformOperation::ROTATE:
        case SceneTransformOperation::SCALE: lastError = "Clear Opinion is unsupported for a legacy World; it has no authored layer opinions"; break;
        default: lastError = "Unsupported transform operation"; break;
        }
        return {};
    }
    bool WorldDocument::IsTransformPreviewCurrent(const SceneTransformState &expected, const Transform &lastRequested) const
    {
        SceneTransformState current;
        return ReadTransform(expected.entity, current) && current.incarnation == expected.incarnation && current.parent == expected.parent &&
               current.revision == expected.revision && SameSceneTransform(current.parentWorld, expected.parentWorld) &&
               SameSceneTransform(current.local, lastRequested);
    }
    bool WorldDocument::PreviewTransform(const SceneTransformState &expected, const Transform &value)
    {
        if (!RequireEditable())
            return false;
        SceneTransformState current;
        if (!FiniteTransform(value) || !ReadTransform(expected.entity, current) || current.incarnation != expected.incarnation ||
            current.parent != expected.parent || current.revision != expected.revision ||
            !SameSceneTransform(current.parentWorld, expected.parentWorld)) {
            return false;
        }
        const TransformUpdate    update{world->GetActorByUuid(expected.entity)->GetComponent<TransformComponent>(), value};
        PreparedTransformUpdates updates;
        if (!PreparedTransformUpdates::Prepare(std::span(&update, 1), updates, lastError))
            return false;
        updates.Commit();
        updates.Notify();
        return true;
    }
    bool WorldDocument::CancelTransformPreview(const SceneTransformState &expected, const Transform &lastRequested)
    {
        if (!RequireEditable())
            return false;
        if (!IsTransformPreviewCurrent(expected, lastRequested) || !FiniteTransform(expected.local)) {
            return false;
        }
        const TransformUpdate    update{world->GetActorByUuid(expected.entity)->GetComponent<TransformComponent>(), expected.local};
        PreparedTransformUpdates updates;
        if (!PreparedTransformUpdates::Prepare(std::span(&update, 1), updates, lastError))
            return false;
        updates.Commit();
        updates.Notify();
        return true;
    }
    bool WorldDocument::ApplyTransformEdit(const SceneTransformState &expected, const Transform &value, PreparedTransformUpdates &updates)
    {
        if (!RequireEditable())
            return false;
        if (!IsTransformPreviewCurrent(expected, expected.local) || !FiniteTransform(value) || editRevision == UINT64_MAX) {
            return false;
        }
        const TransformUpdate update{world->GetActorByUuid(expected.entity)->GetComponent<TransformComponent>(), value};
        if (!PreparedTransformUpdates::Prepare(std::span(&update, 1), updates, lastError))
            return false;
        updates.Commit();
        ++editRevision;
        MarkDirty();
        return true;
    }

    namespace {
        class ConfigEditCommand final : public PropertyEditCommand {
        public:
            ConfigEditCommand(std::function<void *()> resolver, const serialize::TypeMemberNode *member, Any value, WorldDocument &document)
                : PropertyEditCommand(std::move(resolver), member, std::move(value), "Edit world configuration"), document(document)
            {
            }
            bool TryDo() override
            {
                if (!PropertyEditCommand::TryDo())
                    return false;
                document.MarkDirty();
                return true;
            }
            bool TryUndo() override
            {
                if (!PropertyEditCommand::TryUndo())
                    return false;
                document.MarkDirty();
                return true;
            }

        private:
            WorldDocument &document;
        };

        class SubSystemEnabledCommand final : public UndoCommand {
        public:
            SubSystemEnabledCommand(WorldDocument &document, std::weak_ptr<void> lifetime, std::string name, bool enabled)
                : UndoCommand("Enable world subsystem"), document(document), lifetime(std::move(lifetime)), name(std::move(name)), enabled(enabled)
            {
                existed = document.IsSubSystemEnabled(this->name, previous);
            }
            void Do() override
            {
                TryDo();
            }
            void Undo() override
            {
                TryUndo();
            }
            bool TryDo() override
            {
                return !lifetime.expired() && document.SetSubSystemEnabled(name, enabled);
            }
            bool TryUndo() override
            {
                if (lifetime.expired())
                    return false;
                if (existed)
                    return document.SetSubSystemEnabled(name, previous);
                return document.RemoveSubSystem(name);
            }

        private:
            WorldDocument      &document;
            std::weak_ptr<void> lifetime;
            std::string         name;
            bool                enabled;
            bool                previous = false;
            bool                existed  = false;
        };
    } // namespace

    WorldDocument::WorldDocument(std::string path, Access access) : SceneDocument(std::move(path)), access(access)
    {
        world = sky::World::CreateWorld();
        world->Init();
    }

    WorldDocument::~WorldDocument() = default;

    bool WorldDocument::IsReadOnly() const
    {
        return access != Access::LEGACY_EDITABLE;
    }
    bool WorldDocument::RequireEditable()
    {
        if (!IsReadOnly())
            return true;
        lastError = "Legacy flat World documents are read-only; upgrade to a layered scene to edit or save";
        return false;
    }

    bool WorldDocument::Load()
    {
        const sky::FilePath filePath(GetPath());
        sky::NativeFile     file(filePath);
        auto                archive = file.ReadAsArchive();
        if (!archive || !archive->IsOpen()) {
            lastError = "Cannot read World file: " + GetPath();
            return false;
        }
        sky::WorldPtr         candidate = sky::World::CreateWorld();
        sky::JsonInputArchive json(*archive);
        if (!LoadWorldJson(json, candidate, lastError))
            return false;
        if (!candidate->Build(*candidate->GetMutableWorldDesc())) {
            lastError = candidate->GetLastError();
            return false;
        }
        world = std::move(candidate);
        ++configRevision;
        InvalidateEditLifetime();
        ++editRevision;
        lastError.clear();
        ClearDirty();
        return true;
    }

    bool WorldDocument::Save()
    {
        if (!RequireEditable())
            return false;
        const sky::FilePath filePath(GetPath());
        sky::NativeFile     file(filePath);
        auto                archive = file.WriteAsArchive();
        if (!archive || !archive->IsOpen()) {
            lastError = "Cannot write World file: " + GetPath();
            return false;
        }
        sky::JsonOutputArchive json(*archive);
        SaveWorldJson(*world, json);
        lastError.clear();
        ClearDirty();
        return true;
    }

    const sky::WorldDesc *WorldDocument::GetDesc() const
    {
        return world->GetWorldDesc();
    }

    bool WorldDocument::SetSubSystemEnabled(const std::string &name, bool enabled)
    {
        if (!RequireEditable())
            return false;
        sky::WorldDesc *desc = world->GetMutableWorldDesc();
        for (auto &entry : desc->subSystems) {
            if (entry.name == name.c_str()) {
                entry.enabled = enabled;
                MarkDirty();
                return true;
            }
        }
        sky::WorldSubSystemDesc entry;
        entry.name    = sky::Name(name.c_str());
        entry.enabled = enabled;
        if (const auto *registration = WorldSubSystemRegistry::Get().GetRegistration(entry.name); registration && registration->makeDefaultConfig) {
            entry.config = registration->makeDefaultConfig();
        }
        desc->subSystems.push_back(std::move(entry));
        ++configRevision;
        MarkDirty();
        return true;
    }

    bool WorldDocument::RemoveSubSystem(const std::string &name)
    {
        if (!RequireEditable())
            return false;
        if (std::erase_if(world->GetMutableWorldDesc()->subSystems, [&](const auto &entry) { return entry.name == name.c_str(); }) == 0)
            return false;
        ++configRevision;
        MarkDirty();
        return true;
    }

    std::vector<std::string> WorldDocument::GetSubSystemNames() const
    {
        std::vector<std::string> result;
        for (const auto &name : WorldSubSystemRegistry::Get().GetNames())
            result.emplace_back(name.GetStr());
        return result;
    }
    bool WorldDocument::IsSubSystemEnabled(const std::string &name, bool &enabled) const
    {
        const sky::WorldDesc *desc = world->GetWorldDesc();
        if (desc == nullptr) {
            return false;
        }
        for (const auto &entry : desc->subSystems) {
            if (entry.name == name.c_str()) {
                enabled = entry.enabled;
                return true;
            }
        }
        return false;
    }

    sky::WorldPtr WorldDocument::CreatePlayWorld()
    {
        if (world == nullptr) {
            return nullptr;
        }

        // Duplicate by serializing the edit world and loading it into a fresh one.
        std::stringstream  stream;
        sky::StreamArchive archive(stream);
        {
            sky::JsonOutputArchive out(archive);
            SaveWorldJson(*world, out);
        }
        stream.seekg(0);

        auto play = sky::CounterPtr<sky::World>(sky::World::CreateWorld());
        play->Init();
        {
            sky::JsonInputArchive in(archive);
            if (!LoadWorldJson(in, play, lastError)) {
                return nullptr;
            }
        }
        if (!play->Build(*play->GetMutableWorldDesc())) {
            lastError = play->GetLastError();
            return nullptr;
        }
        lastError.clear();
        // Simulation lifecycle (StartSimulation/StopSimulation) is owned by the
        // play session, not by duplication.
        return play;
    }

    Any *WorldDocument::EnsureSubSystemConfig(const std::string &name)
    {
        if (!RequireEditable())
            return nullptr;
        const Name                             key(name.c_str());
        const sky::WorldSubSystemRegistration *reg = sky::WorldSubSystemRegistry::Get().GetRegistration(key);
        if (reg == nullptr || reg->configType == nullptr) {
            return nullptr;
        }

        sky::WorldDesc *desc = world->GetMutableWorldDesc();
        for (auto &entry : desc->subSystems) {
            if (entry.name == key) {
                if (!entry.config && reg->makeDefaultConfig) {
                    entry.config = reg->makeDefaultConfig();
                    ++configRevision;
                    MarkDirty();
                }
                return &entry.config;
            }
        }

        sky::WorldSubSystemDesc entry;
        entry.name    = key;
        entry.enabled = false;
        if (reg->makeDefaultConfig) {
            entry.config = reg->makeDefaultConfig();
        }
        desc->subSystems.push_back(std::move(entry));
        ++configRevision;
        MarkDirty();
        return &desc->subSystems.back().config;
    }

    UndoCommandPtr WorldDocument::MakeConfigEditCommand(const std::string &name, const PropertyDescriptor &property, Any value)
    {
        if (!RequireEditable())
            return {};
        const auto *member       = property.GetMember();
        const auto *registration = WorldSubSystemRegistry::Get().GetRegistration(Name(name.c_str()));
        if (!member || !registration || !registration->configType)
            return {};
        const auto  type = registration->configType->registeredId;
        const auto *node = GetTypeNode(type);
        if (!node || std::none_of(node->members.begin(), node->members.end(), [&](const auto &field) { return &field.second == member; }))
            return {};
        const std::weak_ptr<void> lifetime = GetEditLifetime();
        auto                      resolve  = [lifetime, world = world, name, type]() -> void                       *{
            if (lifetime.expired())
                return nullptr;
            for (auto &entry : world->GetMutableWorldDesc()->subSystems) {
                if (entry.name == name.c_str() && entry.config.Info() && entry.config.Info()->registeredId == type)
                    return entry.config.Data();
            }
            return nullptr;
        };
        return std::make_unique<ConfigEditCommand>(std::move(resolve), member, std::move(value), *this);
    }

    UndoCommandPtr WorldDocument::MakeSubSystemEnabledCommand(const std::string &name, bool enabled)
    {
        if (!RequireEditable())
            return {};
        if (!WorldSubSystemRegistry::Get().IsRegistered(Name(name.c_str())))
            return {};
        return std::make_unique<SubSystemEnabledCommand>(*this, GetEditLifetime(), name, enabled);
    }

} // namespace sky::editor
